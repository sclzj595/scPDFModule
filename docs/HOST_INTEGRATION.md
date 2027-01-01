# 多技术栈宿主对接方案（Qt / Electron）

- 关联方案：[docs/EDIT_V3_PLAN.md](EDIT_V3_PLAN.md)、[docs/EDIT_V3_SCHEDULE.md](EDIT_V3_SCHEDULE.md)
- 背景：新项目需要同时支持 **Qt** 与 **Electron** 两种技术栈（后续可扩展到 QML / 其他 Web 壳）
- 结论：**编辑与渲染内核保持 UI 无关**；DLL 同时提供「嵌入式 Qt 预览控件」与「无窗口 headless API」两种消费面，两套宿主共用同一套 `PdfEdit_*` 编辑内核与数据协议。

## 0. 仓库边界（新项目独立）

- 本仓库（`PdfModule`）**只做核心库**：引擎、`PdfEdit_*` 编辑内核、`PdfView_*` 无窗口视图、Qt 预览控件、C API 头、SDK 打包脚本。除既有 `app/` 验证用 viewer 外，不包含新项目业务代码。
- 新项目（Qt 或 Electron）**单独开仓库/目录**，不在本仓库下建子目录；只消费 SDK 产物（头文件 + 导入库 + DLL + 运行时 DLL + JS/TS 包装或 .node 插件），不编译本仓库任何源码、不链接 `scpdf_core`。
- SDK 是构建产物：默认输出到本仓库 `dist/`（已加入 `.gitignore`，不提交），可用 `SC_PDF_SDK_DIR` 指向仓库外或新项目的 `third_party/scpdf-sdk/<版本>/`。
- 版本与更新：SDK 目录/包名带版本 + Qt 工具链（如 `scChatPdf-sdk-qt65-msvc-1.1.0`）；新项目锁定 SDK 版本并把整包拷入自身 `third_party/` 或引用固定路径；升级 = 本仓库出新 SDK → 新项目替换目录/改路径 → 重新构建。接口按 v2/v3 头文件的 ABI 约定保持增量兼容。
- 跨仓库只通过公开头文件与 SDK 目录交互，不共享内部头文件、不走相对路径引用本仓库 `src/`。

---

## 1. 总体架构

```
┌──────────────────────────────────────────────────────────────────┐
│                     新项目（多宿主）                              │
│  ┌─────────────────────────┐      ┌───────────────────────────┐  │
│  │ Qt 宿主                  │      │ Electron 宿主             │  │
│  │ Qt Widgets/QML 主界面    │      │ Vue3/TS 界面              │  │
│  │ 嵌入 PdfPreviewWidget    │      │ Canvas/WebGL 页面渲染      │  │
│  │ 或 QML 用 headless API  │      │ SVG/DOM overlay 手势层     │  │
│  └────────────┬────────────┘      └─────────────┬─────────────┘  │
└───────────────┼─────────────────────────────────┼────────────────┘
                │ 直接 link（同 Qt kit）           │ N-API addon（推荐）
                │                                 │ 或 sidecar 进程（备选）
┌───────────────▼─────────────────────────────────▼────────────────┐
│                  scChatPdf_qtXX.dll（C ABI）                      │
│  ├─ v2：PdfModule_Preview_*（Qt Widgets 预览控件）、HTML 导出      │
│  ├─ v3 Headless：PdfView_*（无窗口渲染 / 页信息 / 文本几何）        │
│  ├─ v3 Edit：PdfEdit_*（会话/历史/保存/页面/批注/文本/脱敏/表单）   │
│  └─ 引擎：MuPDF（默认，只读 + 编辑）/ Poppler（只读回退）           │
└──────────────────────────────────────────────────────────────────┘
```

核心原则：

1. `PdfEdit_*` 只依赖 MuPDF 和纯 C 类型，**不依赖 QWidget/QApplication**；Qt 与 Electron 共用。
2. `PdfView_*` 只做"打开文档 + 渲染页到 RGBA 缓冲 + 页面/文本几何"，**不创建任何窗口**；供 Electron（Vue3）、QML、自绘 UI 使用。
3. Qt Widgets 预览控件（v2 + 内置编辑 overlay）只是**可选宿主壳**；Electron 不嵌入 QWidget，手势层由 Vue3 前端实现。
4. 编辑后的预览刷新：Qt 宿主走 `PdfEdit_BindPreview`（内容级编辑走工作副本脏页渲染器，结构变化才 `ReloadFromMemory`）；Electron 宿主走 `PdfEdit_RenderPage`（或 `ExportBuffer` + `PdfView_OpenFromMemory`）渲染工作副本。
5. 所有持久化格式、坐标语义、错误码、撤销语义在两个宿主完全一致，避免维护两套逻辑。

---

## 2. 无窗口视图 API（v3 头新增）

用于 Electron / QML / 自绘 UI 的只读预览与编辑态渲染。

**实现状态（2026-12-30，与代码同步）**：`PdfView_*` 桥接位于 `src/api/PdfModuleEditApi.cpp`（`SC_PDF_ENABLE_EDIT=ON` 时编入 `scChatPdf` DLL），委托 `src/View/PdfViewSession`（`scpdf_core` 内，`src/CMakeLists.txt` 的 `.enable_view` 门控已移除，始终参与构建）；会话经 `PdfEngineFactory` / `IPdfDocument` 调 MuPDF / Poppler。`PdfView_OpenFromMemory` 已通过 `QTemporaryFile` 落盘 + `openPath()` 实现，`PdfView_FindText` 走 `PdfViewSession::findText`（复用引擎 `search()` 与 `/Rotate` 换算）。

```c
typedef void* PdfViewHandle;

// 渲染输出：RGBA8888（小端、与 Canvas ImageData 字节序一致），stride 可能 > width*4
typedef struct {
    const unsigned char* data;
    int width;
    int height;
    int stride;
    int format;            // 0 = RGBA8888
} PdfImageView;

typedef struct {
    PdfEditHeader h;       // 复用 v3 结构体扩展约定
    int rotation;          // 0/90/180/270
    double widthPt, heightPt;
    double cropX, cropY, cropWPt, cropHPt;
} PdfViewPageInfo;

int  PdfView_Open(const char* pdfPath, const char* password, int engine,
                  PdfViewHandle* outHandle, char* err, int errLen);
int  PdfView_OpenFromMemory(const void* data, int len, const char* password, int engine,
                            PdfViewHandle* outHandle, char* err, int errLen);
void PdfView_Close(PdfViewHandle h);

int  PdfView_GetPageCount(PdfViewHandle h);
int  PdfView_GetPageInfo(PdfViewHandle h, int page, PdfViewPageInfo* out);
void PdfView_SetEngine(PdfViewHandle h, int engine);       // 0 Auto / 1 Poppler / 2 MuPDF
int  PdfView_GetEngineName(PdfViewHandle h, char* buf, int bufLen);

// 渲染指定页到新分配的 RGBA 缓冲；flags: bit0=含注释 bit1=抗锯齿
int  PdfView_RenderPage(PdfViewHandle h, int page,
                        int widthPx, int heightPx, int flags,
                        PdfImageView* out, char* err, int errLen);
void PdfView_FreeImage(PdfImageView* view);

// 文本几何（与编辑 API 共用底层实现）；返回的 hits 用 PdfEdit_FreeHits(hits, count) 释放
int  PdfView_FindText(PdfViewHandle h, const char* query, int page /*-1=全部*/,
                      int caseSensitive, PdfEditTextHit** outHits, int* outCount,
                      char* err, int errLen);
// 取页面指定矩形内文本行 quads（框选高亮/脱敏用）；page 1-based；rects=NULL/count=0 表示整页；
// quads 用 PdfEdit_FreeQuads 释放；当前仅 MuPDF 实现（Poppler 返回 PDF_EDIT_ERR_UNSUPPORTED）
int  PdfView_GetTextQuadsInRects(PdfViewHandle h, int page,
                                 const PdfEditRect* rects, int rectCount,
                                 PdfEditQuad** outQuads, int* outCount,
                                 char* err, int errLen);

// 编辑态渲染（从 PdfEditHandle 的内存工作副本渲染，不落盘；M6 已实现）
int  PdfEdit_RenderPage(PdfEditHandle hEdit, int page,
                        int widthPx, int heightPx, int flags,
                        PdfImageView* out, char* err, int errLen);
```

约定：

- 尺寸由调用方按"页面显示尺寸 × 缩放 × devicePixelRatio"算好传入；桥接层通过 `PdfViewSession::renderPage` 渲染，已按 `PdfRenderLimits.h` 做上限校验（单边 8192 px、总像素 64M，超限返回 `PDF_EDIT_ERR_INVALID_ARG`）。
- `PdfViewHandle` 不要求 `QApplication/QWidget`，但需实测 MuPDF/Poppler 渲染路径在无 `QGuiApplication` 环境下可用（见风险项 POC）；如个别路径依赖 Qt GUI 应用对象，优先在 DLL 内去掉该依赖，而不是逼 Electron 创建 Qt 事件循环。
- 线程：每个句柄同一时刻只在一个工作线程使用；Electron 侧在 `utilityProcess`/worker 内串行调用，渲染与编辑互不阻塞界面线程。

实现口径（`src/api/PdfModuleEditApi.cpp` + `src/View/PdfViewSession`，2026-12-30）：

- **页码**：`PdfView_*` 桥接对外 `page` 一律 **1-based**（`1..GetPageCount()`）；`PdfViewSession` 内部与 `PdfEdit_*` 同为 0-based，桥接做 ±1 换算。`PdfView_FindText` 的 `page` 传 `-1`（或任意 `<0`）表示全部页，返回 `PdfEditTextHit.page` 同为 1-based；传 `0` 返回 0 命中。
- **结构体头**：`PdfView_GetPageInfo` 与 `PdfEdit_GetPageInfo` 口径一致：调用方先填 `h.structSize = sizeof(PdfViewPageInfo)`（不足返回 `PDF_EDIT_ERR_INVALID_ARG`），DLL 输出时回填 `structSize` 与 `version = PDF_EDIT_API_VERSION`。
- **页信息**：`rotation = IPdfDocument::pageRotation(page)`；`widthPt/heightPt` 为显示尺寸（含 `/Rotate` 与 CropBox）；`cropX/cropY` 目前固定 0、`cropWPt/cropHPt` 等于显示尺寸（P0 口径，尚未暴露原始 CropBox 偏移）。
- **渲染**：输出 `QImage::Format_RGBA8888` 字节序（`format=0`，`stride` 可能大于 `width*4`）；缓冲由 `std::malloc` 分配，`PdfView_FreeImage` 释放并清零全部字段。
- **引擎名**：`PdfView_GetEngineName` 返回 `IPdfDocument::info().engineName` 的 UTF-8 文本（截断至 `bufLen - 1` 并补 `\0`，返回写入字节数）；空句柄/空缓冲返回 0。
- **引擎切换**：`PdfView_SetEngine` 调 `PdfViewSession::setEngine` 热切换引擎并重开当前文档（失败保留旧文档与原引擎）；`engine` 取值 0 Auto / 1 Poppler / 2 MuPDF，`PdfView_Open` / `PdfView_OpenFromMemory` 对越界值返回 `PDF_EDIT_ERR_INVALID_ARG`。
- **查找**：`PdfView_FindText` 走 `PdfViewSession::findText` → `IPdfDocument::search()`，命中 quad 从"未旋转 top-left pt"按页 `/Rotate` 换算到显示坐标；`caseSensitive` 遇到引擎返回 `Unsupported` 时按 0 命中返回 `PDF_EDIT_OK`；空 query/空输出指针返回 `PDF_EDIT_ERR_INVALID_ARG`，页码越界返回 `PDF_EDIT_ERR_INVALID_ARG`。
- **错误码映射**：`PasswordRequired → PASSWORD`、`BadPassword → BAD_PASSWORD`、`OpenFailed → IO`、`Corrupt → CORRUPT`、`Unsupported → UNSUPPORTED`、`RenderFailed → INTERNAL`、`OutOfMemory → OOM`、`Cancelled → CANCELLED`（前缀均为 `PDF_EDIT_ERR_`）；空句柄统一返回 `PDF_EDIT_ERR_NOT_OPEN`（`GetEngineName` 返回 0，`SetEngine`/`Close`/`FreeImage` 空句柄安全无操作）。MuPDF 的 `FZ_ERROR_SYSTEM` 在 `open-file` 阶段保留 `OpenFailed`（缺失/无权限返回 IO），`FZ_ERROR_FORMAT` 归为 `Corrupt`。

### 2.1 Electron（Vue3）前端职责

- **页面渲染**：把 `PdfView_RenderPage` / `PdfEdit_RenderPage` 返回的 RGBA Buffer 用 `ImageData` 或 WebGL 纹理上屏；连续模式纵向拼接、按视口懒渲染相邻页、前端维护 LRU 缓存。
- **缩放/适应/滚动**：与 v2 语义一致（10%~800%、适应宽度/整页、单页/连续），换算在 Vue/TS 层完成；缩放/滚动防抖后再请求新尺寸位图。
- **手势与 overlay**：用 SVG/DOM 覆盖层画选区、高亮、文本框（内联 `<textarea>`/`contenteditable`）、手绘轨迹、签名放置、表单控件、拖拽控制点；所有几何用页面显示坐标 pt（左上原点）直接调用 `FindText/GetTextQuadsInRects/PdfEdit_*`，与渲染像素换算只做 scale。
- **预览刷新**：编辑提交后按脏页重新请求 `PdfEdit_RenderPage`（批量结束再刷新），并监听 `PdfEdit_SetChangedCallback` 更新撤销/保存按钮状态。
- **不承担**：PDF 解析、字体嵌入、保存/加密/压缩、坐标旋转换算，全部留在 DLL。

### 2.2 M5 内容叠加与中文字体（2026-12-31 工作区已落地）

新增/实现的编辑 API（头文件 `include/scChatPdfEditApi.h`）：

```c
typedef struct {
    PdfEditHeader h;
    int    status;            // 0 EMBEDDED 1 PARTIAL 2 SYSTEM 3 APPROX 4 CUSTOM 5 BUILTIN
    int    coversAll, embedded, missingGlyphCount;
    double matchScore;
    char   fontName[128], token[64], message[512];   // UTF-8
} PdfEditFontMatchInfo;

int PdfEdit_AddTextBox(PdfEditHandle h, int page, PdfEditRect rect,
                       const char* text, const PdfEditTextStyle* style);
int PdfEdit_ResolveTextFont(PdfEditHandle h, int page, const PdfEditRect* rect,
                            const char* fontRequest, const char* text,
                            PdfEditFontMatchInfo* out);   // 调用前 out->h.structSize = sizeof
int PdfEdit_AddImage(PdfEditHandle h, int page, PdfEditRect rect,
                     const char* imgPath, double opacity, int keepAspect);
int PdfEdit_AddWatermark(PdfEditHandle h, const PdfEditWatermarkStyle* style,
                         const int* pages, int pageCount); // pages=NULL/count=0 全部页（0-based）
int PdfEdit_FlattenAnnotations(PdfEditHandle h, const int* pages, int pageCount, int flags);
```

调用约定与实现口径：

- **字体请求**：`PdfEditTextStyle.fontPath` 传 `NULL/""` → 内置思源黑体；`"@document"` → 优先复用文档已嵌入字体（`ToUnicode` 反查 CID + 字形轮廓非空校验，字符充足直接复用原 `/F0` 资源名，不重复嵌入；子集缺字则整段切内置近似字体并返回 `PARTIAL/1`）；`"@name:SimSun"` → 文档内同名嵌入 → 系统同名字体 → 近似（宋体/黑体分类）→ 内置 OFL；`"@resolved:<n>"` → 复用 `PdfEdit_ResolveTextFont` 的解析令牌（绘制前仍按实际文字复检覆盖）；也可传本地 TTF/OTF/TTC 路径。
- **UI 状态提示**：宿主必须把 `message` 展示给用户：`0` 完全匹配（复用嵌入字体）/`1` 部分可用（原嵌入子集缺字，已整段 fallback）/`2` 外部匹配（本机同名系统字体）/`3` 近似替换（内置 OFL）/`4` 自定义字体/`5` 内置字体；`missingGlyphCount` 可用于缺字告警，`token` 可直接回填 `fontPath`。
- **保存/导出子集化**：`PdfEdit_Save` 与 `PdfEdit_ExportBuffer` 自动执行字体子集化（临时明文文档 `pdf_subset_fonts` → 按调用方选项写出）；`Undo/Redo` 快照保留完整字形不子集化；`encryptMode==0`（KEEP）保留基线加密状态：上次 Save 显式 `encryptMode=2` 成功后会话记住该次密码/权限，后续 KEEP 按此重新加密输出（可正常走子集化路径，即使工作副本仍为旧密文或明文快照）；`encryptMode=1` 保存成功后基线视为明文，后续 KEEP 输出明文；仅从未显式重设过的原加密文档在 KEEP 且工作副本仍加密时跳过子集化以保留原密码/权限；若原文档加密但工作副本已因 undo/redo/cancelBatch/失败回滚变为明文且无显式密码记录，返回 `PDF_EDIT_ERR_STATE(-11)` 并提示改 `1` 去加密或 `2` 重设密码；基线明文时即使工作副本带旧加密也会转去加密输出；子集化失败自动回退直接写出；`mode=2`（Incremental）在子集化路径按 Full 写出。
- **字体资产部署**：CMake 会随 `scChatPdf` DLL / viewer / SDK `bin/` 复制 `resources/fonts/`（`SCPDFSansSC-Regular.ttf`、`SCPDFSerifSC-Regular.ttf`、`OFL.txt`）；运行时按 `SCPDF_FONT_DIR` 环境变量 → `<exe>/resources/fonts` → 当前目录 → 编译期源码树兜底查找；宿主无需额外部署字体文件。
- **图片**：`AddImage` 的 `imgPath` 由 DLL 会话层用 Qt 读取字节（支持中文路径），透明 PNG 自动保留 SMask；`AddWatermark` 图片同理；支持 PNG/JPG/JPEG2000。
- **坐标**：所有 `rect` 为页面显示坐标（左上原点，已含 `/Rotate` 与 CropBox）；旋转/裁剪页统一用 `pdf_page_transform` 逆矩阵写入内容流，已验证旋转页文字框位置正确。
- **展平 POC 限制**：`PdfEdit_FlattenAnnotations` 对目标页整页 2x 栅格化（含注解外观，白底不透明）叠加到内容流顶部并删除 `/Annots`；原文字仍可搜索/提取，但视觉正文变栅格，612×792 单页约 6MB；无注解页跳过；`flags` 暂未使用。`FlattenForm` 留 M6，并按 POC 结果决定是否继续采用栅格化。
- **验证入口**：viewer「内容」菜单（插入文本框/图片、文字/图片水印、展平当前页、查看字体匹配状态）；`tests/smoke_v3_m5.py` 覆盖字体状态/复用/缺字 PARTIAL/fallback、文本框/图片/水印/展平、Undo/Redo、Save 子集化体积与重开搜索；已在 Windows 四预设清理重建后跑通（144/144，见 `tests/README.md`）。

### 2.3 M6 表单 / 预览联动 / 编辑工具模式（2026-12-31 工作区已落地）

新增/实现的 C API（`include/scChatPdfEditApi.h`，均为 M6 追加）：

```c
int  PdfEdit_ListFormFields(PdfEditHandle h, PdfEditFormFieldInfo** out, int* count);
void PdfEdit_FreeFormFields(PdfEditFormFieldInfo* fields, int count);
int  PdfEdit_SetFormFieldValue(PdfEditHandle h, const char* fieldName, const char* value);
int  PdfEdit_FlattenForm(PdfEditHandle h, int flags);
int  PdfEdit_RenderPage(PdfEditHandle h, int page /*0-based*/, int widthPx, int heightPx,
                        int flags, PdfImageView* out, char* err, int errLen);
void PdfView_FreeImage(PdfImageView* view);   // RenderPage 输出由它释放

int  PdfModule_Preview_LoadFromMemory(PdfHandle h, const void* data, int len, char* err, int errLen);
int  PdfModule_Preview_ReloadFromMemory(PdfHandle h, const void* data, int len, char* err, int errLen);
int  PdfEdit_BindPreview(PdfEditHandle hEdit, PdfHandle hPreview);
int  PdfEdit_SetAutoPreviewRefresh(PdfEditHandle hEdit, int enabled);
int  PdfEdit_RefreshPreview(PdfEditHandle hEdit);
int  PdfEdit_SetTool(PdfEditHandle hEdit, int tool, const PdfEditAnnotStyle* annotStyle);
int  PdfEdit_GetTool(PdfEditHandle hEdit);
typedef void (*PdfEditChangedCallback)(PdfEditHandle hEdit, int reason, void* userData);
typedef int  (*PdfEditProgressCallback)(int done, int total, const char* stage, void* userData);
int  PdfEdit_SetChangedCallback(PdfEditHandle hEdit, PdfEditChangedCallback cb, void* userData);
int  PdfEdit_SetProgressCallback(PdfEditHandle hEdit, PdfEditProgressCallback cb, void* userData);
```

调用约定与实现口径：

- **表单字段**：`ListFormFields` 按全限定字段名去重（单选组/同名多 widget 合并为一个记录，rect 取并集，跨页字段 `page=-1`，`readOnly` 任一为真即真）；`type` 0 文本 / 1 复选 / 2 单选 / 3 下拉 / 4 签名；`name/value` 为 DLL 分配 UTF-8 字符串，须用 `PdfEdit_FreeFormFields` 释放。`SetFormFieldValue`：文本直接写入；复选接受 `true/false/on/off/yes/no/1/0` 并归一化为 `Yes/Off`（保留按钮 on-state 名）；下拉/列表值可传 `/Opt` 的 export 或 display（允许空值清空），DLL 写入 `/V` 时统一映射为 export 值，overlay 再用 `formFieldDisplayValue` 把当前 export 映射回 display 定位初始选中项；只读返回 `PDF_EDIT_ERR_PERMISSION(-5)`，未知字段/非法布尔/非法下拉值返回 `INVALID_ARG(-1)`，签名域返回 `UNSUPPORTED(-6)`。每次设值更新同名全部 widget 并刷新 appearance。`FlattenForm` 用 MuPDF `pdf_bake_document` 矢量烘焙（widgets 变页面内容、移除 `/AcroForm`），可撤销/重做，进度回调返回非 0 时返回 `CANCELLED(-9)` 并回滚。
- **编辑态渲染**：`PdfEdit_RenderPage` 对当前工作副本 0-based 页渲染，`out` 返回 `PdfImageView`（RGBA8888，`stride` 可能大于 `width*4`，`format=0`），像素缓冲由 `std::malloc` 分配、必须用 `PdfView_FreeImage` 释放并清零；`flags` bit0 含注释/表单外观、bit1 抗锯齿；渲染前自动 `pdf_update_page`；尺寸限制单边 8192、总像素 64M，越界/非法页返回 `INVALID_ARG`。
- **Qt 预览联动**：`PdfModule_Preview_LoadFromMemory/ReloadFromMemory` 用 `fz_open_memory` 直接加载内存 buffer（无需临时文件）；`ReloadFromMemory` 保留当前页/缩放/视图模式/滚动锚点，失败保留旧文档；未 `PdfModule_Preview_Attach` 时返回 `STATE(-11)`。`PdfEdit_BindPreview` 须在 `Preview_Attach` 之后调用（否则 `STATE`）：绑定后在预览控件上安装/替换 `PdfEditOverlay`、注入工作副本脏页渲染器与换文档解绑钩子；内容级修改按 100ms 防抖只重绘脏页，页树/旋转/裁剪/undo/redo 等结构变化才以明文 `ReloadFromMemory` 整篇刷新（批量事务结束只刷新一次）。宿主/用户用 `loadPdf/loadFromMemory` 加载其它文档、`PdfModule_Preview_Detach` 或销毁预览控件时，预览控件/宿主都会先通知会话解除绑定（停止定时器、清回调/脏状态、移除 overlay），不会把旧会话重绘写回新文档；打开新文档失败则保留旧文档与绑定。关闭会话或重新绑定时移除旧 overlay 并清理解绑钩子。`SetAutoPreviewRefresh(0)` 可关闭自动刷新，改用 `PdfEdit_RefreshPreview` 手动刷新（未绑定返回 `STATE`）。
- **工具模式（Qt overlay）**：`tool` 0 NONE / 1 SELECT_TEXT / 2 HIGHLIGHT / 3 UNDERLINE / 4 STRIKEOUT / 5 REDACT_RECT / 6 NOTE / 7 TEXTBOX / 8 INK / 9 SHAPE_LINE / 10 SHAPE_RECT / 11 SHAPE_ELLIPSE / 12 IMAGE / 13 FORM_FIELD。`PdfEdit_SetTool` 切换后 `PdfEdit_GetTool` 可查；无效值返回 `INVALID_ARG`，空句柄返回 `NOT_OPEN(-2)`。`SELECT_TEXT` 保留命中文字四角为选区并高亮，同时触发会话选区变更回调（Changed reason=2）；`REDACT_RECT` 在 M6 仅维护选框并发出 `redactionReady(page, rectPage)`，不调用脱敏（M7 接 `RedactRects`）；`TEXTBOX` 用内联 `QTextEdit`（Ctrl+Enter/失焦提交，Esc 取消）；`FORM_FIELD` 按真实 widget 矩形命中（跨页同名字段不合并坐标），复选框切换 `Off/Yes`，单选/下拉弹出后端返回的字段选项列表（不允许自由输入），文本字段弹输入框。`annotStyle` 传 NULL 用默认样式；M6 复审在 `PdfEditAnnotStyle` 尾部追加可选 `fontPath/bold`（TEXTBOX 字体请求与粗体，旧调用方按旧 `structSize` 传入仍兼容，按 0/NULL 处理），非 NULL 时至少需覆盖原字段大小。
- **回调**：`ChangedCallback` 在会话线程派发，`reason` 0 内容变化 / 1 undo/redo 状态 / 2 选区变化 / 3 预留；批量事务中延迟到 `EndBatch/CancelBatch` 发一次 reason=0。M6 复审起支持在回调内同步调用 `PdfEdit_Close`：句柄带引用计数，C API 调用栈内延后到最外层 API 返回销毁，Overlay 交互直调路径用 Qt 队列延后到当前事件返回后销毁；回调内 Close 后再调用该句柄的 API 返回 `NOT_OPEN(-2)`。`PdfModule_Destroy` 仍不应在回调内销毁宿主预览对象。`ProgressCallback` 用于 ExportBuffer/Save/FlattenForm 等长任务，`stage` 为 UTF-8 阶段名，返回非 0 取消并返回 `CANCELLED(-9)`；Save 的 0/2/3 进度检查都在写盘前完成，任一阶段返回非 0 都取消且不落盘。
- **Electron 参考 overlay**：`PdfEdit.renderPage` 直接调用原生 `editRenderPage`，新增 `listFormFields/setFormFieldValue/flattenForm`；2027-01-01 起 N-API 插件与 `@scpdf/pdf-core` 补齐了 M4（`findText/getTextQuadsInRects/addTextMarkup/addTextAnnot/addFreeText/addInk/addShape/listAnnotations/deleteAnnotation`，外加 `PdfView.getTextQuadsInRects`）与 M5（`addTextBox/addImage/addWatermark/flattenAnnotations/resolveTextFont`）全部接口，并导出 `ANNOT_TYPE/SHAPE/MARKUP` 枚举（详见 `sdk/electron/README.md`）；`sdk/electron/js/examples/vue3-viewer` 在页面 canvas 上叠加透明 overlay canvas：可切换显示表单字段框、点击字段填写/切换复选框、拖拽 `REDACT_RECT` 选区并打印页面 pt 坐标（M6 仅示例，不脱敏），并演示「展平表单」——M4/M5 的手势层（选区→高亮、拖拽→文本框/签名笔迹、图片/水印面板）由宿主前端基于新增 API 自行实现。前端坐标换算：overlay 像素 → 页面 pt 用 `pageInfo.widthPt/heightPt` 比例（旋转页由 DLL 输出显示坐标）。
- **预览刷新（M6 复审）**：`PdfEdit_BindPreview` 给预览控件注入会话工作副本页渲染器，内容级编辑（标注/文本框/图片/水印/表单/展平注解）只失效并重绘脏页，保留当前页/缩放/滚动和其它页缓存；页树/旋转/裁剪/undo/redo 等结构变化或显式强制才导出明文（`encryptMode=1`、非子集化）走 `ReloadFromMemory`。viewer 的 `refreshPreviewFromEdit` 改为优先调用 `PdfEdit_RefreshPreview`，仅未绑定预览时回退明文导出；自动刷新防抖与显式刷新共享脏状态，定时器不会重复全量刷新。
- **验证入口**：viewer 新增「表单」菜单（列出字段/填写字段/展平表单）与「工具」菜单（14 种工具），预览刷新改为 `PdfModule_Preview_LoadFromMemory` 并不再写临时文件；`PdfEdit_BindPreview` 在打开编辑会话后自动绑定，状态栏显示 Changed/Progress 回调；`tests/smoke_v3_m6.py` 覆盖表单枚举/设值/错误码、Undo/Redo、RenderPage、展平/取消/重开、工具状态、回调与未绑定预览错误分支，并补跨页同名字段、扩展 AnnotStyle(fontPath/bold)、Changed/Progress 回调内同步 Close 回归用例；已在 Windows 四预设清理重建后跑通（154/154，见 `tests/README.md`）。

- **M4～M6 静态复审修复（2026-12-31）**：
  - 输入与几何校验：`SetCropBox` 拒绝含 NaN/Inf 或 x+w/y+h 溢出的矩形，变换结果非有限也拒绝；`InsertPdf` 负 `count` 返回 `INVALID_ARG`；`RenderPage` 尺寸/页码越界统一 `INVALID_ARG`；`ResolveTextFont` 把请求标记/字体名/令牌/路径错误映射为 `INVALID_ARG`，`@resolved:` 令牌尾随垃圾字符直接拒绝。
  - 撤销/事务/预览：失败回滚统一走 `rollbackFailedMutation()`，恢复 `modified/undo`、结束事务、按脏状态强制整篇刷新并通知宿主；`extractPages` 在 graft 前刷新注解/表单外观；`PdfEdit_Save` 序列化异常消息在 `fz_catch` 内捕获。
  - 字体与下拉：`@name:` 同名嵌入 PARTIAL 正确返回 `missingGlyphCount` 并优先于未嵌入同名记录；字体对象 ToUnicode 反查表按对象缓存、页字体列表单次解析内按页懒加载、系统字体查找按请求名缓存；下拉 `/V` 写 export、overlay 初始项显示正确。
  - FreeText/文本/水印：FreeText `rotationDeg` 以 90° 步进归一化并烘焙进外观流（交换宽高局部排版后绕框中心旋转，同时写 `/Rotate`）；`GetTextQuadsInRects` 框选模式按连续命中游程拆分四边形（整页仍一行一个）；文字水印支持 `\n` 多行居中。
  - 预览控件：`pageImage` 与 `PdfEdit_RenderPage` 同口径限幅（单边 8192 / 总像素 64M），限幅后按实际像素反算 DPR；缓存按请求像素尺寸命中；编辑态渲染失败不回退旧预览文档、不写缓存。
- **M4～M6 二次静态复核修复（2026-12-31）**：
  - 水印与栅格：图片水印平铺每个瓦片独立 `q/Q`，修复 `cm` 变换跨瓦片累积导致的定位/缩放/旋转失真；`FlattenAnnotations` 2x 整页栅格补单边 8192px / 总像素 64M 限幅；页面资源字典克隆异常路径补 `pdf_obj` 释放。
  - 保存加密：`encryptMode=2` 保存成功记录最新密码/权限，后续 KEEP 按该次设置重新加密（清除 `encryptMode=1` 的旧记录），修复原明文二次 KEEP 报 STATE、原加密文档二次 KEEP 沿用旧密码的问题。
  - 表单与事务：`formValidateFieldValue` 预校验与写入分离，`SetFormFieldValue` 的不存在/只读/签名/非法值失败在拍快照前返回，不再清空 redo 或结束进行中的批次；`FlattenForm` 的 0/1 进度取消检查提前到拍快照前。
  - 错误码与字体：`@resolved` 非法/过期令牌、非法字体请求标记/名称/路径在 `ResolveTextFont` 与 `AddTextBox` 统一返回 `INVALID_ARG`；闭句柄 `Save/ExportBuffer/InsertPdf/ExtractPages` 优先返回 `NOT_OPEN`；系统同名字体缺字切内置兜底时提示明确说明已整段切换；`resolveDocumentFont` 跨页 PARTIAL 取缺字最少候选；固定缓冲 UTF-8 截断回退到码点边界。
  - 预览与 Overlay：`PdfModule_Preview_Detach`/预览控件析构通知绑定会话解绑；Overlay 切换工具清空旧脱敏选框；`tests/smoke_v3_m5.py` 补平铺水印 `q/Q` 内容流断言、非法令牌/`AddTextBox` 字体参数错误、`tests/smoke_v3_m6.py` 补失败设值保留 redo、批内校验失败不结束事务、回调内闭句柄 Save/ExportBuffer `NOT_OPEN`，`tests/smoke_v3_m2.py` 补重设加密后 KEEP 密码回归。

---

## 3. Electron 桥接方式对比

| 方案 | 做法 | 优点 | 缺点 | 建议 |
|---|---|---|---|---|
| **A. N-API 原生插件** | `scpdf_addon.node` 链接 `scChatPdf_qtXX.dll`（MSVC x64，对应 `qt65-msvc` 预设），在 Electron `utilityProcess` 或 `worker_threads` 加载；方法异步 Promise 化，Buffer 返回渲染帧 | 延迟最低、无额外进程、部署简单、直接传 Buffer | 原生崩溃会带崩宿主进程（放 utilityProcess 可缓解）；每个 Electron/架构需匹配插件；Qt 运行时 DLL 会加载进该进程（约几十 MB） | **推荐作为默认方案**（本地桌面应用、性能优先） |
| **B. 本地 sidecar 引擎进程** | 独立 `scpdf-engine.exe`（同一核心 DLL/无窗口）常驻，通过命名管道/stdio 或本地 WebSocket 提供 JSON-RPC + 二进制帧；Electron 主进程管理生命周期并代理 | Qt 运行时与崩溃/内存泄漏完全隔离；协议语言无关，后续 Web/Tauri/其他语言可复用；UI 永远流畅 | 多一个进程与协议层；每帧 IPC 拷贝有开销（大图可后续上共享内存）；调试链路稍长 | **备选/多端扩展方案**；若后续要做 Web 版或强调稳定性优先，选它 |
| C. 把 Qt 窗口嵌进 Electron | 原生子窗口 HWND 挂进 BrowserWindow | 可直接复用现有 QWidget 预览 | 仅 Windows、非官方支持、焦点/裁剪/DPI/z-order 问题多、跨平台不可行 | 不推荐 |

推荐落地策略：**核心只暴露 Headless C API**；先做 A（N-API 插件，放在 `utilityProcess` 里），SDK 里保留切换 B 的余地——因为 DLL 接口不变，未来改桥接不影响内核与前端。

### 3.1 JS/TS SDK 形态（本地包，不发布公网）

```ts
// @scpdf/pdf-core（本地包，随 SDK 目录分发）
export function openView(path: string, password?: string, engine?: 0|1|2): Promise<PdfView>;
class PdfView {
  pageCount(): Promise<number>;
  pageInfo(page: number): Promise<PageInfo>;
  renderPage(page: number, w: number, h: number, flags?: number): Promise<ImageView>; // Buffer/Uint8Array
  findText(query: string, page?: number, caseSensitive?: boolean): Promise<TextHit[]>;
  close(): void;
}
export function openEdit(path: string, password?: string): Promise<PdfEdit>;
class PdfEdit {
  // 与 C API v3 一一对应；返回 Promise，长任务支持 onProgress 取消
  deletePages(pages: number[]): Promise<void>;
  rotatePage(page: number, deg: number): Promise<void>;
  addTextMarkup(page: number, quads: Quad[], kind: number, style?: AnnotStyle): Promise<void>;
  renderPage(page: number, w: number, h: number, flags?: number): Promise<ImageView>;
  undo(): Promise<void>; redo(): Promise<void>;
  save(outPath: string, opts?: SaveOptions): Promise<void>;
  onChanged(cb: (reason: number) => void): void;
  close(): void;
}
```

- 插件用 N-API 标准 ABI（当前 M3 原型为直接同步调用，不依赖 Node 内部 ABI；长任务 `napi_async_work`/取消/进度与完整 TS 文档在 M7 最终版补齐）。
- 实际实现：`sdk/electron/addon/scpdf_addon.cpp`（raw N-API，`NAPI_VERSION=8`）按会话 id 管理 View/Edit 句柄，JS API 与插件页码统一 **0-based**（插件内部对 `PdfView_*` 做 ±1），失败抛 `ScPdfError` 且带 `code`；`viewRenderPage` 返回紧凑 `Buffer`（RGBA8888，`stride=width*4`）；M6 起 `PdfEdit.renderPage` 直接调用原生 `editRenderPage`（`PdfEdit_RenderPage`），并新增 `listFormFields/setFormFieldValue/flattenForm`。
- M4/M5 暴露（2027-01-01）：插件把 `PdfEdit_FindText/GetTextQuadsInRects/AddTextMarkup/AddTextAnnot/AddFreeText/AddInk/AddShape/ListAnnotations/DeleteAnnotation/AddTextBox/AddImage/AddWatermark/FlattenAnnotations/ResolveTextFont` 与 `PdfView_GetTextQuadsInRects` 全量接到 `@scpdf/pdf-core`；样式对象（`AnnotStyle/TextStyle/WatermarkStyle`）字段与 C 结构同名，`color` 支持 `0xRRGGBB` 或 `{r,g,b,a?}`（`a` 缺省 255、`a:0` 视为未指定）；`addInk` 支持平铺点+`strokeStarts` 或二维点数组自动拍平；`resolveTextFont` 返回 `{status,coversAll,embedded,missingGlyphCount,matchScore,fontName,token,message}`。JS 冒烟 `tests/smoke_electron_sdk.cjs` 92 项通过；`ChangedCallback/ProgressCallback/SetTool/GetTool/BindPreview` 仍属 Qt 宿主能力，不经 N-API 暴露。
- 线程约定：底层调用同步，Electron 宿主必须在 `utilityProcess`/`worker_threads` 中调用 `@scpdf/pdf-core`，通过 IPC/MessagePort 将 RGBA Buffer 传给 renderer；禁止在 Electron 主进程或 renderer 直接执行大文件渲染/保存。
- 加载与运行时：`sdk/electron/js/index.js` 依次查找 `SCPDF_ADDON_PATH`、`<sdk>/addon/scpdf_addon.node`、js 同目录，并把 `SCPDF_BIN_DIR`/`<sdk>/bin`/插件目录加入 `PATH`；SDK 内已带 `scChatPdf_qt65.dll` 与 Qt6/MuPDF/Poppler 运行时 DLL、`share/poppler`、`scChatPdf.ini`，宿主无需安装 Qt。

---

## 4. 两种宿主的能力与交付矩阵

| 能力 | Qt 宿主（Widgets 嵌入） | Qt 宿主（QML/自绘） | Electron（Vue3） |
|---|---|---|---|
| 预览渲染 | `PdfModule_Preview_*`（v2 控件） | `PdfView_RenderPage` | `PdfView_RenderPage` / `PdfEdit_RenderPage` |
| 滚动/缩放/连续模式 | 控件内置 | 宿主实现 | Vue3 前端实现 |
| 手势/overlay | DLL 内置工具模式 overlay | 宿主实现 | Vue3 前端 overlay |
| 编辑内核 | `PdfEdit_*` | `PdfEdit_*` | `PdfEdit_*`（经 addon） |
| 保存/加密/压缩/脱敏/表单 | `PdfEdit_*` | `PdfEdit_*` | `PdfEdit_*` |
| 交付 SDK | `scChatPdf-sdk-<qt>-<toolchain>` | 同左 | `scpdf-sdk-electron-win-x64/`（MSVC x64） |

> 注：`PdfEdit_RenderPage` 已随 M6 实现（工作副本 0-based 渲染，返回 RGBA8888）；`PdfView_*` 已全量可用（含 `OpenFromMemory`、`FindText`）。

工具链匹配：

- Qt 宿主：与 DLL 同 Qt 大/小版本 + 同编译器 kit（MinGW ↔ mingw 预设，MSVC ↔ msvc 预设）。
- Electron 宿主：Windows x64 使用 MSVC 构建（`qt65-msvc` 的 `scChatPdf_qt65.dll` + Qt 6.5.3 MSVC 运行时 DLL + MuPDF/Poppler MSVC 前缀）；N-API 插件用 MSVC 编译，架构 x64；Qt 运行时随应用目录部署，不依赖用户系统 Qt。

---

## 5. SDK 目录规划与生成状态（多宿主）

以下为**本仓库构建产出的 SDK 目录**（`dist/` 不入库；`SC_PDF_SDK_DIR` 可改到仓库外；新项目独立仓库自行拷贝或引用该目录）。
2026-12-30 起 `SC_PDF_BUILD_SDK` 默认 ON；Qt SDK 由 `src/CMakeLists.txt` 的 POST_BUILD（`cmake/package_sdk.cmake`）生成，
Electron SDK 由 `SC_PDF_BUILD_ELECTRON_ADDON=ON` 触发 `sdk/electron` + `cmake/package_electron_sdk.cmake` 打包：

```
dist/
├─ scChatPdf-sdk-qt65-mingw/        Qt + MinGW 宿主
├─ scChatPdf-sdk-qt65-msvc/         Qt + MSVC 宿主（另有 qt515-mingw / qt515-msvc）
│  ├─ include/（v2 + v3 头）
│  ├─ lib/（libscChatPdf_qt65.dll.a 或 scChatPdf_qt65.lib）
│  ├─ bin/（scChatPdf_qt65.dll + 全部运行时 DLL + share/poppler + resources/fonts + scChatPdf.ini）
│  ├─ scChatPdfConfig.cmake        可重定位配置包：imported target scChatPdf::scChatPdf
│  └─ scChatPdfConfigVersion.cmake
└─ scpdf-sdk-electron-win-x64/      Electron 宿主（基于 qt65-msvc 构建）
   ├─ include/                      C 头文件（给自行封装用）
   ├─ lib/                          scChatPdf_qt65.lib
   ├─ bin/                          运行时 DLL + share/poppler + resources/fonts + scChatPdf.ini
   ├─ addon/scpdf_addon.node        N-API 插件
   ├─ js/                           @scpdf/pdf-core（index.js / index.d.ts / package.json）
   │  └─ examples/vue3-viewer/      最小 Vue3 + utilityProcess 示例（main/preload/worker/renderer）
   ├─ scChatPdfConfig.cmake / scChatPdfConfigVersion.cmake
   └─ README.md（由 sdk/electron/README.md 拷入）
```

### 5.1 Qt 独立宿主 CMake 示例（已用临时独立工程验证）

```cmake
find_package(scChatPdf CONFIG REQUIRED)  # 指定 scChatPdf_DIR=<sdk> 或拷到 third_party 后加 HINTS
add_executable(NewApp main.cpp)
target_link_libraries(NewApp PRIVATE scChatPdf::scChatPdf)
set_target_properties(NewApp PROPERTIES
  BUILD_RPATH "${scChatPdf_BIN_DIR}")  # Windows 宿主可改用 POST_BUILD 拷 DLL 或 PATH 指向 bin
```

配置包变量：`scChatPdf_VERSION`（1.2.0）、`scChatPdf_INCLUDE_DIR`、`scChatPdf_BIN_DIR`、`scChatPdf_LIBRARY`、`scChatPdf_DLL`、
`scChatPdf_QT_SUFFIX`（qt65/qt515）、`scChatPdf_TOOLCHAIN`（mingw/msvc）；imported target 自动附带 MSVC `/utf-8`
（公开头含 UTF-8 中文注释）。宿主还需保证运行时能加载 `bin/` 下 `scChatPdf_qtXX.dll` 与 Qt/MuPDF/Poppler DLL（复制或加入 PATH）。

### 5.2 Electron 独立宿主接入（已用 `tests/smoke_electron_sdk.cjs` 验证）

```cmake
# 重新生成 Electron SDK（需 vcvars64 + Node 头/库）：
cmake -S . -B build/qt65-msvc -DSC_PDF_BUILD_SDK=ON -DSC_PDF_BUILD_ELECTRON_ADDON=ON
cmake --build build/qt65-msvc --target scpdf_addon
```

```js
// utilityProcess worker 内
const pdf = require('<sdk>/js');
const view = await pdf.openView('D:/docs/demo.pdf', '', 0);
const img = await view.renderPage(0, 800, 1100, 3); // RGBA8888 Buffer
view.close();
const edit = await pdf.openEdit('D:/docs/demo.pdf');
await edit.rotatePage(0, 90);
await edit.save('D:/docs/out.pdf');
edit.close();
```

完整 API/错误码/线程与路径解析见 [sdk/electron/README.md](../sdk/electron/README.md)。

---

## 6. 风险与 POC 清单

| 风险 | 说明 | 应对 |
|---|---|---|
| Headless 渲染依赖 Qt 应用对象 | 当前 DLL 链接 Qt Gui/Widgets；MuPDF/Poppler 渲染路径若不创建 `QApplication` 可能个别 API 不可用 | M0/M1 先做 POC：无 Qt 应用对象下渲染 RGBA 缓冲；不满足则拆无 Widgets 的 headless 变体/移除依赖，而不是让 Electron 起 Qt 事件循环 |
| headless 变体拆分粒度 | Poppler-qt 强依赖 Qt Gui（`renderToImage` 返回 QImage），完全去 Qt 不可行；Widgets 依赖只来自 PdfPreviewWidget | headless 变体 = Qt Core + Gui（去 Widgets），可省 Qt6Widgets；MuPDF-only headless 可进一步完全去 Qt：渲染 blit 改为直写调用方 RGBA 缓冲，Qt 依赖仅剩 QSettings/QProcess/QTemporaryFile（Core 级）。M0 POC 量化：无应用对象渲染可用性、去 Widgets 后体积/加载差异 |
| DLL 加载即拉起 Qt6Widgets | 静态注册的控件类不实例化则无副作用，需 POC 确认 | M0 POC 覆盖：仅加载 DLL（不调 Preview_*），验证无 QApplication 下 headless 入口行为 |
| Electron 进程崩溃/卡顿 | 原生插件崩溃影响宿主 | 插件加载在 `utilityProcess`；提供 sidecar 方案切换；长任务全部异步 + 可取消 |
| 大图传输/高频重渲染 | 每页 RGBA 数 MB，连续滚动/缩放频繁请求会卡 | 前端 LRU + 相邻页预取 + 缩放/滚动防抖 + 只渲染可见页；必要时 PNG/压缩帧或共享内存 |
| N-API/Electron 适配 | Electron 主版本/架构更新需重编插件 | 只用标准 N-API（不依赖 node 内部 ABI）；CMake 脚本一键重建；SDK 按 Electron 版本分目录 |
| 双宿主行为不一致 | 两套 overlay 手势/坐标换算差异 | 坐标语义、错误码、撤销语义、验收用例统一由 C API 定义；Vue overlay 与 Qt overlay 共用回归用例集 |
| Qt 运行时污染 | Qt DLL 加载进 Electron 进程可能和宿主其他原生模块冲突 | 插件独立 utilityProcess + 延迟加载需要的 DLL；sidecar 作为兜底 |
| v2/v3 ABI | 新增 Headless API 仍遵循结构体 `{structSize, version}`，仅追加 | 符号 diff 门禁沿用；不让 v2 头变化 |

---

## 7. 排期影响（并入 `EDIT_V3_SCHEDULE.md`）

- **M0**：增加无窗口渲染 POC（确认不创建 Qt 应用对象能出 RGBA 缓冲）。
- **M1**：增加 `PdfView_*` 基础无窗口视图 API（打开/页信息/`RenderPage`/释放），与编辑内核并行（已随 M2 落地：`src/api/PdfModuleEditApi.cpp` 桥接 + `src/View/PdfViewSession`，`OpenFromMemory` 已实现）。
- **M2/M3**：M3 交付 Electron SDK 雏形（N-API 插件 + `@scpdf/pdf-core` 类型封装 + Vue3 最小渲染示例），让 Electron 新项目可在 M3 就接入只读 + 页面/文档级编辑。
- **M4**：`FindText/GetTextQuadsInRects` 同时挂到 `PdfView_*` 与 `PdfEdit_*`，供 Vue3 overlay 与 Qt overlay 共用（2026-12-31 工作区已落地：`PdfEdit_FindText/GetTextQuadsInRects/AddTextMarkup/AddTextAnnot/AddFreeText/AddInk/AddShape/ListAnnotations/DeleteAnnotation` 与 `PdfView_GetTextQuadsInRects`；标注接入撤销栈/批量事务，保存与快照前统一 `pdf_update_page` 刷新 appearance；viewer 增加「标注」演示菜单；新增 `tests/smoke_v3_m4.py`，2027-01-01 Windows 四预设清理重建后 149/149 通过）。
- **M5**：`PdfEdit_AddTextBox/AddImage/AddWatermark/FlattenAnnotations/ResolveTextFont` 工作区已落地，字体按“嵌入复用→系统同名→近似→OFL 兜底”四态返回并在 Save/ExportBuffer 时子集化；SDK/Qt/Electron 包新增 `bin/resources/fonts/`；viewer 增加「内容」演示菜单；新增 `tests/smoke_v3_m5.py`，2027-01-01 Windows 四预设清理重建后 144/144 通过。
- **M6**：工作区已落地——表单 `ListFormFields/SetFormFieldValue/FlattenForm`（`PdfEditFormOps.*`）、工作副本渲染 `PdfEdit_RenderPage`（`PdfEditRenderOps.*`）、`PdfModule_Preview_LoadFromMemory/ReloadFromMemory`、`PdfEdit_BindPreview/SetAutoPreviewRefresh/RefreshPreview`、`SetTool/GetTool`、Changed/Progress 回调；Qt 预览控件内置 `PdfEditOverlay`（`src/ui/edit/` + `PdfEditOverlayBridge.*`）；Electron 插件与 JS/TS 包装追加原生渲染/表单方法，Vue3 示例增加表单与脱敏选区参考 overlay；viewer 新增「表单」「工具」菜单并切到内存预览刷新；新增 `tests/smoke_v3_m6.py`，2027-01-01 Windows 四预设清理重建后 154/154 通过（Electron 插件编译通过、`smoke_electron_sdk.cjs` 40/40）。
- **M7**：补齐 Electron SDK 最终版、JS 类型文档与双宿主验收（Vue3 overlay 覆盖高亮/脱敏/文本/签名等）。
