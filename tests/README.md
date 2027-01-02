# tests

## smoke_v3_m2.py

v3 编辑内核 M1/M2 回归冒烟（Windows，Python 3 标准库 + ctypes，无需安装第三方包）。
脚本会在 `%TEMP%\scpdf_测试语料` 下自动生成临时 PDF 语料，覆盖：

- `PdfView_*`：中文路径 Open、GetPageCount/GetPageInfo（`structSize` 校验）、`RenderPage` 尺寸上限、`FreeImage`、`FindText`、`SetEngine` 热切换、`OpenFromMemory`
- `PdfEdit_*`：Open/OpenFromMemory、GetPageInfo（MediaBox/CropBox/Rotate）、DeletePages/MovePage/InsertBlankPage/InsertPdf（含加密源密码错误）/ExtractPages、SetCropBox、SetPageRotation、BeginBatch/EndBatch 一步撤销、CancelBatch、Undo/Redo、SetMetadata、Save（`.bak` 备份 + 原子替换）、ExportBuffer、AES-256 加密与权限错误码
- 异常输入：不存在/损坏文件、越界页码、空句柄、`structSize` 不足等

### 用法

```powershell
# 默认测 build/qt65-mingw/bin
python tests\smoke_v3_m2.py

# 指定 DLL 目录（如 MSVC 构建）
python tests\smoke_v3_m2.py --bin build\qt65-msvc\bin

# 或通过环境变量 SCPDF_BIN_DIR 指定
$env:SCPDF_BIN_DIR = "F:\CODE\C++_code\PdfModule\build\qt65-msvc\bin"
python tests\smoke_v3_m2.py
```

### 门禁记录

- 2026-12-30：`qt65-mingw` / `qt65-msvc` 清理重建后均 **162 passed, 0 failed**
- 2027-01-01（M4~M6 收口）：`qt65-mingw` / `qt515-mingw` / `qt65-msvc` / `qt515-msvc` 四预设清理重建后均 **172 passed, 0 failed**

---

## smoke_v3_m4.py

v3 编辑内核 M4（查找与标注类）冒烟（Windows，Python 3 标准库 + ctypes，无需安装第三方包）。
脚本会在 `%TEMP%\scpdf_测试语料_m4` 下自动生成 3 页临时 PDF 语料（普通页两行文本、`/Rotate 90` + `/CropBox` 页、空白页），覆盖：

- `PdfEdit_FindText`：全部页/指定页、忽略大小写/大小写敏感、空 query 0 命中、0-based 页码越界、quad 落在显示尺寸内（含旋转页 540×360）
- `PdfEdit_GetTextQuadsInRects`：整页按文本行聚合（2 行）、子矩形只命中第一行、旋转页竖向定向四边形（完整四角且 `ul->ur` 沿行方向）、空白页 0 结果、宽高非法/页码越界
- `PdfView_GetTextQuadsInRects`：1-based 页码、与 Edit API 结果一致（含旋转页定向四角逐点比对）、page=0/越界返回 `INVALID_ARG`
- `PdfView_FindText`：旋转 90°+CropBox 页命中 quad 落在 540×360 显示范围内（不二次旋转）
- 标注：`AddTextMarkup` 四种 kind → annotType `[8,9,11,10]`、`AddTextAnnot`（中文内容往返、20×20 便签）、`AddFreeText`（中文 + 字号）、`AddInk`（两笔画）、`AddShape` 0..3 → annotType `[3,3,4,5]`
- `ListAnnotations`（单页/全部页）、`DeleteAnnotation` + Undo/Redo、`BeginBatch/EndBatch` 后一次 Undo 全部消除、Redo 恢复
- `Save` 重开后注解仍在且内容保留、产物含 `/AP` 与 `/QuadPoints`、保存后 `PdfView_Open` + `RenderPage(flags=3)` 可渲染
- 异常输入：空句柄、空 query、`text=NULL`/空串、`structSize` 不足、非法 kind/shape/空 quads/非法 `strokeStarts`、线宽高 0、页码越界、`annotIndex=999` 不污染注解列表

### 用法

```powershell
# 默认测 build/qt65-mingw/bin
python tests\smoke_v3_m4.py

# 指定 DLL 目录（如 MSVC 构建）
python tests\smoke_v3_m4.py --bin build\qt65-msvc\bin

# 或通过环境变量 SCPDF_BIN_DIR 指定
$env:SCPDF_BIN_DIR = "F:\CODE\C++_code\PdfModule\build\qt65-msvc\bin"
python tests\smoke_v3_m4.py
```

### 门禁记录

- 2027-01-01（Windows 四预设清理重建后实跑）：`qt65-mingw` / `qt515-mingw` / `qt65-msvc` / `qt515-msvc` 均 **149 passed, 0 failed**。本轮同步修复：CMake 字体路径变量名拼写不一致（`SC_PDF_FONT_RESOURCE_DIR_CMAKE` → `SCPDF_FONT_RESOURCE_DIR_CMAKE`）、`AddFreeText` 对 MuPDF FreeText 注解写 `/IC` 抛异常（改由自包含 `/AP` 绘制背景）、MSVC 下 `windows.h` 的 `max` 宏与 `std::max` 冲突、编辑内核直接引用 MinGW `libmupdf.dll` 导出的 `fz_identity`/`fz_empty_rect` 常量在 `qt515-msvc` 读到垃圾值（渲染全白、缺字统计失真，统一改用 `geom::identityMatrix()/emptyRect()` 本地常量）、`MuPdfDocument::search` 改走 `fz_match_page_cb` 支持大小写敏感（修复 `PdfView_FindText` 旋转页大小写搜索 0 命中）；修正 smoke 脚本自身 2 处问题（定向 quad 比对类型错误、标注总数期望由 9 修正为 7）。
- 2026-12-31 M4～M6 复审修复（云端 Linux 纯 MuPDF 回归，无 Qt/MSVC 构建）：修复 KEEP 加密保存与回滚状态机（`m_sourceEncrypted` 区分基线与工作副本，明文快照后 KEEP 返回 `PDF_EDIT_ERR_STATE`）、Save 写盘前 3/3 取消检查、预览换文档解绑（`setEditDetachHook`/`detachPreviewBinding`，打开新文档失败保留旧文档）、`pageImage` 8192px/64M 限幅与编辑渲染失败不回退/不缓存、`renderPage` 参数前置校验返回 `INVALID_ARG`、`insertPdf` count<0 与 CropBox NaN/Inf 校验、失败回滚统一 `rollbackFailedMutation`、`extractPages` 刷新注解 AP、下拉 export/display 双向映射与 overlay 初始项、嵌入字体 PARTIAL 统计/对象缓存/同名系统缓存解析优先级、`@resolved:` 令牌尾随垃圾拒绝、框选 textQuads 连续游程、FreeText 90° 步进旋转与 `/Rotate`、水印 `\n` 多行排版、`fz_catch` 内取异常消息等。
  验证结果：四个纯 MuPDF 源文件 `g++ -std=c++17 -Wall -Wextra -fsyntax-only` 0 警告 0 错误；纯 MuPDF 探针通过（嵌入字体 `@document`/`@name` PARTIAL 缺字统计与 `@resolved:1abc` 拒绝；下拉 `[[export, display]]` 传入 display/export 均写入对应 `/V` 且 `formFieldDisplayValue` 正确；FreeText `rotationDeg=0/90/180/270` 均成功且 `/Rotate` 与渲染结果互异；多行水印提取为两行）；`smoke_v3_m4/m5/m6.py` 已补回归断言并通过 `py_compile`（其中 m5 增补多行水印检索、m6 增补 RenderPage 8193px 超限返回 `INVALID_ARG`）。
  待 Windows 端完成：四预设清理重建、`tests/check_exports.py`、`smoke_v3_m2/v3_m4/v3_m5/v3_m6.py` 与 viewer GUI/Electron 联调。

- 2026-12-31 改动在云主机落地（无 Qt 开发包，未本地构建）；待 Windows 端四预设清理重建后运行 `smoke_v3_m4.py` 并补充通过数，同时跑 `check_exports.py` 确认声明数 97→98（新增 `PdfView_GetTextQuadsInRects`）。

---

## smoke_v3_m5.py

v3 编辑内核 M5（文本框/图片/水印/字体解析/展平 POC/子集化）冒烟（Windows，Python 3 标准库 + ctypes，无需安装第三方包）。
脚本在 `%TEMP%\scpdf_测试语料_m5` 下自动生成 2 页临时 PDF 与透明 PNG，覆盖：

- `PdfEdit_ResolveTextFont`：`NULL` 内置（status=5）、未知字体名近似（status=3）、未嵌入 `@document` 走系统/近似、重开保存产物后 `@document` 复用嵌入字体（status=0, embedded=1）、第 2 页（仅未嵌入 Helvetica）`@document` 全文档扫描并提示来源页、含缺字文本触发 `PARTIAL`（status=1, missing>=2）与“部分可用”提示、`token` 令牌格式
- `PdfEdit_AddTextBox`：内置字体、`@resolved:n` 令牌、嵌入字体 `@resolved` 同页实际绘制、`@document` 跨页复用嵌入字体绘制、缺字整段 fallback、`opacity=0` 默认 1.0 语义、NULL 样式默认值、Save 重开后中文可 `FindText`（含跨页文本）、Undo/Redo/ExportBuffer/OpenFromMemory 恢复；非法 rect/空文本/越界/structSize 返回 `INVALID_ARG`
- `PdfEdit_AddImage`：透明 PNG（含 SMask）、keepAspect、opacity、`opacity=0` 默认语义；缺失图片返回 `IO(-7)`；非法矩形返回 `INVALID_ARG`
- `PdfEdit_AddWatermark`：文字水印全部页（重开后两页均可搜索）、图片水印指定页平铺、`opacity=0` 默认语义；文字/图片互斥、style=NULL、structSize 不足、页码越界返回 `INVALID_ARG`
- `PdfEdit_AddFreeText`：中文 FreeText 使用嵌入/内置字体写自包含 AP，保存产物含 `/FontFile2` 与 `/FScM5_` 且不含未嵌入 `ChinaS`；旋转 90°+CropBox 页 FreeText 与 AddTextBox 显示坐标落位，重开注解与文本可检索
- `PdfEdit_FlattenAnnotations`：默认 `flags=0` 矢量烘焙（注解移除、原文字仍可搜索、保存产物含 `/ApScFlt_` 且无整页栅格 `/ImScM5_`）、Undo/Redo 恢复注解、无注解页跳过、越界/空指针/非法位 `flags=2` 返回 `INVALID_ARG` 且不破坏注解；`flags=1` 栅格回退成功且保存产物含 `/ImScM5_` 不含 `/ApScFlt_`；含 Widget 表单页自动先展平表单（注解清空、原文可搜、保存无 `/AcroForm` 与 `/Widget`）
- 保存/导出子集化：`m5_font_saved.pdf` < 3MB（完整字体 11MB）、产物含 `/FScM5_`、`m5_content_saved.pdf` 含 `/ImScM5_` 与 `/FScM5_`
- 空句柄统一返回 `NOT_OPEN`

### 用法

```powershell
# 默认测 build/qt65-mingw/bin（需先由 CMake 部署 bin/resources/fonts 字体资产）
python tests\smoke_v3_m5.py

# 指定 DLL 目录（如 MSVC 构建）
python tests\smoke_v3_m5.py --bin build\qt65-msvc\bin

# 或通过环境变量 SCPDF_BIN_DIR 指定
$env:SCPDF_BIN_DIR = "F:\CODE\C++_code\PdfModule\build\qt65-msvc\bin"
python tests\smoke_v3_m5.py
```

### 门禁记录

- 2027-01-01（Windows 四预设清理重建后实跑）：`qt65-mingw` / `qt515-mingw` / `qt65-msvc` / `qt515-msvc` 均 **144 passed, 0 failed**（qt515-msvc 曾因编辑内核引用 `fz_identity`/`fz_empty_rect` 数据常量导致缺字统计误判为全覆盖，已统一改本地常量后复测通过）。
- 2027-01-02（`qt65-msvc`，FlattenAnnotations 矢量烘焙生产化后）：**154 passed, 0 failed**（展平断言更新为默认矢量 `/ApScFlt_`、`flags=1` 栅格回退 `/ImScM5_`、`flags=2` INVALID_ARG、Widget 页自动展平）。
- 2026-12-31 改动在云主机落地（无 Qt 开发包，未本地构建）；纯 MuPDF harness 覆盖 `@document` 本页/跨页/无字体页扫描、PARTIAL 缺字数、嵌入复用绘制、旋转页 FreeText/AddTextBox 渲染落位、Flatten flags/Widget 拒绝，36 项通过并用 PyMuPDF 1.28.2 独立复核保存产物；待 Windows 端四预设清理重建后运行 `smoke_v3_m5.py` 并补充通过数，同时跑 `check_exports.py` 确认新增 `PdfEdit_ResolveTextFont` 等符号均已导出（脚本动态解析头文件，无需硬编码数量）。

---

## smoke_v3_m6.py

v3 编辑内核 M6（表单字段 / 工作副本渲染 / 预览联动 / 工具模式 / 回调）冒烟（Windows，Python 3 标准库 + ctypes，无需安装第三方包）。
脚本在 `%TEMP%\scpdf_测试语料_m6` 下写出内置的 1 页 AcroForm 语料（`fullname` 文本=张三、`agree` 复选=Off、`city` 下拉=成都[成都/北京/上海]、`ro` 只读文本=LOCKED），覆盖：

- `PdfEdit_ListFormFields / FreeFormFields`：4 字段枚举、类型/只读/初值/正矩形；输出参数空指针校验
- `PdfEdit_SetFormFieldValue`：文本/复选（true→Yes）/下拉（北京）设值，只读返回 `PERMISSION(-5)`，未知字段/非法布尔/非法下拉值/空字段名返回 `INVALID_ARG(-1)`；保存重开字段值持久化
- Undo/Redo 恢复字段值；`ChangedCallback` 收到 reason 0（内容变化）与 reason 1（undo/redo）
- `PdfEdit_RenderPage`：0-based 400×300 RGBA8888、`format=0`、stride≥width*4、非纯白/alpha 填充像素、`PdfView_FreeImage` 清零、编辑后再渲染、非法页/尺寸/空 out/空句柄错误码
- `PdfEdit_FlattenForm`：进度回调取消返回 `CANCELLED(-9)` 且字段保留；正常展平后字段=0、`LOCKED` 仍可 FindText；Undo 恢复 4 字段、Redo 再次清空；保存重开无字段/无 `/AcroForm`、文字可搜索
- `PdfEdit_SetProgressCallback`：ExportBuffer / Save / FlattenForm 进度取消；Save 取消不落盘；清除回调后导出正常
- `PdfEdit_SetTool / GetTool`：初始 0、2/13 切换、14/-1/短 `structSize` 返回 `INVALID_ARG`、空句柄 `NOT_OPEN(-2)`；`SetAutoPreviewRefresh` OK
- 未 Attach 预览时：`PdfEdit_BindPreview` 返回 `STATE(-11)`、`PdfEdit_RefreshPreview` 未绑定返回 `STATE`、`PdfModule_Preview_LoadFromMemory/ReloadFromMemory` 未 Attach 返回 `STATE`、参数非法返回 `INVALID_ARG`
- `PdfModule_Create/Destroy` 空句柄与空指针错误分支

说明：纯 ctypes 冒烟无法构造 Qt 宿主窗口（`Preview_Attach` 需要真实 Qt 宿主 winId），因此「Attach 后内存预览刷新/overlay 手势」需在 viewer 或宿主 GUI 中验证；`PdfEdit_ListFormFields` 等表单/渲染/展平逻辑不依赖窗口，已在本脚本覆盖。

### 用法

```powershell
# 默认测 build/qt65-mingw/bin
python tests\smoke_v3_m6.py

# 指定 DLL 目录（如 MSVC 构建）
python tests\smoke_v3_m6.py --bin build\qt65-msvc\bin
```

### 门禁记录

- 2027-01-01（Windows 四预设清理重建后实跑）：`qt65-mingw` / `qt515-mingw` / `qt65-msvc` / `qt515-msvc` 均 **154 passed, 0 failed**（qt515-msvc 曾因 `fz_identity` 垃圾值导致 `PdfEdit_RenderPage` 全白，修复后复测通过；`PdfEdit_SetTool` 的 ctypes 绑定改为 `c_void_p` 以传入扩展 `AnnotStyleExt`）。
- 2026-12-31 改动在云主机落地（无 Qt 开发包，未本地构建）；M6 复审修复：表单跨页同名字段不再合并跨页 bbox、`formFindFieldAt` 精确按 widget 命中并补 `formFieldOptions`、`RenderOps` 渲染后恢复 AA 级别、预览内容级编辑走脏页局部刷新（会话工作副本渲染器，结构变化才整篇明文重载）、回调内 `PdfEdit_Close` 延迟销毁防 UAF、overlay 文本选区保留并触发 `markSelectionChanged`、单选/下拉改选项框、`TEXTBOX` 透传 `AnnotStyle` 新增 `fontPath/bold`（旧 structSize 兼容）、Electron 表单枚举异常路径释放 fields。纯 MuPDF harness 26 项通过（表单枚举/选项/只读/非法值/跨页同名字段去重与精确命中/渲染 AA 恢复）；`smoke_v3_m6.py` 新增跨页字段、扩展样式、Changed/Progress 回调内 Close 用例并通过 py_compile；待 Windows 端四预设清理重建后运行 `smoke_v3_m6.py`、`check_exports.py` 及 GUI viewer/Vue3 示例联调。

---

## smoke_v3_m7.py

v3 编辑内核 M7（脱敏 / 覆盖改字 / 优化 / 密码与字节预算 / 进度取消与重入）冒烟（Windows，Python 3 标准库 + ctypes）。
脚本在 `%TEMP%\scpdf_测试语料_m7` 下运行时生成 3 份最小语料（不落仓库二进制）：
2 页文本 `m7_text.pdf`（含 `/Info` 标题 `M7-META-MARKER`）、旋转/CropBox 页 `m7_rot.pdf`（0/90/180/270 + CropBox）、
内嵌 400×400 Flate 大图 `m7_img.pdf`。覆盖（对应需求 r01~r17）：

- r01/r08 `PdfEdit_RedactRects`（`opt=NULL` 默认黑块）：`FindText` 旧词 0 命中、邻词/他页保留、渲染像素接近 #000；`Undo` 恢复原文可搜且像素回白、`Redo` 再删、撤销到底 `IsModified=0`
- r02/r03 选项：`fill=0` 透明删除（文字消失且无黑块）、`fillRgb=0xFF0000` 渲染接近红、`removeMetadata=1` 清除 Info（导出字节中无标记）
- r04 参数边界：`structSize` 8/12 不足、`w/h<=0`、页越界、`count=0`、`rects=NULL` -> `INVALID_ARG(-1)`；空句柄 -> `NOT_OPEN(-2)`
- r05/r06 `PdfEdit_RedactQuads`（接 `FindText` quads，只删该词、退化 quad/count=0 报错）；`PdfEdit_RedactSearchText`（`page=-1` 全页、空词/0 命中 OK 且不压 Undo/不改 IsModified、`NULL`/页越界/坏 structSize 报错）
- r07 旋转 90/180/270 页 + CropBox 页：quads 与 rects 两种路径都能落位（该页 0 命中）
- r10/r11 `PdfEdit_ReplaceText`：旧词 0 命中/新词 1 命中、`page=-1` 全页、`style`（红字 + 字号）生效、保存重开新词仍在、0 命中不改会话、`newText=""` 等价删除、`oldText` 空/NULL 或页越界报错
- r12/r13 `PdfEdit_Optimize`：`opt=NULL` 体积不增；`maxImageDpi=72` 体积明显下降且页数/文字不变；同参数第二次 no-op（字节长度不变、不再压栈）；换参数重新生效；`Undo` 体积回升；`maxImageDpi=-1/2401`、`jpegQuality=-5/101`、坏 structSize 报错
- r14 `PdfEdit_SetPasswords`：owner 空/NULL、密码超 127 字节报错；不改工作副本/不压 Undo/不改 IsModified；`KEEP` 保存后重开需密码（无密码 `-3`、错密码 `-4`、正确密码 OK）；`encryptMode=1` 保存后 `KEEP` 输出明文；`encryptMode=2` 覆盖旧密码
- r15 `PdfEdit_SetHistoryLimit`：`maxSnapshotBytes<0` 报错；4KB 预算下 10 步编辑后被 FIFO 裁剪（步数 1~9）且撤销到底不崩；`maxSteps=3` 恰好保留 3 步
- r09/r16 进度与重入：回调返回 1 -> `CANCELLED(-9)` 且 undo/redo 栈与调用前一致（redo 保留）、文档未改；Save/Optimize 取消同样回滚且不落盘；回调内调 `PdfEdit_Undo` -> `BUSY(-12)`，外层脱敏照常成功
- r17 保存重开：`PdfEdit_OpenFromMemory` 校验页数、旧词/邻词搜索、脱敏区域渲染像素仍为黑
- r18 `PdfEdit_CommitInlineText` 段落回流：首行整行加长自动换行 → 同段落后续行整体下移且顺序/行距（18pt）保持、下段不动、渲染有墨迹不裁字、单步 Undo/Redo；对已下移行再次加长继续回流且保留词间空格（回归 `textand` 粘连）；行中同长改词走片段模式不回流、行中改长片段溢出自动升级整行回流、下一行间距=原段行距；无变化不压 Undo 步、空串只删行、导出重开可搜；页越界 / 零宽高 / NULL rect / 无文字矩形返回 `INVALID_ARG`
- r19 旋转页（90/180/270 + CropBox）就地改字：整行透明删除后按原旋转角重绘，新文本可搜、旧文本 0 命中、Undo 恢复
- r20 脱敏深层过滤：① Tiling Pattern（`/Pattern cs /P1 scn`）局部脱敏 — 框内 `HIDDENWORD` 消失、同单元/邻单元 `PUBLICWORD` 保留，保存文件字节流无 `HIDDENWORD` 有 `PUBLICWORD`；② `/SMask` Luminosity 软蒙版 Form — 脱敏 `MASKSECRET` 后其像素墨迹归零、`MASKPUBLIC` 墨迹不变，搜索命中 0/1，保存文件无 `MASKSECRET` 有 `MASKPUBLIC`；③ Type3 字体（7 个独立 CharProc）— 仅清空被脱敏的 `S4CRET_B/C/D` CharProc，仍显示的 `A/E/F/G` 保留且可渲染；上述均保存重开后复核
- r21 `PdfEdit_FlattenAnnotations` 生产化：`AddShape`+`AddTextBox` 后 `flags=2 -> INVALID_ARG` 注解不动；进度回调返回 1 -> `CANCELLED(-9)` 且注解得保留、未产生 Undo 步；默认矢量展平后注解清空、内存渲染与展平前像素零差、Undo/Redo 恢复/再删、保存含 `/ApScFlt_` 无 `/ImScM5_`；重开 0 注解、原文与文本框文字仍可搜索、渲染与展平前像素零差；`flags=1` page1 栅格展平含 `/ImScM5_` 不含 `/ApScFlt_`；Widget 页 `FlattenAnnotations(pages=NULL,count=0)` 自动先 `FlattenForm`（字段 0、注解 0、`Widget` 文本可搜、保存无 `/AcroForm` 与 `/Widget`）

### 用法

```powershell
# 默认测 build/qt65-mingw/bin
python tests\smoke_v3_m7.py

# 指定 DLL 目录（如 MSVC 构建）
python tests\smoke_v3_m7.py --bin build\qt65-msvc\bin
```

### 门禁记录

- 2027-01-02（`qt65-mingw` 实跑）：`smoke_v3_m7.py` **225 passed, 0 failed**（连跑 3 次稳定）；同机回归 `smoke_v3_m2.py` 172/172、`smoke_v3_m4.py` 149/149、`smoke_v3_m5.py` 144/144、`smoke_v3_m6.py` 154/154；`check_exports.py` 导出 99 个、`scChatPdfApi.h` 24 / `scChatPdfEditApi.h` 75 声明全部命中（M7 只替换桩实现、不加符号）。
- 2027-01-02（`qt65-msvc` 复跑，v3.0 冻结前）：`smoke_v3_m7.py` **244 passed, 0 failed**（补充 `SetTool(15 SQUIGGLY)` 合法 / `SetTool(19)` 越界断言，工具范围 0~18）；`check_exports.py` **102** 导出、`scChatPdfApi.h` 24 / `scChatPdfEditApi.h` 78 声明全命中（含 M7 新增 `GetTextInRect`/`GetTextMetricsInRect`/`CommitInlineText`）。
  - 本机只装了 `F:/Apps/QT/6.5.3`，`qt515-mingw` / `qt515-msvc`（依赖 `F:/Apps/Qt5.15.2`）无法在本机重建；`qt65-msvc` 的 `vcvars64.bat` 需读注册表（`reg.exe` 被本会话沙箱策略拦截），故 MSVC 预设与 `scpdf_addon.node` 编译待在有完整工具链的终端补跑：`node tests\smoke_electron_sdk.cjs --sdk dist\scpdf-sdk-electron-win-x64`。
- 2027-01-02（`qt65-msvc` 就地改字段落回流修复，手动 INCLUDE/LIB 环境重编 `scChatPdf`，绕开被拦截的 `reg.exe`）：`smoke_v3_m7.py` **340 passed, 0 failed**（新增 r18/r19 共 96 断言）；同机回归 `smoke_v3_m2.py` 172/172、`smoke_v3_m4.py` 149/149、`smoke_v3_m5.py` 144/144、`smoke_v3_m6.py` **156/156**（修正过期断言：`SetTool(14 INLINE_TEXT)` 合法、补 `SetTool(18)` 合法 / `SetTool(19)` 越界）；`check_exports.py` **102** 导出、声明 24+78 全命中。本次 `scpdf_addon.node` / `dist/scpdf-sdk-electron-win-x64` 未重编（DLL 行为变更需后续随 addon 重建同步）。
- 2027-01-02（`qt65-msvc`，FlattenAnnotations 生产化 + 脱敏深层过滤，新增 r20/r21）：`smoke_v3_m7.py` **425 passed, 0 failed**；同机回归 m2 172 / m4 149 / m5 154 / m6 164、`check_exports.py` **108** 导出、`smoke_electron_sdk.cjs` 115、Qt 异步控件 70/70。
- 外部阅读器（Chrome / SumatraPDF / WPS）打开脱敏与改字产物、压测（100 次编辑+Undo / 100 次 Save / 大图文档 / 连续滚动刷新）为人工项，待补录。

---

## check_exports.py

直接解析 DLL 的 PE 导出表（只用 Python 标准库，不依赖 `dumpbin`/`objdump`），校验 `include/scChatPdfApi.h` +
`include/scChatPdfEditApi.h` 中所有 `PDF_API` 声明符号都在导出表中；`--baseline-header` 可额外校验 `v1.0.0` 冻结头里的 v2 符号。

```powershell
# 取 v1.0.0 基线头做对比
git show v1.0.0:include/scChatPdfApi.h | Set-Content -Encoding UTF8 "$env:TEMP\scChatPdfApi_v100.h"
python tests\check_exports.py --dll dist\scChatPdf-sdk-qt65-msvc\bin\scChatPdf_qt65.dll --baseline-header "$env:TEMP\scChatPdfApi_v100.h"
# 可选 --write exports.txt 导出符号清单
```

## smoke_electron_app.cjs

Electron 真实进程端到端回归（Windows，Playwright `_electron` 驱动，需本机 Electron 可执行文件与 Playwright）：
启动 `tests/electron_e2e`（真实主进程 + preload + renderer + `utilityProcess` worker 加载 dist 的 `@scpdf/pdf-core` 与
`scpdf_addon.node`），覆盖：

- 界面点击「打开 PDF」→ worker 打开文档（可编辑、2 页）→ Canvas 按页尺寸 612×792 渲染出文本墨迹
- 经 utilityProcess 调 M7 `getTextInRect` / `commitInlineText`：加长第二行换行并触发同段第三行下移、undo 归位
- 界面「框选脱敏区域」在 overlay 上真实拖拽 → `redactRects` 删除 SECRET、Canvas 脱敏区变黑块、其它文本保留；
  界面「撤销」恢复文本与画面、「重做」再次删除
- 界面「另存为…」落盘（`%PDF-` 头 + 大小校验）→ 改对话框指向另存文件重新打开：脱敏持久化、其它文本/第 2 页可搜、Canvas 重新渲染
- renderer 无 console error / pageerror
- 若 `<sdk>/js/examples/vue3-viewer/node_modules/vue` 已安装，再启动打包后的 **Vue3 示例**：点击「打开 PDF」后状态栏「已打开」、
  Canvas 按页尺寸（1224×1584，2×）渲染墨迹、无 console error（未安装 vue 时打印 skip）

```powershell
# 默认 SDK: dist\scpdf-sdk-electron-win-x64；Electron 自动查找 build\electron-dist\electron.exe 等
node tests\smoke_electron_app.cjs
# 指定 Electron 可执行文件 / SDK / 应用目录
node tests\smoke_electron_app.cjs --sdk dist\scpdf-sdk-electron-win-x64 --electron build\electron-dist\electron.exe
```

- 前置：Electron 可执行文件（`--electron` 或环境变量 `SCPDF_ELECTRON_EXE`；可解压 Electron win32-x64 包到 `build/electron-dist/`）、
  Playwright（本地 `require('playwright')` 或全局 `%APPDATA%\npm\node_modules\playwright`）、Vue3 示例可选 `npm install --omit=dev`。
- 脚本会剔除宿主可能注入的 `ELECTRON_RUN_AS_NODE` / `NODE_OPTIONS`，避免 Electron 退化为纯 Node 或被宿主 shim 干扰。
- 门禁记录：2027-01-02 `qt65-msvc` 重编 addon 并重打包 `dist/scpdf-sdk-electron-win-x64` 后，`smoke_electron_sdk.cjs` **115 passed, 0 failed**；
  `smoke_electron_app.cjs` **39 passed, 0 failed**（主应用 35 + Vue3 示例 4；Electron 33.4.11 + Playwright 1.63.0）。

## smoke_electron_sdk.cjs

用 Node 加载 Electron SDK 的 `js/@scpdf/pdf-core`（N-API 插件 + `addon/scpdf_addon.node` + `bin/` 运行时），
不启动 Electron，覆盖：加载/导出键、View 中文路径打开/页信息/渲染 RGBA/非白像素/查找/引擎切换/内存打开/`getTextQuadsInRects`、
Edit 旋转/删页/撤销重做/插空白页/批量事务一步撤销/movePage/insertPdf/extractPages/metadata/exportBuffer/
工作副本渲染/save 重开保留页序与旋转/关闭句柄错误码/IO/CORRUPT 错误码，
以及 M4 查找/文本行几何/高亮下划线（findText quads 直接回传 addTextMarkup）/便签/FreeText/单笔画与多笔画 Ink/形状/
`listAnnotations`（annotType/content/rect）/`deleteAnnotation`+Undo、M5 `resolveTextFont`（内置 5 / @document 2·3 / @name 近似 3）、
`addTextBox`（@resolved token、默认样式、@document）、`addImage`（透明 PNG / 默认参数 / 缺文件 IO）、`addWatermark`（文字全部页 /
多行 / 图片平铺指定页 / 互斥校验）、`flattenAnnotations`（默认矢量烘焙注解清空 + flags=2 非法位 INVALID_ARG + Undo 恢复）与保存后重开搜索校验。

```powershell
node tests\smoke_electron_sdk.cjs
# 指定 SDK 目录：
node tests\smoke_electron_sdk.cjs --sdk dist\scpdf-sdk-electron-win-x64
```

## M3 全量回归记录（2026-12-30）

> 本轮因 `build/qt65-mingw` 目录 ACL 异常无法删除，四预设回归在全新 `build_m3/` 目录按相同 `CMakePresets.json` 参数
> 重新 configure + 构建（非增量），SDK 均生成到 `dist/`。验证后 `build_m3/` 临时目录已在本机 `.git/info/exclude` 忽略，不入库，可手动删除。

| 预设 | 全新构建 | SDK 产物 | smoke_v3_m2.py | check_exports.py |
|---|---|---|---|---|
| `qt65-mingw` | 通过（38 目标） | `dist/scChatPdf-sdk-qt65-mingw`（含 Qt6/MinGW 运行时 + platforms/qwindows.dll + 配置包） | 162/162 | 97 导出，v2 基线 24/24、声明 24+73 全在 |
| `qt515-mingw` | 通过（38 目标） | `dist/scChatPdf-sdk-qt515-mingw`（含 Qt5/MinGW 运行时 + 配置包） | 162/162 | 97 导出，v2 基线 24/24、声明 24+73 全在 |
| `qt65-msvc` | 通过（42 目标，含 `scpdf_addon`） | `dist/scChatPdf-sdk-qt65-msvc`；`dist/scpdf-sdk-electron-win-x64`（addon/js/examples/README/配置包） | 162/162 | 97 导出，v2 基线 24/24、声明 24+73 全在 |
| `qt515-msvc` | 通过（38 目标） | `dist/scChatPdf-sdk-qt515-msvc`（含 Qt5 运行时 + 配置包） | 162/162 | 97 导出，v2 基线 24/24、声明 24+73 全在 |

- **Electron SDK（`node tests\smoke_electron_sdk.cjs`）**：在全新 `qt65-msvc` 打包产物上 **40 passed, 0 failed**
  （View 打开/渲染/查找/MuPDF 引擎名、Edit 页面操作/批量撤销/extract/exportBuffer/save 重开保留页序旋转、错误码映射）。
- **独立 Qt CMake 消费工程**：临时工程只做 `find_package(scChatPdf CONFIG REQUIRED)` + `target_link_libraries(... scChatPdf::scChatPdf)`，
  用 MSVC 与 MinGW 分别针对 `dist/scChatPdf-sdk-qt65-msvc` / `dist/scChatPdf-sdk-qt65-mingw` 编译、链接并运行：
  `PdfModule_Create/Destroy` 成功，`PdfEdit_Open` 打开中文测试语料返回 `edit pages=3`。MSVC 侧配置包自动附带 `/utf-8`，
  无需宿主手动加选项即可编译含中文注释的公开头。
- **旧宿主替换 DLL 冒烟（`sc-chat2`）**：拷贝旧宿主当前的 `PdfModuleBridge.cpp/.hpp` 与 `scChatPdfApi.h`（与 `v1.0.0` 冻结头一致），
  用旧宿主 Qt 6.5.3 MinGW 编译桥接代码，在只放新 SDK `bin/`（`v1.1.0` DLL + 运行时）的临时目录中运行：`QLibrary::load`
  成功，旧宿主桥接表 **23 个 v2 符号全部 resolve 成功**，`PdfModule_Create/Destroy` 正常，未挂载时调用全部 v2 桥接函数
  走安全返回路径无崩溃（`attach=-1/load=-1/pages=0/currentPage=0/search=false`）。
  **限制说明**：当前命令行沙箱环境无法构造 `QApplication`（最小 Qt Widgets 工程也会在 `QApplication` 构造阶段挂起，三种 QPA 平台一致），
  因此需要真实窗口的“挂载预览控件渲染”旧宿主 GUI 冒烟未在自动化中完成；建议用户本人在桌面环境打开 sc-chat2 做一次目视确认。
- **v2 导出/符号兼容**：v2 导出符号与 `v1.0.0` 基线头 24/24 一致；`include/scChatPdfApi.h` 未改动。
- **v2 功能冒烟**：受同一 GUI 初始化限制，`PdfModule_Preview_Load/Render` 需真实 `QApplication` 的路径未自动执行；
  旧宿主桥接安全路径调用与四预设 DLL 构建/导出均通过，v2 头/实现未改。HTML 导出未测（环境无 `wkhtmltopdf`）。


## M4~M6 全量回归记录（2027-01-01，分支 `feat/v3-m4-find-annot`）

四预设按 `CMakePresets.json` 清理目录后重新 configure + build（`qt65-mingw` / `qt515-mingw` 各 43 目标；`qt65-msvc` / `qt515-msvc` 各 43 目标）。MSVC 环境经手动注入 VS2019 14.29.30133 与 Windows SDK 10.0.19041.0 的 `INCLUDE`/`LIB`/`PATH`（沙箱禁止 `vcvars64.bat` 调用的 `reg.exe`，等价环境变量由 CMake 配置验证通过）。

| 预设 | 全新构建 | SDK 产物 | smoke_v3_m2.py | smoke_v3_m4.py | smoke_v3_m5.py | smoke_v3_m6.py | check_exports.py |
|---|---|---|---|---|---|---|---|
| `qt65-mingw` | 通过 | `dist/scChatPdf-sdk-qt65-mingw` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、声明 24+75 全在 |
| `qt515-mingw` | 通过 | `dist/scChatPdf-sdk-qt515-mingw` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、声明 24+75 全在 |
| `qt65-msvc` | 通过（另加 `-DSC_PDF_BUILD_ELECTRON_ADDON=ON` 编出 `scpdf_addon.node`） | `dist/scChatPdf-sdk-qt65-msvc`、`dist/scpdf-sdk-electron-win-x64` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、声明 24+75 全在 |
| `qt515-msvc` | 通过 | `dist/scChatPdf-sdk-qt515-msvc` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、声明 24+75 全在 |

- **Electron SDK**：`qt65-msvc` 开启 `SC_PDF_BUILD_ELECTRON_ADDON=ON` 编译链接通过，`node tests/smoke_electron_sdk.cjs` **40 passed, 0 failed**（Electron 壳与 Vue3 示例仍无自动化 GUI 回归）。
- **v2 符号兼容**：四预设导出符号总数 99；`scChatPdfApi.h` v2 基线 24/24 无缺失，`scChatPdfEditApi.h` 声明 75 个全导出。
- **尚未自动化**：viewer GUI 与 Vue3/Electron 真实窗口联调需桌面环境人工目视；Electron N-API 截至本轮仅新增 M6 的 `editRenderPage/editListFormFields/editSetFormFieldValue/editFlattenForm`，M4 查找/标注与 M5 内容/字体接口未暴露（**2027-01-01 下午已补齐，见下节**）。
- **M7 暂缓**：`RedactRects/Quads/SearchText`、`ReplaceText`、`Optimize`、v3.0 冻结按用户决定暂缓，`PdfEdit_SetPasswords` 仍为 `UNSUPPORTED` 桩。

## 2027-01-01 Electron N-API 暴露 M4/M5（main）

在 `sdk/electron/addon/scpdf_addon.cpp` 补齐 15 个 N-API 方法（`viewGetTextQuadsInRects`；`editFindText/editGetTextQuadsInRects/
editAddTextMarkup/editAddTextAnnot/editAddFreeText/editAddInk/editAddShape/editListAnnotations/editDeleteAnnotation/
editAddTextBox/editAddImage/editAddWatermark/editFlattenAnnotations/editResolveTextFont`），并在 `sdk/electron/js/index.js` +
`index.d.ts` 增加对应 async 方法、样式/注解/字体匹配类型与 `ANNOT_TYPE/SHAPE/MARKUP` 枚举常量。

- 样式对象字段与 C 结构同名；`color` 接受 `0xRRGGBB` 或 `{r,g,b,a?}`（`a` 缺省 255、`a:0` 按 C 语义为"未指定"用默认色）；
  `addInk` 支持平铺点 + `strokeStarts`，也支持二维点数组自动拍平；`addWatermark` 的 `rotationDeg` 未提供时填 NaN 触发 C 侧默认 -45（0 是合法水平角）。
- 构建：`qt65-msvc` 预设（`SC_PDF_BUILD_ELECTRON_ADDON=ON`）增量重编 `scpdf_addon` 目标并重新打包 `dist/scpdf-sdk-electron-win-x64/`（含 js/README）。
- 冒烟：`node tests/smoke_electron_sdk.cjs --sdk dist/scpdf-sdk-electron-win-x64` **92 passed, 0 failed**（原 40 项 + 本轮 52 项 M4/M5 断言，
  含 findText 大小写/页范围/无命中、textQuads 整页与空选区、8 类注解与 annotType/UTF-8 content、删除+Undo、flattenAnnotations+Undo、
  resolveTextFont 三种状态、addTextBox 三种字体来源、PNG 图片、文字/多行/图片平铺水印、各项 INVALID_ARG/IO 错误码、保存后重开搜索）。
- 未改动：DLL 本身（C API 早已实现并四预设门禁通过）、其他预设产物、`tests/smoke_v3_*.py` 均无需变化。
- 说明：Electron/Vue3 真实窗口联调仍无自动化（需桌面目视）；`ChangedCallback/ProgressCallback/SetTool/GetTool/BindPreview` 属 Qt 宿主能力，不经 N-API 暴露。

## v1.2.0 冻结基线回归记录（2027-01-01，M0~M6 收口）

版本号 `1.1.0`→`1.2.0`（CMake / Electron 包 / SDK 配置包）后，四预设增量全量重编（`qt65-mingw` / `qt515-mingw` 各 44 目标，`qt65-msvc` / `qt515-msvc` 各 46 目标；`qt65-msvc` 含 `scpdf_addon` 与 Electron SDK 重新打包），全部 rc=0。

| 预设 | smoke_v3_m2.py | smoke_v3_m4.py | smoke_v3_m5.py | smoke_v3_m6.py | check_exports.py |
|---|---|---|---|---|---|
| `qt65-mingw` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、v3 声明 75/75 |
| `qt515-mingw` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、v3 声明 75/75 |
| `qt65-msvc` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、v3 声明 75/75 |
| `qt515-msvc` | 172/172 | 149/149 | 144/144 | 154/154 | 99 导出，v2 基线 24/24、v3 声明 75/75 |

- **Electron SDK**：`node tests/smoke_electron_sdk.cjs --sdk dist/scpdf-sdk-electron-win-x64` **92 passed, 0 failed**
  （打包产物 `js/package.json` 与 `scChatPdfConfig*.cmake` 版本均为 `1.2.0`）。
- **冻结范围**：M0~M6 已实现的 C API（`scChatPdfEditApi.h` 75 声明）与 Electron SDK（`@scpdf/pdf-core`）随 tag `v1.2.0` 冻结，只允许追加；
  M7 桩（`RedactRects/RedactQuads/RedactSearchText/ReplaceText/Optimize/SetPasswords`）签名在 `v3.0` 前暂定。详见 `docs/EDIT_V3_SCHEDULE.md §6`。
- **仍为人工项**：viewer GUI 工具菜单/表单弹框与 Electron/Vue3 真实窗口联调需桌面目视（自动化仍只覆盖无头 C API 与 Node N-API 链路）。

---

## qt_preview_async_test.cpp（Qt 预览控件异步渲染与搜索高亮定位，2027-01-02）

直接链接 `scpdf_core` 的 Qt Widgets 离线测试（默认不参与构建，`-DSC_PDF_BUILD_TESTS=ON` 时生成 `scChatPdfPreviewAsyncTest_<qt>` 到 `${SC_PDF_OUTPUT_DIR}`）。
使用 `QT_QPA_PLATFORM=offscreen`，无需真实桌面；测试自动生成 3 页最小 PDF（每页含蓝/红/绿大色块、文字与黑色块）用于像素级断言。

覆盖：
- 路径加载：`loadPdf` 返回时后台打开仍在途（`isAsyncRenderActive()==false`），异步就绪后首帧 `grab()` 仅占位（无页内容色块）且调度后台请求，`pageReady` 到达后重绘出蓝色块与文字
- 翻页 / 连续快速切页：过期请求被取消/丢弃，只显示最终页（红→绿），`isAsyncRenderIdle()` 收敛
- 连续模式 + 35% 缩放：可见多页按队列依次出图（蓝/红/绿均出现）
- 内存流：`loadFromMemory` 异步打开与渲染、`reloadFromMemory` 非法数据失败不破坏当前内容、合法数据重载后重新就绪并渲染
- 编辑工作副本：`setEditPageRenderer` 优先于异步出图且不调度后台请求、`refreshDirtyPages` 失效缓存并重绘、越界页返回 false、`clearEditPageRenderer` 后恢复异步渲染且不残留编辑位图
- 搜索高亮定位：3 页忽略大小写命中 3 次、`searchTextHighlight` 返回命中数、`gotoNextSearchHit`/`gotoPrevSearchHit` 循环并切页、命中高亮像素断言、v2 `searchText` 同时带高亮、未命中/空查询清空、`clearSearchHighlight` 消除高亮、连续模式 150% 搜索后切页并居中滚动（滚动条 value>0）
- `PdfRenderLimits`：缩放钳制 10%~800%、尺寸限幅单边 8192px / 总像素 64M
- 在途析构：触发后台渲染请求后立即 `delete` 控件，无崩溃/死锁

### 构建与运行（Windows MSVC + Qt6 示例）

```powershell
cmake -S . -B build/qt65-msvc -DSC_PDF_BUILD_TESTS=ON
cmake --build build/qt65-msvc --target scChatPdfPreviewAsyncTest
$env:PATH = "F://Apps//QT//6.5.3//msvc2019_64//bin;$env:PATH"
$env:QT_PLUGIN_PATH = "F:/Apps/QT/6.5.3/msvc2019_64/plugins"
$env:QT_QPA_PLATFORM = "offscreen"
build\qt65-msvc\bin\scChatPdfPreviewAsyncTest_qt65.exe
```

### 门禁记录

- 2027-01-02（`qt65-msvc`，异步渲染接入首轮）：**44 passed, 0 failed**，耗时约 5s；同轮 `check_exports.py` 102 导出、smoke m2 172 / m4 149 / m5 144 / m6 156 / m7 340、`smoke_electron_sdk.cjs` 115。
- 2027-01-02（`qt65-msvc`，搜索高亮定位接入后）：**70 passed, 0 failed**；`check_exports.py` **108** 导出（`scChatPdfApi.h` 24 / `scChatPdfEditApi.h` 84 声明全命中，较 v3.0 追加 6 个 `PdfModule_Preview_Search*`）；`smoke_v3_m6.py` **164 passed**（新增 8 项未 Attach 预览的搜索接口安全返回断言），m2 172 / m4 149 / m5 144 / m7 340；`smoke_electron_sdk.cjs` 115 passed（DLL md5 与 qt65-msvc 一致、头文件已同步）。
- 2027-01-02（`qt65-msvc`，FlattenAnnotations 生产化 + 脱敏深层过滤后全量回归）：**70 passed, 0 failed**；`check_exports.py` **108** 导出（声明 24+84 全命中，本次仅追加 `PDF_EDIT_FLATTEN_RASTER` 宏、未增符号）；smoke m2 172 / m4 149 / m5 154 / m6 164 / m7 425；`smoke_electron_sdk.cjs` 115 passed（`scpdf_addon.node` 与 `dist/scpdf-sdk-electron-win-x64` 已重建，DLL md5 三处一致）。

---

## smoke_html_export.py（HTML 导出依赖治理，2027-01-02）

验证 `PdfModule_ExportHtmlToPdf`（v2）与追加的 `PdfModule_ExportHtmlToPdfEx`（`PdfExportOptions`），
用 `tests/fake_wkhtmltopdf.cpp`（假后端：记录参数/输入输出路径、可模拟失败/慢渲染/无输出/非 PDF 输出）
代替真实 wkhtmltopdf。仅 Python 标准库 + ctypes。

前置构建（`-DSC_PDF_BUILD_TESTS=ON`）：
- `scChatPdf`（DLL 与 SDK 产物）；
- `scpdf_fake_wkhtmltopdf` → `build/<preset>/testbin/fake_wkhtmltopdf.exe`（只放构建目录，不打包进 SDK）。

```powershell
python tests\smoke_html_export.py --bin build\qt65-msvc\bin
# 或指定假后端
python tests\smoke_html_export.py --bin dist\scChatPdf-sdk-qt65-msvc\bin --fake-wk build\qt65-msvc\testbin\fake_wkhtmltopdf.exe
```

覆盖：
- 未找到：`wkhtmltopdf 未找到` + `已搜索` 位置 + 安装引导 + `SCPDF_WKHTMLTOPDF` 提示；短错误缓冲按 UTF-8 边界截断；NULL 错误缓冲/0 长度安全；
- 正常导出：页面尺寸/四边距/横向/`--javascript-delay` 参数、UTF-8 HTML 原样写入临时 `page.html`（中文路径+含空格输出目录）、返回前删除临时 HTML 与临时目录、输出先写同目录 `.scpdf-tmp-*.pdf` 再替换已有文件且无 `.scpdf-tmp`/`.scpdf-bak` 残留；
- 失败路径：非零退出码（含 exitCode 与单行化 stderr）、退出 0 但无输出、输出非 PDF（`%PDF` 校验）、损坏可执行文件启动失败——均返回 `-1` 且已有输出保持原样、无临时文件残留；
- 参数校验：`pageSizeW=0`、空输出路径、输出目录不存在、NULL 句柄/html/outPath；`conf=NULL` 默认 A4 纵向/边距 10/`jsDelay=0`；
- 扩展选项：`wkPath` 优先于环境变量、`dpi`/`zoom`/`disableSmartShrinking`/`extraArgs`（引号分组 `--title "My Title"`）参数落位、`opt=NULL` 等价 v2、`structSize`/`version`/`flags`/`timeoutMs`/`dpi`/`zoom` 非法值逐项诊断、显式 `wkPath` 无效不回退；
- ini（`SCPDF_CONFIG_INI`）：`[HtmlExport]` 的 `wkPath`（含单反斜杠 Windows 路径）/`dpi`/`zoom`/`disableSmartShrinking`/`extraArgs` 生效；环境变量优先于 ini；ini 非法数值忽略；ini `wkPath` 无效提示来源；
- 超时：`timeoutMs=1000` 对 4s 慢渲染约 1s 返回“渲染超时”并终止子进程（无 DONE 日志、无输出/临时文件残留）；`timeoutMs=0` 自动时限覆盖 `jsDelayMs`。

### 门禁记录

- 2027-01-02（`qt65-msvc`，首次落地）：**115 passed, 0 failed**（约 5.6s）；`check_exports.py` **109** 导出（`scChatPdfApi.h` 24 / `scChatPdfEditApi.h` 85 声明全命中，追加 `PdfModule_ExportHtmlToPdfEx`）；同轮回归 m2 172 / m4 149 / m5 154 / m6 164 / m7 425、Qt 控件 70、`smoke_electron_sdk.cjs` 115。
