# scChatPdf v3 编辑功能设计方案

- 文档状态：方案定稿，实施中（进度以 [docs/EDIT_V3_SCHEDULE.md](EDIT_V3_SCHEDULE.md) 为准；最近同步 2026-12-30：M1、M2、M3 已完成，SDK/Electron SDK 雏形/导出符号与冒烟脚本已落地，回归结果见 `tests/README.md`）
- 冻结基线：git tag `v1.0.0`（commit `93bd832`，`scChatPdf 1.0.0` / C API v2.0.0）
- 适用范围：`PdfModule` 核心 DLL（增量加入编辑能力） + 新宿主项目（link DLL，负责对接与 UI）

---

## 1. 目标与范围

### 1.1 核心目标

在**同一个 `scChatPdf_qtXX.dll`** 内增量加入 PDF 编辑能力，满足"不开 WPS 会员也能改 PDF"的常用高级需求：

- 文档/页面级：合并、拆分、提取、删页、插空白页、重排、旋转、裁剪、元数据、加密/解密/权限、压缩优化
- 标注级：高亮、下划线、删除线、便签、自由手绘、线/箭头/矩形/椭圆、图片/签名/印章、文字/图片水印、注释展平
- 内容叠加级：新增文本框（含中文字体嵌入与子集化）、表单填写/展平
- 安全/脱敏级：区域涂黑、按搜索词批量涂黑、覆盖式"改字"（脱敏 + 叠加新文本）

### 1.2 能力边界

| 能力 | 说明 |
|---|---|
| ✅ 完整支持 | 页面管理、合并拆分、加密/权限、压缩优化、批注/水印/签名/盖章、新增文本、表单填写、脱敏 |
| ⚠️ 有限支持 | "修改原正文"仅做擦除原字 + 覆盖新文本，不重排；注释/表单展平保真度需 POC 确认；扫描件无文本层，只能标注/盖章/涂黑 |
| ❌ 明确不做 | 类 Word 流式重排编辑、OCR、PDF↔Office 转换、数字证书(PKI)签章、复杂矢量重绘 |

### 1.3 版本与冻结策略

| 项 | 约定 |
|---|---|
| v2 基线 | `include/scChatPdfApi.h` **不再做任何改动**（字节级冻结），v2 导出符号与行为保持不变；已 tag `v1.0.0` |
| v3 新增 | 新增 `include/scChatPdfEditApi.h`，API 版本 `3.0`；DLL 工程版本 M3 基线为 `1.1.0`、M0~M6 收口冻结为 `1.2.0`、M7 收口为 `1.3.0`（tag `v3.0`），产物名/导出名不变（`scChatPdf_qt65.dll` / `scChatPdf_qt515.dll`） |
| ABI 规则 | 纯 C ABI，仅新增导出符号；不删改已有函数；新结构体首部固定 `{ int structSize; int version; }`，后续只允许追加字段；DLL 分配的内存必须由 DLL 释放（`PdfEdit_FreeBuffer` 等） |
| 兼容性 | 同工具链的旧宿主（如 scChat）直接替换 DLL 即可，无需重编；新项目通过头文件 + 导入库 link DLL |
| 引擎 | 编辑只走 MuPDF（`libmupdf.dll 1.28.2`，编辑 API 已确认齐全）；**Auto 默认引擎已切换为 MuPDF 优先**（失败回退 Poppler），保证预览/编辑引擎一致；Poppler 保持只读回退。未编入 MuPDF（`SCPDF_HAS_MUPDF=0`）时编辑接口全部编为桩，返回 `PDF_EDIT_ERR_UNSUPPORTED` |
| 冻结节奏 | Phase 1/2 实施期间 v3 可局部调整；Phase 3 完成后打 `v3.0` API 冻结 tag，之后只增不改。**里程碑冻结**：2027-01-01 起 M0~M6 已落地接口随 tag `v1.2.0` 先行冻结（只允许追加），M7 的 5 个桩（`RedactRects/Quads/SearchText`、`ReplaceText`、`Optimize`）与 `SetPasswords` 签名在 `v3.0` 前仍暂定 |

---

## 2. 总体架构

```
┌──────────────────────────────────────────────────────────────┐
│ 新项目（宿主）                                               │
│  主窗口 / 工具栏 / 侧边面板（缩略图、注解、表单字段）          │
│  编辑对话框（文字、水印、签名、加密、压缩）/ 快捷键 / 主题      │
└───────────────┬──────────────────────────────────────────────┘
                │ 只 link 导入库 + include 两个头文件（C ABI）
┌───────────────▼──────────────────────────────────────────────┐
│ scChatPdf_qtXX.dll（本仓库，scpdf_core）                      │
│  ├─ C API v2（冻结）：PdfModuleApi.cpp                        │
│  ├─ C API v3（新增）：PdfModuleEditApi.cpp（PdfEdit_* + PdfView_*）  │
│  ├─ 预览控件：PdfPreviewWidget（v2 视图 + v3 工具模式/overlay） │
│  ├─ 编辑内核：src/Edit/                                       │
│  │   PdfEditSession（快照撤销/批量事务）/ PageOps / Save /     │
│  │   AnnotOps / ContentOps / Flatten / FontProvider（占位）    │
│  ├─ 无窗口视图：src/View/PdfViewSession（PdfView_* 会话层）     │
│  ├─ 引擎层：MuPDF（默认，只读 + 编辑）/ Poppler（只读回退）     │
│  ├─ 导出：Html2PdfExporter（wkhtmltopdf）                     │
│  └─ 日志：LoggerAdapter（spdlog）                             │
└───────────────┬──────────────────────────────────────────────┘
                │ MuPDF C API（pdf_document / pdf_page / pdf_write_options…）
          libmupdf.dll 1.28.2（已随包）
```

### 2.1 模块拆分（全部为新增，不动只读路径）

```
include/scChatPdfEditApi.h        v3 编辑 C API（独立头，内含 v2 头引用或自包含基础类型）
src/api/PdfModuleEditApi.cpp      C API v3 桥接（PdfEdit_* + PdfView_*，句柄校验、错误缓冲）
src/View/
  PdfViewSession.h/.cpp           无窗口视图会话封装（open/openFromMemory/findText/renderPage/热切引擎/错误码）
src/Edit/
  PdfEditSession.h/.cpp           会话生命周期、内存工作副本、快照撤销/重做、批量事务、错误缓冲、页信息
  PdfEditPageOps.cpp              删除/移动/插空白页/插入 PDF/提取/CropBox + 页坐标换算
  PdfEditAnnotOps.cpp             高亮/下划线/删除线/便签/手绘/形状/图片/签名/水印（M4/M5 占位）
  PdfEditContentOps.cpp           文本叠加/表单/脱敏/覆盖改字/查找（M5~M7 占位）
  PdfEditFlatten.cpp              注释/表单展平（M5 占位）
  PdfEditSave.cpp                 保存选项归一、full/incremental 序列化、buffer 导出
  PdfEditFontProvider.h/.cpp      内置中文字体 + 自定义字体加载/子集化（M5 占位）
src/ui/edit/                      预览控件内的编辑工具模式与 overlay（M6 已落地：PdfEditOverlay / PdfEditToolController）
  PdfEditOverlay.h/.cpp           文本选区/框选/拖拽/控制点/文本输入浮层
  PdfEditToolController.h/.cpp    工具状态机 → 调用 PdfEdit 内核
resources/fonts/                  （Phase 2）内置开源中文字体（OFL）
docs/EDIT_V3_PLAN.md              本方案
```

> 与初稿的差异（2026-12-30 按代码现状核对）：未单独建 `PdfEditTypes.h`、`PdfEditHistory.h/.cpp`（快照撤销内联在 `PdfEditSession`，操作日志重放未做）、`MuPdfEditDoc.h/.cpp`（编辑侧工作副本直接基于 `MuPdfContext + pdf_document*`，只读封装仍为引擎层 `MuPdfDocument`）；新增无窗口视图 `src/View/PdfViewSession`（`PdfView_*` 桥接并入 `PdfModuleEditApi.cpp`，原独立 `PdfModuleViewApi.cpp` 已合并删除）；引擎层 `IPdfDocument` 增补纯虚 `pageRotation(int page)`（MuPDF/Poppler 均已实现）。

---

## 3. C API v3 草案（`include/scChatPdfEditApi.h`）

### 3.1 通用约定

- 错误码：`0` 成功；负值失败（见下表）。所有会失败的接口末尾可带 `char* err, int errLen`（可传 `NULL, 0`），写入 UTF-8 错误信息并保证 `\0` 结尾；另提供 `PdfEdit_LastError` 查询最近一次错误。
- 坐标：**页面显示坐标 pt，左上原点，已含 `/Rotate` 与 CropBox**，与 v2 预览/搜索 quad 一致；单页（非连续模式）下与控件坐标只差滚动/缩放换算。
- 字符串：全部 UTF-8（路径、文本、字段名、错误信息）。
- 内存：由 DLL 返回的指针必须由对应 `PdfEdit_Free*` 释放；不得跨 CRT 释放。
- 回调：全部在创建句柄的主线程（GUI 线程）派发；回调内禁止同步调用 `PdfEdit_Close` / `PdfModule_Preview_Detach` / `PdfModule_Destroy`（内部排队或延迟执行）。
- 结构体：首字段 `int structSize; int version;`，调用方填 `sizeof(结构体)` 与 `PDF_EDIT_API_VERSION`，DLL 按 `structSize` 做兼容读取。
- 页码：`PdfEdit_*` 一律 0-based（`page = -1` 表示全部页的接口见各自注释）；`PdfView_*` 桥接对外 1-based（`PdfViewSession` 内部 0-based，桥接 ±1；口径见 `docs/HOST_INTEGRATION.md` §2「实现口径」）。

错误码草案：

```c
enum {
    PDF_EDIT_OK = 0,
    PDF_EDIT_ERR_INVALID_ARG   = -1,   // 参数非法
    PDF_EDIT_ERR_NOT_OPEN      = -2,   // 会话未打开
    PDF_EDIT_ERR_PASSWORD      = -3,   // 需要密码
    PDF_EDIT_ERR_BAD_PASSWORD  = -4,   // 密码错误
    PDF_EDIT_ERR_PERMISSION    = -5,   // 文档权限不允许编辑
    PDF_EDIT_ERR_UNSUPPORTED   = -6,   // 未编入 MuPDF 或引擎不支持
    PDF_EDIT_ERR_IO            = -7,   // 读/写文件失败
    PDF_EDIT_ERR_CORRUPT       = -8,   // PDF 损坏
    PDF_EDIT_ERR_CANCELLED     = -9,   // 被取消
    PDF_EDIT_ERR_OOM           = -10,  // 内存不足
    PDF_EDIT_ERR_STATE         = -11,  // 状态不允许（如无 undo 可做）
    PDF_EDIT_ERR_BUSY          = -12,  // 会话忙
    PDF_EDIT_ERR_INTERNAL      = -13   // 其它内部错误
};
```

### 3.2 基础类型

```c
typedef void* PdfEditHandle;

typedef struct { int structSize; int version; } PdfEditHeader;

typedef struct { double x, y; } PdfEditPoint;                  // 页面显示坐标 pt，左上原点
typedef struct { double x, y, w, h; } PdfEditRect;
typedef struct { PdfEditPoint ul, ur, ll, lr; } PdfEditQuad;   // 与搜索命中 quad 一致
typedef struct { unsigned char r, g, b, a; } PdfEditColor;     // a: 0~255

typedef struct {
    PdfEditHeader h;
    int rotation;          // 0/90/180/270（显示方向抵消后的绝对角度）
    double widthPt, heightPt;
    double cropX, cropY, cropWPt, cropHPt;
    double mediaX, mediaY, mediaWPt, mediaHPt;   // M2 追加：MediaBox（用户空间坐标）
} PdfEditPageInfo;
```

### 3.3 生命周期 / 历史 / 保存

```c
// 打开（独立编辑会话，不依赖预览句柄）
// password 传 NULL 或 "" 表示无密码；无编辑权限返回 PDF_EDIT_ERR_PERMISSION
int  PdfEdit_Open(const char* pdfPath, const char* password,
                  PdfEditHandle* outHandle, char* err, int errLen);
int  PdfEdit_OpenFromMemory(const void* data, int len, const char* password,
                            PdfEditHandle* outHandle, char* err, int errLen);
void PdfEdit_Close(PdfEditHandle h);

int  PdfEdit_GetPageCount(PdfEditHandle h);
int  PdfEdit_GetPageInfo(PdfEditHandle h, int page, PdfEditPageInfo* out);
int  PdfEdit_IsModified(PdfEditHandle h);

// 撤销/重做
int  PdfEdit_Undo(PdfEditHandle h);
int  PdfEdit_Redo(PdfEditHandle h);
int  PdfEdit_CanUndo(PdfEditHandle h);          // 1/0
int  PdfEdit_CanRedo(PdfEditHandle h);          // 1/0
int  PdfEdit_SetHistoryLimit(PdfEditHandle h, int maxSteps, int maxSnapshotBytes);

// 批量事务：合并为一步撤销（如"全页加水印"）
int  PdfEdit_BeginBatch(PdfEditHandle h, const char* name);
int  PdfEdit_EndBatch(PdfEditHandle h);         // 提交
int  PdfEdit_CancelBatch(PdfEditHandle h);      // 回滚

// 保存选项
typedef struct {
    PdfEditHeader h;
    int mode;               // 0=Auto（批注/表单走增量，结构变更走全量）1=Full 2=Incremental
    int garbage;            // 0~3，全量时对象回收/去重，默认 2
    int compress;           // 0/1 流压缩（默认 1）
    int compressImages;     // 0/1
    int compressFonts;      // 0/1
    int makeBackup;         // 覆盖已有文件时先写 <out>.bak（默认 1）
    int preserveMetadata;   // 默认 1
    int encryptMode;        // 0=Keep 原加密 1=None 2=User（重设密码/权限）
    const char* userPassword;
    const char* ownerPassword;
    unsigned int permissions; // 位掩码，见 PDF_EDIT_PERM_*
    int linearize;          // 0/1 快速 Web 查看（默认 0）
} PdfEditSaveOptions;

typedef struct {
    PdfEditHeader h;
    int maxImageDpi;        // 超过则降采样（0=不处理）
    int jpegQuality;        // 1~100（0=不重编码）
    int removeMetadata;     // 0/1
} PdfEditOptimizeOptions;

int PdfEdit_Save(PdfEditHandle h, const char* outPath,
                 const PdfEditSaveOptions* opt, char* err, int errLen);
int PdfEdit_ExportBuffer(PdfEditHandle h, const PdfEditSaveOptions* opt,
                         void** outData, int* outLen, char* err, int errLen);
void PdfEdit_FreeBuffer(void* data);

// 加密/权限（也可在保存选项里做）
int PdfEdit_SetPasswords(PdfEditHandle h, const char* userPassword,
                         const char* ownerPassword, unsigned int permissions);
```

`PDF_EDIT_PERM_*` 位掩码参照 PDF 标准权限：Print / Modify / Copy / Annotate / FormFill / Extract / Assemble / PrintHighRes。

### 3.4 查找与文本几何（高亮/脱敏的前置）

```c
typedef struct {
    int page;
    int quadCount;
    PdfEditQuad* quads;     // 由 PdfEdit_FreeHits 释放
} PdfEditTextHit;

int  PdfEdit_FindText(PdfEditHandle h, const char* query, int page /*-1=全部*/,
                      int caseSensitive, PdfEditTextHit** outHits, int* outCount,
                      char* err, int errLen);
void PdfEdit_FreeHits(PdfEditTextHit* hits, int count);

// 取页面上若干矩形内的文本 quads（给框选高亮/框选脱敏用，rects 传 NULL 表示整页）
int  PdfEdit_GetTextQuadsInRects(PdfEditHandle h, int page,
                                 const PdfEditRect* rects, int rectCount,
                                 PdfEditQuad** outQuads, int* outCount,
                                 char* err, int errLen);
void PdfEdit_FreeQuads(PdfEditQuad* quads);
```

### 3.5 页面 / 文档操作（Phase 1）

```c
int PdfEdit_DeletePages(PdfEditHandle h, const int* pages, int count);
int PdfEdit_MovePage(PdfEditHandle h, int from, int to);
int PdfEdit_RotatePage(PdfEditHandle h, int page, int degrees);      // 绝对角度 0/90/180/270
int PdfEdit_SetPageRotation(PdfEditHandle h, int page, int degrees); // 同 RotatePage，语义更明确
int PdfEdit_InsertBlankPage(PdfEditHandle h, int at, double widthPt, double heightPt);
// pages 传 NULL/count=0 表示插入全部页
int PdfEdit_InsertPdf(PdfEditHandle h, int at, const char* srcPath, const char* srcPassword,
                      const int* pages, int count, char* err, int errLen);
int PdfEdit_ExtractPages(PdfEditHandle h, const int* pages, int count,
                         const char* outPath, const PdfEditSaveOptions* opt,
                         char* err, int errLen);
int PdfEdit_SetCropBox(PdfEditHandle h, int page, const PdfEditRect* rect); // NULL 重置
int PdfEdit_SetMetadata(PdfEditHandle h, const char* key, const char* value);
// key: "title" / "author" / "subject" / "keywords" / "creator" / "producer"

// 常用配方（宿主按需组合）：
//   合并：Open(A) → InsertPdf(at=末尾, B, 全部) → Save(out)
//   拆分：Open(A) → 循环 ExtractPages([i], 1, out_i)
```

### 3.6 标注 / 水印 / 签名（Phase 2）

```c
typedef struct {
    PdfEditHeader h;
    PdfEditColor color;
    PdfEditColor interiorColor;  // 形状填充，a=0 表示不填充
    double strokeWidthPt;        // <=0 使用默认
    double opacity;              // 0~1，默认 1
    int dash;                    // 0 实线 1 虚线
    double fontSizePt;           // 便签/文本
    int alignment;               // 0 左 1 中 2 右
    double rotationDeg;          // 文本/水印旋转
} PdfEditAnnotStyle;

int PdfEdit_AddTextMarkup(PdfEditHandle h, int page, const PdfEditQuad* quads, int quadCount,
                          int kind /*0高亮 1下划线 2删除线 3波浪线*/,
                          const PdfEditAnnotStyle* style);
int PdfEdit_AddTextAnnot(PdfEditHandle h, int page, PdfEditPoint at,
                         const char* text, const PdfEditAnnotStyle* style);   // 便签批注
int PdfEdit_AddFreeText(PdfEditHandle h, int page, PdfEditRect rect,
                        const char* text, const PdfEditAnnotStyle* style);
int PdfEdit_AddInk(PdfEditHandle h, int page,
                   const PdfEditPoint* points, int pointCount,
                   const int* strokeStarts, int strokeCount,               // 分段手绘/签名
                   const PdfEditAnnotStyle* style);
int PdfEdit_AddShape(PdfEditHandle h, int page, int shape /*0线 1箭头 2矩形 3椭圆*/,
                     PdfEditRect rect, const PdfEditAnnotStyle* style);

// 图片/签名盖章：imgPath 支持 PNG（含透明）/JPG；rect 用页面坐标定位
int PdfEdit_AddImage(PdfEditHandle h, int page, PdfEditRect rect,
                     const char* imgPath, double opacity, int keepAspect);

// 水印：text 与 imgPath 二选一；pages=NULL/count=0 表示全部页
typedef struct {
    PdfEditHeader h;
    const char* text;
    const char* imgPath;
    double fontSizePt;
    PdfEditColor color;
    double opacity;
    double rotationDeg;       // 默认 -45
    int tile;                 // 0 居中单个 1 平铺
    double scale;             // 图片水印缩放
    int behindContent;        // 0 内容之上 1 内容之下
} PdfEditWatermarkStyle;

int PdfEdit_AddWatermark(PdfEditHandle h, const PdfEditWatermarkStyle* style,
                         const int* pages, int pageCount);

// 注解管理
int PdfEdit_ListAnnotations(PdfEditHandle h, int page, PdfEditAnnotInfo** out, int* count);
int PdfEdit_DeleteAnnotation(PdfEditHandle h, int page, int annotIndex);
int PdfEdit_FlattenAnnotations(PdfEditHandle h, const int* pages, int pageCount, int flags);
```

### 3.7 文本 / 表单 / 脱敏 / 优化（Phase 2~3）

```c
// 新增文本框（覆盖式添加，不改变原内容流文本）
typedef struct {
    PdfEditHeader h;
    const char* fontPath;       // NULL = 内置中文字体；可指定 TTF/OTF/TTC
    double fontSizePt;
    PdfEditColor color;
    int bold;                   // 依赖字体/描边模拟
    int alignment;              // 0 左 1 中 2 右
    double lineHeight;          // 1.0 倍行高基准
    double opacity;
    int autoWrap;               // 1 自动换行
    int backgroundRgb;          // -1 无背景；否则 0xRRGGBB 填充矩形
} PdfEditTextStyle;

int PdfEdit_AddTextBox(PdfEditHandle h, int page, PdfEditRect rect,
                       const char* text, const PdfEditTextStyle* style);

// 表单
typedef struct {
    PdfEditHeader h;
    int page;                   // -1 表示跨页字段
    PdfEditRect rect;
    int type;                   // 0 文本 1 复选 2 单选 3 下拉 4 签名
    int readOnly;
    const char* name;           // 字段名（UTF-8）
    const char* value;
} PdfEditFormFieldInfo;

int PdfEdit_ListFormFields(PdfEditHandle h, PdfEditFormFieldInfo** out, int* count);
void PdfEdit_FreeFormFields(PdfEditFormFieldInfo* fields, int count);
int PdfEdit_SetFormFieldValue(PdfEditHandle h, const char* fieldName, const char* value);
int PdfEdit_FlattenForm(PdfEditHandle h, int flags);

// 脱敏（真实移除内容，不仅是画黑块）
typedef struct {
    PdfEditHeader h;
    int fillRgb;                // 0xRRGGBB 填充色，默认 0x000000
    int removeMetadata;         // 0/1
    int fill;                   // 1 填充黑块 0 透明删除
} PdfEditRedactOptions;

int PdfEdit_RedactRects(PdfEditHandle h, int page, const PdfEditRect* rects, int count,
                        const PdfEditRedactOptions* opt);
int PdfEdit_RedactQuads(PdfEditHandle h, int page, const PdfEditQuad* quads, int count,
                        const PdfEditRedactOptions* opt);
int PdfEdit_RedactSearchText(PdfEditHandle h, const char* query,
                             int page /*-1=全部*/, const PdfEditRedactOptions* opt);
// 覆盖式"改字" = 对匹配文本脱敏 + 在原位置叠加新文本（不重排）
int PdfEdit_ReplaceText(PdfEditHandle h, const char* oldText, const char* newText,
                        int page, const PdfEditTextStyle* style);

// 优化/压缩（图片降采样、重编码等）
int PdfEdit_Optimize(PdfEditHandle h, const PdfEditOptimizeOptions* opt,
                     char* err, int errLen);
```

### 3.8 预览联动与编辑工具模式（Phase 2）

> 多技术栈（Qt / Electron）宿主与无窗口 `PdfView_*` 渲染 API 见 [docs/HOST_INTEGRATION.md](HOST_INTEGRATION.md)；`PdfView_*` 与 `PdfEdit_*` 属同一 v3 头文件，编辑内核不依赖 QWidget。

```c
// 新增：从内存加载/重载预览，保持当前页/缩放/视图模式（v2 头不变，声明在 v3 头）
int PdfModule_Preview_LoadFromMemory(PdfHandle h, const void* data, int len,
                                     char* errMsg, int errBufLen);
int PdfModule_Preview_ReloadFromMemory(PdfHandle h, const void* data, int len,
                                       char* errMsg, int errBufLen);

// 把编辑会话绑定到预览句柄：编辑/撤销/重做后自动导出 buffer 并刷新预览（默认开启）
int PdfEdit_BindPreview(PdfEditHandle hEdit, PdfHandle hPreview);
int PdfEdit_SetAutoPreviewRefresh(PdfEditHandle hEdit, int enabled);
int PdfEdit_RefreshPreview(PdfEditHandle hEdit);   // 手动刷新一次

// 预览控件内编辑手势层：工具模式由宿主工具栏切换
enum {
    PDF_EDIT_TOOL_NONE = 0,
    PDF_EDIT_TOOL_SELECT_TEXT,     // 文本选择（输出 quads，供宿主高亮/涂黑按钮用）
    PDF_EDIT_TOOL_HIGHLIGHT,
    PDF_EDIT_TOOL_UNDERLINE,
    PDF_EDIT_TOOL_STRIKEOUT,
    PDF_EDIT_TOOL_REDACT_RECT,
    PDF_EDIT_TOOL_NOTE,
    PDF_EDIT_TOOL_TEXTBOX,
    PDF_EDIT_TOOL_INK,
    PDF_EDIT_TOOL_SHAPE_LINE,
    PDF_EDIT_TOOL_SHAPE_RECT,
    PDF_EDIT_TOOL_SHAPE_ELLIPSE,
    PDF_EDIT_TOOL_IMAGE,
    PDF_EDIT_TOOL_FORM_FIELD
};

int PdfEdit_SetTool(PdfEditHandle hEdit, int tool, const PdfEditAnnotStyle* annotStyle);
int PdfEdit_GetTool(PdfEditHandle hEdit);

// 宿主回调：变更通知（用于刷新保存/撤销按钮、状态栏、侧栏列表）
typedef void (*PdfEditChangedCallback)(PdfEditHandle hEdit, int reason, void* userData);
// reason: 0 文档内容变化 1 undo/redo 状态变化 2 选区变化 3 工具产生待定对象
int PdfEdit_SetChangedCallback(PdfEditHandle hEdit, PdfEditChangedCallback cb, void* userData);

// 长任务进度/取消（保存、优化、脱敏、大文件插入）
typedef int (*PdfEditProgressCallback)(int done, int total, const char* stage, void* userData);
// 返回 0 继续，非 0 取消（接口返回 PDF_EDIT_ERR_CANCELLED）
int PdfEdit_SetProgressCallback(PdfEditHandle hEdit, PdfEditProgressCallback cb, void* userData);
```

### 3.9 最小调用示例

```c
// 1) 创建预览并挂载
PdfHandle preview = PdfModule_Create();
PdfModule_Preview_Attach(preview, hostWid);
PdfModule_Preview_Load(preview, "in.pdf", err, sizeof(err));

// 2) 打开编辑会话并绑定预览
PdfEditHandle edit = NULL;
PdfEdit_Open("in.pdf", NULL, &edit, err, sizeof(err));
PdfEdit_BindPreview(edit, preview);

// 3) 页面操作 + 高亮搜索词
PdfEdit_RotatePage(edit, 0, 90);
PdfEditTextHit* hits = NULL; int hitCount = 0;
PdfEdit_FindText(edit, "机密", -1, 0, &hits, &hitCount, err, sizeof(err));
for (int i = 0; i < hitCount; ++i) {
    PdfEdit_AddTextMarkup(edit, hits[i].page, hits[i].quads, hits[i].quadCount,
                          0 /*高亮*/, NULL);
}
PdfEdit_FreeHits(hits, hitCount);

// 4) 保存（原子写 + 备份），关闭
PdfEditSaveOptions opt = {0};
opt.structSize = sizeof(opt); opt.version = PDF_EDIT_API_VERSION;
opt.mode = 0; opt.makeBackup = 1;
PdfEdit_Save(edit, "out.pdf", &opt, err, sizeof(err));
PdfEdit_Close(edit);
```

---

## 4. 核心机制设计

### 4.1 编辑会话与内存工作副本

- `PdfEdit_Open` 用 MuPDF 打开文档，校验密码与 `pdf_has_permission(PDF_PERM_EDIT)`，把文档对象包装为 `MuPdfEditDoc`。
- 会话持有独立 `fz_context` + `pdf_document*`；所有修改只作用于内存对象，**不触碰原文件**。
- 保存/导出前不落盘；"编辑 → 预览" 通过 `PdfEdit_ExportBuffer` 写入 `fz_buffer`，再交给预览内存流重载。

### 4.2 撤销 / 重做

- MuPDF 没有内建 undo。当前实现（`PdfEditSession`）为 **全量内存快照**：
  - 每次修改前 `snapshotBeforeMutation` 把当前工作副本序列化为字节快照压入撤销栈（明文、`garbage=0`），并清空重做栈；`Undo`/`Redo` 即换回相邻快照。
  - 步数上限默认 `maxSteps=20`，由 `PdfEdit_SetHistoryLimit` 调整（超出按 FIFO 淘汰最旧快照）；`maxSnapshotBytes` 参数暂未启用（预留，M7 再补字节预算）。
  - 事务 `BeginBatch` 时压一份起点快照，事务内修改不再压栈/清重做；失败或 `CancelBatch` 用起点快照整体回滚并复位事务状态，`EndBatch` 提交后事务内全部变更合并为一步撤销。
  - 初稿设想的"操作日志 + 重放"未实现，后续如体积/性能需要再补。
- 所有 `Undo/Redo/Save` 互斥，同一时刻仅一个变更操作；`Save` 成功后清空历史并更新基线。

### 4.3 保存流程

1. 校验权限/状态；`Save` 目标路径若已存在且 `makeBackup=1`，先把原文件复制为 `<out>.bak`（同目录、UTF-8 路径处理见风险）。
2. 选择写入方式：
   - **Auto**：只有批注/表单/水印等追加型对象时用 `do_incremental=1`；有删页/合并/旋转/脱敏/文本内容写入时用全量（`do_garbage=2, do_compress=1`）。
   - 全量写入对象流/压缩/字体子集化按 `PdfEditSaveOptions` 控制。
   - 加密：`do_encrypt` 按 Keep/None/User 设置，保持或重设 user/owner 密码与权限位。
3. 写临时文件（`<out>.tmp.<pid>`）→ `pdf_write_document`/`pdf_save_document` → 成功后原子替换（Windows 用 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`，失败则回退并保留原文件）。
4. 中文路径：需实测 `fz_new_output_with_path` / `pdf_save_document` 对非 ASCII 路径的行为，必要时使用宽路径构造 `fz_output` 或写临时英文路径再移动。
5. 保存成功后重置 `modified=false`，并清理过期快照；可选项：保存后重新加载校验（至少验证页数与首/末页可渲染）。

### 4.4 坐标与页面几何

- 对外统一：显示坐标 pt（左上原点、宽高取 `fz_bound_page` 结果，含旋转与裁剪）。
- 内部换算：编辑侧用 `pdf_page_obj_transform_box(..., FZ_CROP_BOX)` 取页面变换矩阵，显示坐标 ↔ PDF 用户空间用其逆矩阵；换算统一封装在 `PdfEditSession` / `PdfEditPageOps`，所有 Ops 只接受显示坐标。
- 只读侧：`IPdfDocument` 已增补 `pageRotation(int page)`（MuPDF/Poppler 均已实现），供 `PdfView_GetPageInfo` 返回 `/Rotate` 与 `PdfView_FindText` 把命中 quad 从"未旋转 top-left pt"换算到显示坐标。
- 测试用例必须覆盖：A4 常规、`/Rotate 90/180/270`、CropBox 偏移/非零 MediaBox 原点、混合旋转页。

### 4.5 注释与外观

- 创建注解后设置 quad/ink/vertex/color/border/opacity/stamp image 等属性，保存前逐页 `pdf_update_page` 生成 appearance stream，保证外部阅读器（SumatraPDF / Chrome / WPS）显示一致。
- 字体/字号/旋转对 FreeText/文本水印需在 appearance 中正确落字；中文字体嵌入走 4.6。
- **展平**：MuPDF 无现成"一键展平所有注释/表单"接口，Phase 2 先用 POC 验证 `fz_new_pdf_device` 重绘页面（保留矢量/文本或降级栅格）的保真度与体积，再决定 `FlattenAnnotations/FlattenForm` 的实现策略（默认保留可编辑注释，展平为显式选项）。
- **M5 POC 结论（2026-12-31）**：`FlattenAnnotations` 采用「整页 2x 栅格化（含注解外观，白底不透明）叠加到页面内容流顶部 + 删除 `/Annots`」，原页面内容流保留（文字仍可提取/搜索），视觉以栅格页为准。限制：正文变栅格（矢量/文字视觉不再可选中编辑）、单页体积约 6MB（612×792 2x 未压缩位图）。透明底注解层经 `pdf_add_image` 会丢 alpha，因此未采用“仅注解透明图层”方案；`FlattenForm` 仍留 M6。（**2027-01-02 已迭代为生产实现**：`FlattenAnnotations` 默认改为矢量烘焙——注解 `/AP` 作 Form XObject 挂入页面资源后追加裁剪绘制指令并移除 `/Annots`，文字保持可搜索、像素零差；整页栅格降级为 `PDF_EDIT_FLATTEN_RASTER` 显式回退；含 Widget 页自动先 `FlattenForm`；脱敏同步补 Pattern/SMask/Type3 深层过滤，见 `docs/EDIT_V3_SCHEDULE.md` 2027-01-02 条目。）

### 4.6 文本与字体（M5 已落地 `PdfEditFontProvider`）

- 内置两份 OFL 开源中文字体：`resources/fonts/SCPDFSansSC-Regular.ttf`（思源黑体/Noto Sans SC 实例化重命名）与 `SCPDFSerifSC-Regular.ttf`（思源宋体/Noto Serif SC），随 DLL 部署到 `<bin>/resources/fonts/`；`SCPDF_FONT_SOURCE_DIR` 作为源码树回退路径，也可用环境变量 `SCPDF_FONT_DIR` 覆盖；宿主可通过 `PdfEditTextStyle.fontPath` 指定自定义 TTF/OTF/TTC 文件。
- **解析优先级（`PdfEdit_ResolveTextFont` / 绘制时同规则）**：
  1. 复用当前文档已嵌入字体：检查 `ToUnicode` 反查 CID 的字符覆盖（`gid!=0` 且 `fz_bound_glyph` 轮廓非空，避开子集化后仍保留 ToUnicode 的空字形）；字符充足 → `status=EMBEDDED(0)`，新增文字直接写原字体资源名（手写 `BT /F0 Tf ... <CID> Tj ET`，不触发 `pdf_new_pdf_device` 覆盖 `/F0`）；
  2. 嵌入子集缺字 → `status=PARTIAL(1)`，整段切换内置 OFL 近似字体（黑体/宋体按原字体分类），消息列出缺字样例；
  3. 文档未嵌入（仅字体名引用）→ 按字体名查找本机同名字体（Windows `WINDIR\Fonts`、`LOCALAPPDATA\Microsoft\Windows\Fonts`；Linux `/usr/share/fonts` 等），命中 → `status=SYSTEM(2)`；
  4. 找不到同名 → 按衬线/无衬线分类做近似匹配（`status=APPROX(3)`，内置思源黑体/思源宋体）；
  5. 未指定 `fontPath` → 内置黑体（`status=BUILTIN(5)`）；显式文件 → `status=CUSTOM(4)`。
- `PdfEditFontMatchInfo` 向 UI 暴露 `status/coversAll/embedded/missingGlyphCount/matchScore/fontName/token/message`，宿主须把 `message` 原样提示用户（完全匹配/部分可用/外部匹配/近似替换）；`token="@resolved:<n>"` 可回填 `PdfEditTextStyle.fontPath` 复用解析结果（绘制时仍按实际文字重新校验覆盖）。
- 加载与写入：`fz_new_font_from_file` + `pdf_add_cid_font`（Identity-H + ToUnicode，CID=GID）；复用嵌入字体不重复嵌入。
- 保存/导出子集化：`PdfEditSession::serializeCurrent` 在 `Save/ExportBuffer` 时先把工作文档明文序列化到临时 `pdf_document`，执行 `pdf_subset_fonts(ctx,tmp,0,NULL)` 扫描全篇（原文字 + 新增文字）重新生成合并子集，再按调用方 `opt` 写出；工作文档不变（Undo/Redo 快照不子集化，保留完整字形）。保留原加密（`encryptMode==0` 且原 PDF 加密）时跳过子集化以保留密码/权限；子集化失败自动回退直接序列化保证保存不失败；子集化路径强制全量写出（`mode=2` 时按 Full）。
- 文本框排版：按 `rect` 宽度换行（中文按字/英文按词），行高 `fontSize*lineHeight`；支持对齐、透明度和背景填充；文字框绘制走手写内容流 + 页面资源本地化克隆（不污染共享资源字典），旋转/裁剪页用 `pdf_page_transform` 逆矩阵统一显示坐标。
- 缺字状态不静默：嵌入子集缺字整段切 fallback 并在 `message`/UI 标 `PARTIAL`；系统/近似/内置映射都通过 `PdfEditFontMatchInfo` 明示，不悄悄换字体。

### 4.7 图片 / 签名 / 水印

- 图片解码用 MuPDF 从内存字节加载（宿主/会话层用 `QFile` 读入，规避 Windows 中文路径；PNG 透明/JPG/JPEG2000 依赖已随包）；签名 = 透明 PNG 盖章；`AddImage` 同时用于普通图片插入；`pdf_add_image` 自动为透明 PNG 生成 SMask。
- 水印：文字水印复用内置字体生成页面 Overlay；图片水印/平铺按坐标系计算重复矩形；`behindContent` 通过资源/内容流插入顺序控制（`q ... cm /ImScM5_x Do Q` 放在原有内容流之前/之后）。
- 大图需按页面 DPI 降采样（与 `Optimize` 共用工具函数）；M5 当前不做自动降采样，留待 `Optimize`。

### 4.8 脱敏与"覆盖式改字"

- `RedactRects/Quads/SearchText`：创建 Redact 注解 → `pdf_apply_redaction`，真正删除被覆盖的文本/图像内容（非仅绘制黑块）；`fill=0` 时仅删除不填充。
- `RemoveMetadata` 可叠加清除文档信息与 XMP。
- `ReplaceText`：对搜索命中 quad 执行脱敏，再在原 quad 位置 `AddTextBox` 叠加新文本；明确不重排、不保证原字体匹配。

### 4.9 表单

- 遍历 `pdf_widget`/字段树获取字段名、类型、值、矩形、只读属性；`pdf_set_field_value` 写值并 `pdf_update_page` 刷新外观。
- 复选/单选/下拉统一用字符串值协议（如 `"true"/"false"`、选项文本），字段类型通过 `PdfEditFormFieldInfo.type` 暴露给宿主 UI。
- 展平同 4.5 走 POC。

### 4.10 预览联动

- `PdfEdit_BindPreview` 后，会话在每次变更（或批量结束）后：
  1. 序列化工作副本到 `fz_buffer`（Auto 模式，优先内存，不落盘）；
  2. 通过绑定信息在主线程调用预览控件的"内存重载"路径（扩展 `MuPdfDocument` 支持 `fz_open_memory`，新增 v3 头中的 `PdfModule_Preview_LoadFromMemory/ReloadFromMemory`，保留当前页/缩放/视图模式，只失效受影响页缓存）；
  3. 刷新做 ~100ms 防抖，拖动/连续输入期间只在结束时刷新；批量操作只在 `EndBatch` 刷新一次。
- 编辑态建议预览临时切换 MuPDF（保证坐标/渲染一致），关闭会话或解绑后恢复宿主原引擎设置。
- 若预览使用 Poppler 且宿主禁止切换，编辑仍可用，刷新时按当前引擎重载。

### 4.11 编辑手势层（工具模式）

- 所有页面手势都在 `PdfPreviewWidget` 内部完成（它掌握缩放/滚动/页坐标/缓存）：
  - `SELECT_TEXT`：拖拽按文本行/字符命中 → 产出 `quads` 并经 `ChangedCallback` 通知宿主（宿主显示"高亮/下划线/涂黑"操作按钮，或直接调 API）；
  - `HIGHLIGHT/UNDERLINE/STRIKEOUT`：同选择逻辑，松手提交对应 `PdfEdit_AddTextMarkup`；
  - `REDACT_RECT`：框选矩形提交脱敏；
  - `NOTE/TEXTBOX/INK/SHAPE/IMAGE`：拖拽/点击创建，其中 TEXTBOX 用内联 `QTextEdit` 浮层输入，签名为 INK 或 IMAGE 模式；
  - 工具样式（颜色/线宽/字号/字体）由宿主通过 `PdfEdit_SetTool(hEdit, tool, style)` 传入，控件内不提供属性编辑面板。
- 工具产生对象后默认直接提交进编辑会话（可配为"待定"后再由宿主确认）；工具切换/按 Esc 取消当前手势。
- 与 v2 视图行为不冲突：非编辑工具模式下预览交互与 v2 完全一致。

### 4.12 线程与并发

- 编辑会话可运行在 DLL 内部专用线程（或串行执行器）：公开 C API 入口做线程校验/调度，内部 `fz_context` 只在会话线程使用，遵守现有 `ownerThread` 约定。
- API 采用**同步返回 + 回调**模型：长任务（保存/优化/脱敏/大批量插入）通过 `PdfEdit_SetProgressCallback` 汇报进度、支持取消；`ChangedCallback` 始终切回创建句柄的 GUI 线程派发。
- 预览刷新/负载相关调用必须回 GUI 线程执行。
- 错误缓冲、`LastError` 按句柄保存，线程安全；关闭句柄时等待/取消进行中的任务。
- 日志：主路径接入 `SCPDF_LOGI/W/E`，覆盖打开、保存、引擎回退、失败原因、耗时。

### 4.13 文件安全

- 默认不覆盖原文件；覆盖时先备份 + 临时文件原子替换。
- 失败/取消时不破坏原文件与已有产物；临时文件按规则清理。
- 脱敏/删页等破坏性操作必须可撤销；脱敏后的元数据清理仅按选项执行。

---

## 5. 构建、SDK 与交付

### 5.1 CMake 变更（增量）

| 选项/变量 | 默认 | 说明 |
|---|---|---|
| `SC_PDF_ENABLE_EDIT` | `ON` | 编入编辑 API 与 `src/Edit/`；MuPDF 缺失时编入桩实现 |
| `SC_PDF_BUILD_SDK` | `ON` | 生成 SDK 发布目录（头/导入库/运行时/配置包） |
| `SC_PDF_SDK_DIR` | `${PROJECT_SOURCE_DIR}/dist/scChatPdf-sdk-<qtSuffix>-<toolchain>` | SDK 输出目录（`dist/` 已忽略不入库；可指向仓库外或独立新项目的 `third_party/`） |
| `SC_PDF_BUILD_ELECTRON_ADDON` | `OFF` | 构建 N-API 插件并打包 Electron SDK（MSVC + Qt6 + Node 头/库） |
| `SC_PDF_ELECTRON_SDK_DIR` | `${PROJECT_SOURCE_DIR}/dist/scpdf-sdk-electron-win-x64` | Electron SDK 输出目录 |
| `SC_PDF_EDIT_FONT_FILE` | `resources/fonts/...` | 内置字体路径（可覆盖） |
| 工程版本 | `1.3.0` | v3 加入后递增（M3 基线 `1.1.0` → M0~M6 冻结 `1.2.0` → M7 收口 `1.3.0`），产物名不变 |

### 5.2 SDK 目录布局

```
dist/scChatPdf-sdk-qt65-mingw/        （MSVC 为 -msvc；另有 qt515-mingw / qt515-msvc）
├─ include/
│  ├─ scChatPdfApi.h                  （v2 冻结头）
│  └─ scChatPdfEditApi.h              （v3 新头）
├─ lib/
│  └─ libscChatPdf_qt65.dll.a         （MSVC：scChatPdf_qt65.lib）
├─ bin/
│  ├─ scChatPdf_qt65.dll
│  ├─ libmupdf.dll / libpoppler-*.dll / libz-1.dll / Qt6 运行时等其它 DLL
│  ├─ scChatPdf.ini
│  └─ share/poppler/                  （poppler-data）
├─ scChatPdfConfig.cmake              imported target scChatPdf::scChatPdf（相对路径可重定位）
└─ scChatPdfConfigVersion.cmake
```

构建后自动生成 SDK 目录（`src/CMakeLists.txt` POST_BUILD + `cmake/package_sdk.cmake`）；导出符号门禁用 `tests/check_exports.py`
（解析 PE 导出表，校验 v2 基线 + v2/v3 声明符号），同时保持 `SC_PDF_INSTALL_TO` 的原有部署行为。
Electron SDK 雏形输出 `dist/scpdf-sdk-electron-win-x64/`（`include/lib/bin` + `addon/scpdf_addon.node` + `js/@scpdf/pdf-core`
+ `js/examples/vue3-viewer` + `README.md`），由 `SC_PDF_BUILD_ELECTRON_ADDON=ON` 触发，用法见 [sdk/electron/README.md](../sdk/electron/README.md)。

### 5.3 新项目 link 方式（新项目为独立仓库，不在本仓库下建目录）

```cmake
find_package(scChatPdf CONFIG REQUIRED)  # -DscChatPdf_DIR=<SDK 目录> 或 path/to/dist/scChatPdf-sdk-qt65-mingw
target_link_libraries(NewApp PRIVATE scChatPdf::scChatPdf Qt6::Widgets)
# POST_BUILD 拷贝 ${scChatPdf_BIN_DIR} 下 DLL、share/poppler、scChatPdf.ini 到 $<TARGET_FILE_DIR:NewApp>
```

配置包内置 imported target `scChatPdf::scChatPdf`（导入库 + DLL + include 目录，MSVC 自动附带 `/utf-8`），
也保留等价的手工 `IMPORTED SHARED` 写法；变量 `scChatPdf_INCLUDE_DIR` / `scChatPdf_BIN_DIR` / `scChatPdf_LIBRARY` / `scChatPdf_DLL` 可用于部署脚本。

**约束**：新项目必须与 DLL 使用同一 Qt 大/小版本与同一编译器 kit（Qt 6.5.3 MinGW 对 `qt65-mingw`、MSVC 对 `qt65-msvc`，Qt 5.15.2 同理）；不能混用 MSVC 宿主与 MinGW DLL。新项目宿主须有 `QApplication` 与 Qt 事件循环。

---

## 6. 新项目（独立仓库）对接契约

| 归属 | 内容 |
|---|---|
| 核心 DLL（PdfModule） | 全部引擎与编辑内核、预览控件、编辑工具模式/overlay、C API v2+v3、SDK、日志、运行时 DLL 与 `share/poppler` |
| 新项目（宿主 UI） | 主窗口/布局、工具栏/菜单/快捷键、侧边面板（缩略图、注解列表、表单字段、页面管理）、属性对话框（文字/水印/签名/加密/压缩/保存选项）、打开/合并/拆分流程、状态栏/脏标记、主题 |

对接流程建议：

1. 启动：`PdfModule_Create` → `Attach`（宿主 dock widget winId）→ 记忆引擎配置
2. 打开：`PdfModule_Preview_Load` → 需要编辑时 `PdfEdit_Open` + `PdfEdit_BindPreview` → 注册 `ChangedCallback/ProgressCallback`
3. UI 状态：`ChangedCallback(reason=0/1)` 更新保存/撤销/重做可用态、脏标记、侧栏列表
4. 工具：工具栏切换 → `PdfEdit_SetTool(hEdit, tool, style)`；工具选择时宿主自行组合 API（如对选区 quads 调 `AddTextMarkup`/`RedactQuads`）
5. 保存：`PdfEdit_Save`（或另存/加密/压缩）；成功后 DLL 已刷新预览；关闭会话时 `PdfEdit_Close`

---

## 7. 风险与规避

| 风险 | 影响 | 规避 |
|---|---|---|
| 加密/权限文档 | 无权限编辑或保存破坏加密 | 打开即检查 `pdf_has_permission`；区分 user/owner 密码；保存保留/重设加密；专门用例覆盖 |
| 中文/字体 | 新增文字乱码、依赖宿主环境字体 | 内置 OFL 中文字体 + 自定义字体路径 + 保存前子集化；缺字明确报错 |
| 坐标/旋转/CropBox | 注释/文本位置偏移 | 显示坐标统一 API；封装逆变换；覆盖旋转/裁剪/负原点回归用例 |
| 中文路径保存 | 写文件失败或乱码 | 实测 MuPDF 路径行为；必要时宽路径/临时英文名再移动；自动化用例 |
| 保存失败损坏原文件 | 数据丢失 | 内存编辑 + 备份 + 临时文件 + 原子替换；失败保留原文件 |
| 注释外观缺失 | 外部阅读器看不到标注 | 保存前 `pdf_update_page` 生成 appearance；外部阅读器验收 |
| 注释/表单展平保真度 | 展平变栅格/丢矢量/字体被替换 | Phase 2 前 POC；默认不展平；展平作为显式选项并记录限制 |
| 大文件内存/卡顿 | 数百 MB 扫描件卡顿/OOM | 内存上限与取消；后台保存；按页 stext；提示超大文件限制 |
| 工具链/Qt 不匹配 | 新项目 link 失败/运行时崩溃 | SDK 按 qtSuffix+toolchain 分目录，README/对接文档明确矩阵；DLL 启动日志打印版本 |
| 旧宿主回归 | v2 行为受影响 | v2 头与实现不动；导出符号 diff 门禁；用旧宿主做替换 DLL 冒烟 |
| MuPDF 许可 | 分发合规 | 沿用项目既有 MuPDF AGPL/商业许可决策，随宿主分发前确认 |

---

## 8. 性能优化点

- 编辑全部在内存对象树完成；保存/刷新合并批处理，避免每步序列化 PDF。
- 追加型改动（批注/表单/水印）优先 incremental save；结构型改动走全量 + `do_garbage=2 + do_compress`；`Optimize` 才做图片降采样/重编码。
- 预览刷新走内存流 + 脏页失效 + 防抖；批量事务只在结束时刷新一次。
- 字体对象跨操作复用，保存前统一 `pdf_subset_fonts`。
- 搜索/文本几何按页 `stext` 提取，缓存命中页的 stext；大文档不做整本提取。
- 保存/优化/脱敏在会话线程执行并报进度/可取消，UI 线程零阻塞。
- 页管理直接操作页树对象，不重写页面内容流。
- 编辑会话关闭/切换文档时清空 `fz_store` 与页缓存，防止长期运行内存增长。

---

## 9. 迭代路线图

### Phase 1：内核 + 文档/页面级（先解决"只能看"）

- `src/Edit/`：`PdfEditSession / Save / PageOps / AnnotOps(占位) / ContentOps(占位) / Flatten(占位) / FontProvider(占位)`；无窗口视图 `src/View/PdfViewSession`（`PdfView_*` 桥接在 `PdfModuleEditApi.cpp`）
- 功能：打开（含密码/权限）、保存/另存（原子写+备份）、full/incremental、加密/解密/权限、压缩、元数据、删页/插空白/插入 PDF/移动/旋转/裁剪/提取（合并拆分配方）
- `include/scChatPdfEditApi.h`、`PdfModuleEditApi.cpp`、SDK 打包、viewer 演示菜单
- 验收：页面级操作保存后外部阅读器（SumatraPDF/Chrome）显示一致；未授权/损坏/中文路径用例通过；旧宿主替换 DLL 冒烟通过

### Phase 2：批注/水印/签名/文本/表单 + 工具模式

- 标注类 API（高亮/下划线/删除线/便签/手绘/形状）、图片/签名、文字/图片水印、Flatten POC 与实现
- FindText / GetTextQuadsInRects；AddTextBox + 内置中文字体 + 子集化；表单列表/填值/展平
- 预览 `LoadFromMemory/ReloadFromMemory`、`BindPreview` 自动刷新、工具模式与 `src/ui/edit/` overlay；viewer 工具条演示
- 验收：高亮/签名/水印/中文文本/表单填写在外部阅读器显示正确；连续模式/旋转页坐标命中准确；交互流畅无卡顿

### Phase 3：脱敏/改字/优化 + 体验收尾

- RedactRects/Quads/SearchText（真实移除内容）、ReplaceText 覆盖改字、Optimize（图片降采样/重编码、去元数据）
- 完整编辑 UI 体验（交由新项目）：撤销/重做/保存/自动备份状态；批量任务进度与取消
- 性能收尾、日志埋点、SDK `scChatPdfConfig.cmake`
- 验收完成后打 `v3.0` 冻结 tag

---

## 10. 验收与测试矩阵

| 类别 | 用例 |
|---|---|
| 文档 | 多页 A4、混合页尺寸、旋转 90/180/270、CropBox 偏移、非零原点 MediaBox、加密（仅用户密码/仅权限密码/编辑禁止）、损坏文件 |
| 内容 | 中文/英文/数字混排、扫描件（纯图）、含表单（文本/复选/单选/下拉）、已有注释、大图 JPEG2000 |
| 页面操作 | 删/插/移/旋/裁/提取/合并后页数、顺序、尺寸、旋转正确；提取文件可独立打开 |
| 保存 | Full/Incremental/Auto、备份与原子替换、取消保存不破坏原文件、中文路径、只读目录失败提示 |
| 坐标 | 搜索结果 quads → 高亮/涂黑位置与预览像素级对齐（含旋转/裁剪/缩放/连续模式） |
| 交互 | 工具模式切换/取消、回调重入保护、绑定预览自动刷新、解绑与关闭无残留 |
| 兼容 | v2 导出符号清单与基线完全一致；旧宿主替换 DLL 不崩；SDK include/lib/bin 结构在新项目工程 link 通过 |
| 稳定 | 编辑/撤销 100 次内存无增长；保存 100 次无句柄/线程泄漏；后台保存时关闭/切换文档不崩 |
| 外部验证 | 产物用 SumatraPDF / Chrome / WPS 打开，页面、注释、字体、加密行为一致 |

---

## 11. 待确认事项（实施前）

已确认：
- 编辑内核采用 MuPDF，且 Auto 默认引擎切换为 MuPDF 优先（预览与编辑同引擎）。
- 新项目需要同时支持 **Qt 与 Electron** 两种技术栈：DLL 同时提供嵌入式 Qt 预览控件与无窗口 `PdfView_*` Headless C API，编辑内核 `PdfEdit_*` 保持 UI 无关；Electron 侧用 Vue3 渲染/overlay + N-API 插件（或 sidecar）桥接，详见 [docs/HOST_INTEGRATION.md](HOST_INTEGRATION.md)。
- 手势层：Qt 宿主可内置在 DLL 预览控件（`src/ui/edit/`）；Electron 宿主由 Vue3 overlay 调用同一套 C API 实现，不嵌 QWidget。

待确认：
1. Electron 桥接优先选 N-API 原生插件（推荐默认，插件跑在 `utilityProcess`）还是 sidecar 本地服务进程（隔离好、便于后续 Web/多端）？
2. 是否接受随 DLL 分发内置开源中文字体（OFL，约 10MB 级）并可被子集化。**已确认（2026-12-31）**：内置 `SCPDFSansSC-Regular.ttf`（约 11MB）+ `SCPDFSerifSC-Regular.ttf`（约 15MB），OFL 许可随包；保存/导出时子集化。
3. 保存默认策略：默认另存/覆盖时自动 `.bak` 备份 + 原子写。
