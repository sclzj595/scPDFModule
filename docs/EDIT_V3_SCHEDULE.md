# scChatPdf v3 编辑功能开发排期

- 配套方案：[docs/EDIT_V3_PLAN.md](EDIT_V3_PLAN.md)
- 基线：tag `v1.0.0`（`93bd832`，v2 API 冻结）
- 排期方式：**里程碑制（M0~M7）**，按依赖顺序推进；每个里程碑以"可编译 + 可验收 + 可回滚"收口，不按自然日排期
- 已定项：编辑内核用 MuPDF；Auto 默认引擎切换为 MuPDF 优先（失败回退 Poppler）

---

## 1. 总体节奏与分支策略

```
M0 地基 ─▶ M1 编辑内核/保存 ─▶ M2 页面操作 ─▶ M3 Phase1 收口(v1.1.0)
                                                   │
                                                   ▼
                          M4 查找/标注 ◀──────────┘
                              │
                     ┌────────┴────────┐
                     ▼                 ▼
              M5 水印/签名/文本    M6 表单/预览联动/工具模式
                     └────────┬────────┘
                              ▼
                    M7 脱敏/改字/优化 + v3 冻结
```

- 分支：`main` 始终保持可构建；v3 开发在 `feat/v3-edit` 分支按里程碑小步提交，每个里程碑验收通过后合并 `main` 并打中间 tag。
- 每个里程碑内部拆成独立小提交，每步单独冒烟验证；全部通过后才能合并推送（遵循既有高风险改造流程）。
- 每个里程碑收口门禁：`qt65-mingw` + `qt65-msvc`（涉及 Qt5 差异时补 `qt515-mingw`/`qt515-msvc`）构建通过；v2 导出符号与 `v1.0.0` 基线一致；对应测试用例通过；旧宿主替换 DLL 冒烟通过。
- 测试语料库（Track D）从 M0 即建立并随每个里程碑补充：多页/混合尺寸、旋转 90/180/270、CropBox 偏移、非零 MediaBox、加密/权限禁止、中文/英文/数字、扫描件、表单、已有注释、大图、损坏文件。

---

## 2. 里程碑明细

> **执行进度**（最近更新 2027-01-01，main 分支）：
> - M0：已完成 —— 基线 tag `v1.0.0` 冻结、默认引擎切 MuPDF、方案/排期文档、分支建立、API 骨架与桩、CMake 选项、符号门禁脚本。
> - M1：已完成并冒烟通过（commit `6c873b3`）—— 编辑会话/快照撤销/页旋转/元数据/原子保存，qt65-mingw/qt515-mingw 构建零错误，v2 符号完好；收尾项 `PdfEdit_OpenFromMemory` 已在 M2 提交 `039fb6d` 落地。
> - M2：已完成并冒烟通过（主体 commit `039fb6d`；收尾 2026-12-30）—— `PdfEditPageOps.cpp`（DeletePages/MovePage/InsertBlankPage/InsertPdf/ExtractPages/SetCropBox）、批量事务、`GetPageInfo` 完整字段（含 MediaBox）、引擎层 `IPdfDocument::pageRotation()`（MuPDF/Poppler 已实现）；无窗口视图 `src/View/PdfViewSession` 已接入桥接 `src/api/PdfModuleEditApi.cpp`（原 `PdfModuleViewApi.cpp` 合并删除，`.enable_view` 门控移除），`PdfView_OpenFromMemory` 已补齐，`PdfView_FindText` 改走 `PdfViewSession::findText`；viewer「页面」演示菜单已加（删除/上移/下移/插空白页/插入 PDF/旋转/提取/撤销/重做/批量全页旋转/保存另存为）。测试门禁：新增 `tests/smoke_v3_m2.py`（ctypes，162 项断言），`qt65-mingw` 与 `qt65-msvc` 清理重建后均 162/162 通过；冒烟暴露并修复 MSVC 侧拷贝 `pdf_default_write_options`（MuPDF 导出数据符号）读到垃圾值导致保存报 snapshot 错误的问题（改走 `pdf_init_write_options`）；本轮已同步 PLAN/SCHEDULE/HOST_INTEGRATION 三份文档与 README。
> - M2 遗留：v2 导出符号 diff 与旧宿主替换 DLL 冒烟归入 M3 全量回归；`PdfEdit_SetPasswords` 仍为 UNSUPPORTED 桩、`maxSnapshotBytes` 未启用。
> - M3：已完成并回归通过（2026-12-30）—— ① CMake 版本升至 `1.1.0`，`SC_PDF_BUILD_SDK` 默认 ON；`src/CMakeLists.txt` POST_BUILD 打包 `dist/scChatPdf-sdk-<qt>-<toolchain>/`（include/lib/bin + 全部运行时 DLL + `share/poppler` + `scChatPdf.ini` + `scChatPdfConfig.cmake`/Version，配置包提供 `scChatPdf::scChatPdf` imported target，MSVC 自动附带 `/utf-8`）。② Electron SDK 雏形：`sdk/electron/addon/scpdf_addon.cpp`（raw N-API，NAPI_VERSION 8，View/Edit 全 Phase1 导出，统一 0-based 页码）、`sdk/electron/js`（`@scpdf/pdf-core`，`CODE`/`ScPdfError`/`PdfView`/`PdfEdit`）、`sdk/electron/js/examples/vue3-viewer`（Electron utilityProcess + Vue3 canvas 最小示例）及 `sdk/electron/README.md`；`SC_PDF_BUILD_ELECTRON_ADDON=ON` 打包 `dist/scpdf-sdk-electron-win-x64/`。③ 新增 `tests/check_exports.py`（PE 导出表校验 v2 基线 + v2/v3 声明符号）、`tests/smoke_electron_sdk.cjs`（Node 下验证打开/渲染/查找/页面操作/撤销事务/合并/提取/保存/错误码）；修复 MuPDF `open-file` 的 `FZ_ERROR_SYSTEM` 被误映射为 OOM 及 `FZ_ERROR_FORMAT` 未映射为 Corrupt 的问题。④ 文档同步 README / HOST_INTEGRATION / SCHEDULE / tests/README。⑤ 全量回归结果与限制见 `tests/README.md`（四预设全新构建、四套 SDK 162/162 冒烟、97 导出符号校验、Electron SDK 40/40、独立 MSVC/MinGW CMake 消费工程通过；旧宿主桥接 23 个 v2 符号加载与安全路径调用通过，真实窗口 GUI 预览目视冒烟因命令行沙箱无法构造 `QApplication` 留待桌面环境确认）；已于 2026-12-30 合并 `main` 并打 tag `v1.1.0`。
> - M3 遗留：Electron SDK 为同步 N-API 原型（JS 方法 Promise 形态，须在 utilityProcess 调用）；Vue3 示例未做真实 Electron 自动化回归；`PdfEdit_RenderPage` 已随 M6 落地（`PdfEdit.renderPage` 改为原生调用）；`PdfEdit_SetPasswords` 仍为 UNSUPPORTED 桩、`maxSnapshotBytes` 未启用。
> - **2027-01-01 M4~M6 Windows 端门禁闭环（分支 `feat/v3-m4-find-annot`，已合并 `main`）**：四个预设 `qt65-mingw` / `qt515-mingw` / `qt65-msvc` / `qt515-msvc` 清理重建全部通过；`smoke_v3_m2.py` 172/172、`smoke_v3_m4.py` 149/149、`smoke_v3_m5.py` 144/144、`smoke_v3_m6.py` 154/154；`check_exports.py` 四预设均 99 导出（v2 基线 24/24、声明 24+75 全在）；`qt65-msvc` 开启 `SC_PDF_BUILD_ELECTRON_ADDON=ON` 编出 `scpdf_addon.node`，`smoke_electron_sdk.cjs` 40/40。本轮实跑暴露并修复：① CMake 字体路径变量名拼写不一致（`SC_PDF_FONT_RESOURCE_DIR_CMAKE`→`SCPDF_FONT_RESOURCE_DIR_CMAKE`）导致配置直接失败；② `PdfEdit_AddFreeText` 对 MuPDF FreeText 注解写 `/IC` 抛异常（改由自包含 `/AP` 绘制背景）；③ MSVC 下 `windows.h` 的 `max` 宏展开 `std::max` 编译失败；④ 编辑内核直接引用 MinGW `libmupdf.dll` 导出的 `FZ_DATA` 常量（`fz_identity`/`fz_empty_rect`）在 `qt515-msvc` 读到垃圾值，导致 `PdfEdit_RenderPage` 全白与嵌入字体缺字统计误判，统一改用 `geom::identityMatrix()/emptyRect()`；⑤ `MuPdfDocument::search` 改走 `fz_match_page_cb` 支持大小写敏感，修复 `PdfView_FindText` 旋转页大小写搜索 0 命中。**M7 按用户决定暂缓**（脱敏/改字/优化/v3.0 冻结暂不启动）。
> - **2027-01-01 Electron N-API 暴露补齐 M4/M5（main）**：`sdk/electron/addon/scpdf_addon.cpp` 新增 15 个 N-API 方法（`viewGetTextQuadsInRects`、`editFindText/editGetTextQuadsInRects/editAddTextMarkup/editAddTextAnnot/editAddFreeText/editAddInk/editAddShape/editListAnnotations/editDeleteAnnotation/editAddTextBox/editAddImage/editAddWatermark/editFlattenAnnotations/editResolveTextFont`），`@scpdf/pdf-core` 增加对应 async 方法、类型声明与 `ANNOT_TYPE/SHAPE/MARKUP` 枚举；`qt65-msvc` 重编 `scpdf_addon` 并重新打包 `dist/scpdf-sdk-electron-win-x64/`，`tests/smoke_electron_sdk.cjs` 扩充至 92 项全过。DLL/C API 未改动。仍待人工：Electron/Vue3 真实窗口联调（无自动化，宿主实际项目另行集成）。
> - **2027-01-01 M0~M6 冻结基线 `v1.2.0`**：版本号 `1.1.0`→`1.2.0`（CMake / Electron 包 / SDK 配置包）；`scChatPdfEditApi.h` 写明里程碑冻结规则（M0~M6 只允许追加，M7 桩签名 v3.0 前暂定）；四预设重编通过，`smoke_v3_m2/m4/m5/m6` = 172/149/144/154 全过、`check_exports.py` 四预设 99 导出全过、`smoke_electron_sdk.cjs` 92/92；打 annotated tag `v1.2.0`。冻结范围与已知限制见本文档 §6，M7 待启动。
> - **2026-12-31 静态复审与 M4/M5 缺陷修复（云主机工作区，分支 `feat/v3-m4-find-annot`，未提交）**：修复 M5 嵌入字体复用在本页字体字典未初始化/跨页复制失败的 P0；`@document` 支持全文档扫描嵌入字体（含仅未嵌入字体页与空白页）并修正 PARTIAL `missingGlyphCount` 返回原嵌入子集缺字数；FreeText 中文改用嵌入/OFL 字体并手写自包含 AP，AP 外观流走 `pa.top` 显示坐标变换修复旋转/CropBox 页竖排错位；`FlattenAnnotations` 对 flags≠0 与含 Widget 页返回 `INVALID_ARG`（不破坏 `/AcroForm`）；`opacity=0` 默认语义写入头文件注释；`MuPdfDocument::openInternal` 补 `fz_stream` 释放；文本行几何改用定向 `PdfTextQuad` 并修复 `PdfView_FindText` 旋转页二次坐标变换。M4/M5 smoke 与本文档同步更新（新增嵌入复用实际绘制/跨页、旋转页 FreeText/文本框、Widget 拒绝等用例）；纯 MuPDF harness 36 项通过并用 PyMuPDF 独立复核产物；M6 专项复审问题（预览刷新/回调/表单跨页/Qt overlay 等）待用户确认 M5 复测通过后再进入。

> - **2027-01-02 收尾修复与 Electron 真实进程 E2E（已推送 main `4109a55` 及其后提交）**：`PdfEdit_CommitInlineText` 段落回流修复（片段溢出升级整行、几何顺序选行/正序写回、行距取相邻行中位数、origin.y 对齐基线、layoutLines 折行丢空格修复）并补 `smoke_v3_m7.py` r18/r19（340/340）；重编 `scpdf_addon.node` 同步 `dist/scpdf-sdk-electron-win-x64`（DLL 与 `scChatPdf-sdk-qt65-msvc` 一致、含字体资源），`smoke_electron_sdk.cjs` 115/115；新增 `tests/electron_e2e` + `tests/smoke_electron_app.cjs`（Playwright `_electron` 驱动真实 Electron 33.4.11：打开/渲染/就地改字回流/界面拖拽脱敏/撤销重做/另存重开 35 项 + 打包 Vue3 示例 4 项）39/39 通过。
> - **2027-01-02 异步渲染接入预览控件（main）**：`PdfRenderWorker/Service` 补内存流打开（`openFromMemory`）、打开代次过滤、请求序号取消（排队旧请求直接跳过）与 `invalidatePage`；修复跨线程 `m_doc` 指针竞态与「先登记新序号再 requestCancel」导致新页被误取消的时序问题。`PdfPreviewWidget` 接入 `PdfRenderService`：后台线程打开路径/内存文档、页图串行队列、首帧占位→`pageReady` 贴图、翻页/缩放/换文档取消过期请求、`PdfRenderLimits` 生效；编辑工作副本仍主线程同步渲染，`refreshDirtyPages` 同时失效控件/服务页缓存。新增 `tests/qt_preview_async_test.cpp`（`-DSC_PDF_BUILD_TESTS=ON`，离屏 Qt）44/44 通过；既有门禁 m2 172 / m4 149 / m5 144 / m6 156 / m7 340、`check_exports` 102 导出、`smoke_electron_sdk.cjs` 115 全过，Electron SDK 产物已同步。
> - **2027-01-02 搜索高亮定位（main）**：`PdfPreviewWidget` 新增搜索命中缓存与高亮绘制（当前命中橙框强调、其余半透明黄色），v2 `PdfModule_Preview_SearchText` 保持“返回是否命中”语义并升级为命中高亮 + 自动滚动定位到首个命中；新增 6 个 `v3.0` 冻结后追加符号 `PdfModule_Preview_SearchHighlight`（返回命中数并定位）/`SearchGetHitCount`/`SearchGetCurrentHit`/`SearchPrev`/`SearchNext`/`SearchClear`（上下导航跨页循环、单页/连续模式均居中滚动），换文档/重载/进入或退出编辑/脏页刷新自动清空搜索状态；Poppler 未旋转坐标按页面 /Rotate 与 CropBox 换算为显示坐标并裁剪归一化。扩展 `tests/qt_preview_async_test.cpp` 至 70 项（搜索命中/高亮像素/上下循环/清除/连续模式滚动）、`tests/smoke_v3_m6.py` 增至 164 项（未 Attach 预览时 6 接口安全返回）；门禁：`check_exports.py` 108 导出（声明 24+84 全命中）、m2 172 / m4 149 / m5 144 / m6 164 / m7 340、Qt 70/70、`smoke_electron_sdk.cjs` 115，Electron SDK 产物已同步。
> - **2027-01-02 FlattenAnnotations 生产化 + 脱敏深层过滤（main）**：`PdfEditOverlayOps` 重写展平：默认 `flags=0` 矢量烘焙（注解 `/AP` 外观流作 Form XObject 挂入页面 `/XObject`（`/ApScFlt_<n>`），按 `/BBox`×`/Matrix` 变换后追加 `q re W n <F> cm /name Do Q` 并移除 `/Annots`；隐藏/NoView 仅移除、Popup/Link 跳过），`PDF_EDIT_FLATTEN_RASTER(0x1)` 保留整页 2x 栅格回退（8192px 单边 / 64M 总像素限制），非法 flags 位 `INVALID_ARG`；含 Widget 页自动先 `FlattenForm` 整表展平；会话层 `enterLongTask` BUSY 保护、合并 1 步 Undo、进度回调取消（`CANCELLED(-9)` 完整回滚且不产生 Undo 步）。新增 `src/Edit/PdfEditRedactDeep.h/.cpp` 两阶段深层脱敏：`redactDeepPre` 在页面内容脱敏前用词法扫描（跟踪 CTM / `q`/`Q`、`cm`、`gs`、`scn`/`SCN`、`Do`、`Tf`，深度≤12、单流访问≤64、任务≤4096）定位 Tiling Pattern（按 `XStep/YStep/BBox` 做周期平铺预像，>512 单元或 >1024 矩形退化整单元）与 ExtGState `/SMask` 软蒙版 Form，将显示坐标 marks 逆映射到其空间后经 scratch 页复用 MuPDF 过滤器局部脱敏；`redactDeepPost` 在脱敏后统计 Type3 实际显示字符码，仅清空未被引用的 CharProc 流（共享流保护、无 `/Differences` 保守跳过），`PdfEditRedactOps` 接入两阶段。头文件更新脱敏已知边界注释并追加 `#define PDF_EDIT_FLATTEN_RASTER 0x1`（导出符号不变，仍 108）。测试：`smoke_v3_m7.py` 增 r20（4 类容器：Pattern 局部、SMask Luminosity 像素级、Type3 未用 CharProcs、Flatten 生产化）至 **425** 项；`smoke_v3_m5.py` 更新旧展平/Widget 拒绝断言为矢量烘焙、栅格回退与 Widget 自动展平至 **154** 项；`smoke_electron_sdk.cjs` 更新展平 flags 断言后 **115** 项；门禁：m2 172 / m4 149 / m5 154 / m6 164 / m7 425、Qt 异步控件 70/70、`check_exports.py` 108 导出全命中，`scChatPdfViewer`/`scpdf_addon` 重链并同步 Electron SDK（DLL md5 三处一致）。
> - **2027-01-02 HTML 导出依赖治理（main）**：`Html2PdfExporter` 重写：① 探测顺序 显式 `wkPath` > 环境变量 `SCPDF_WKHTMLTOPDF` > `scChatPdf.ini [HtmlExport] wkPath`（支持 `SCPDF_CONFIG_INI` 覆盖路径，手写解析避免 QSettings 转义吃掉 Windows 反斜杠）> 程序目录（`/bin`、`/tools`、`/wkhtmltopdf/bin`）> `PATH`，配置路径无效时直接失败并指出来源，未找到时列出已搜索位置与安装引导；② 错误诊断覆盖启动失败/超时/非零退出（exitCode+stderr 单行截断）/未生成输出/缺少 `%PDF` 头/输出目录不存在/覆盖失败，错误缓冲按 UTF-8 边界截断且允许 NULL/0；③ 参数扩展：追加 `PdfExportOptions{PdfEditHeader h, wkPath, timeoutMs, dpi, zoom, flags(bit0 disableSmartShrinking), extraArgs}` 与 `PdfModule_ExportHtmlToPdfEx`（v2 `PdfModule_ExportHtmlToPdf` 签名不变，`conf=NULL` 默认 A4/10mm），ini 同名项与 `extraArgs`（`QProcess::splitCommand`）生效，非法值诊断 `-1`；④ 临时目录每次调用独立 `QTemporaryDir` 并返回前删除，输出写同目录临时文件→校验非空+`%PDF` 头→备份旧文件后原子替换（失败回滚旧输出），失败/超时清理临时文件并 `kill` 子进程；⑤ 超时等待 `timeoutMs>0` 优先，否则 `3000+jsDelayMs+7000`；⑥ 日志 `html` tag 记录二进制来源/成功/失败；⑦ 评估结论：保留 wkhtmltopdf（WebEngine/Chromium/QTextDocument 对比见 `docs/HTML_EXPORT.md` §7）。测试：新增 `tests/fake_wkhtmltopdf.cpp`（构建目录 `testbin/`，不打包 SDK）与 `tests/smoke_html_export.py` **115 passed**（未找到/短缓冲/NULL 缓冲、参数与 UTF-8/临时清理/替换无残留、各类失败保留旧输出、conf 校验与 NULL 默认、Ex 选项与非法值、ini 优先级/非法值、显式 1s 超时 kill 与自动时限覆盖 jsDelayMs）；头文件追加 1 个符号与 1 个结构体（导出 **109** = 声明 24+85）；文档新增 `docs/HTML_EXPORT.md` 并同步 README/config/scChatPdf.ini 注释。
> - 剩余路线图：无（用户清单 5 项已全部完成）；可选后续：页码缩略图/大纲、搜索大小写/整词选项、v2 预览日志埋点。

### M0 地基（已完成）


| 项 | 内容 |
|---|---|
| 任务 | ① 冻结基线 tag `v1.0.0`（已完成）② Auto 默认引擎切换 MuPDF 优先（已完成）③ `docs/EDIT_V3_PLAN.md`、`docs/HOST_INTEGRATION.md`、本排期 ④ 创建 `feat/v3-edit` 分支 ⑤ 新建 `include/scChatPdfEditApi.h` 骨架（类型/错误码/`PdfView_*`/`PdfEdit_*` 声明）⑥ 新建 `src/api/PdfModuleEditApi.cpp` 桩实现（统一返回 `PDF_EDIT_ERR_UNSUPPORTED`）⑦ CMake 选项 `SC_PDF_ENABLE_EDIT`、`SC_PDF_BUILD_SDK`、SDK 目录骨架 ⑧ 导出符号基线脚本（对比 `v1.0.0` v2 符号集合）⑨ 测试语料库目录与用例清单 ⑩ 无窗口渲染 POC：不创建 `QApplication/QWidget` 直接用 MuPDF/Poppler 渲染 RGBA 缓冲，确认 Headless 路径可行 |
| 交付物 | 头文件可被 C/C++ 编译；DLL 导出 v2 全部符号 + v3 桩；`dist/scChatPdf-sdk-*` 生成头/导入库/运行时目录；符号 diff 脚本；无窗口 POC 结论 |
| 验收 | 四个预设构建通过；v2 符号与 `v1.0.0` 一致；调任意 v3 接口返回 `PDF_EDIT_ERR_UNSUPPORTED`；旧宿主冒烟通过；无 Qt 应用对象时可产出页面 RGBA 缓冲 |
| 风险/回滚 | 仅增量文件，不动 v2 实现；出问题可直接放弃 v3 桩文件 |

### M1 编辑会话内核与保存（已完成）

| 项 | 内容 |
|---|---|
| 任务 | ① `MuPdfEditDoc`：`pdf_open`、密码认证、`pdf_has_permission(PDF_PERM_EDIT)` 校验、显示坐标↔PDF 坐标换算（封装 `/Rotate`、CropBox、原点）② `PdfEditSession`：句柄生命周期、内存工作副本、`IsModified`、错误缓冲/`LastError`、会话线程模型 ③ `PdfEditHistory`：操作日志 + 内存快照（`maxSteps/maxSnapshotBytes`、Undo/Redo/CanUndo/CanRedo）；先支持元数据/旋转作为验证操作 ④ `PdfEditSave`：Full/Incremental/Auto、`do_garbage/do_compress`、备份 `.bak` + 临时文件 + 原子替换、中文路径处理、加密/权限选项（Keep/None/User）、`ExportBuffer`/`FreeBuffer` ⑤ `PdfEdit_SetMetadata`、`PdfEdit_RotatePage`/`SetPageRotation`（作为首批可测操作）⑥ 坐标/权限/保存单元测试 ⑦ `PdfView_*` 基础无窗口视图 API：`Open/OpenFromMemory/Close/GetPageCount/GetPageInfo/SetEngine/GetEngineName/RenderPage(RGBA)/FreeImage`，与 `PdfEdit_RenderPage` 渲染工作副本 |
| 交付物 | `src/Edit/` 核心文件 + `src/api/PdfModuleEditApi.cpp` 会话/保存类实现 + `src/View/` + `PdfView_*` 基础实现；`scChatPdfViewer` 加"编辑-旋转/元数据/保存"最小验证入口 |
| 验收 | 打开加密/无权限文档行为正确；旋转页保存后外部阅读器（SumatraPDF/Chrome）显示一致；中文路径保存成功；Undo/Redo 正确；保存失败不破坏原文件；取消/异常不泄漏句柄 |
| 前置 POC | 中文路径 `pdf_save_document`/`fz_output` 行为实测（若需宽路径输出封装在此步完成） |
| 风险/回滚 | 保存策略与坐标换算是最易出错点：先落测试用例再实现；如增量保存异常，Auto 降级为 Full 作为保底 |

### M2 页面 / 文档级操作（已完成）

| 项 | 内容 |
|---|---|
| 任务 | ① `DeletePages` / `MovePage` / `InsertBlankPage` / `InsertPdf`（含源文件密码/页范围/页树插入）② `SetCropBox`（含重置）③ `ExtractPages`（提取到新文件）④ `BeginBatch/EndBatch/CancelBatch` 接入撤销栈 ⑤ 合并/拆分/提取配方用例 ⑥ `GetPageInfo` 完整字段（旋转、CropBox、MediaBox）⑦ 追加"元数据编辑"补全所有常用 key |
| 交付物 | 页面/文档操作全部 C API 可调；viewer 加页面管理演示菜单；M1/M2 测试用例集 |
| 验收 | 删除/插入/移动/旋转/裁剪/提取/合并后页数/顺序/尺寸/旋转正确；提取产物可独立打开；批量事务一步撤销；大页数（数百页）操作与保存无明显卡顿 |
| 进度 | 页面操作/批量事务/MediaBox/pageRotation 已完成（`039fb6d`）；`PdfView_*` 全部实现并委托 `src/View/PdfViewSession`（含 `OpenFromMemory`/`FindText`，桥接在 `PdfModuleEditApi.cpp`）；viewer「页面」演示菜单已完成；`tests/smoke_v3_m2.py` 在 `qt65-mingw`/`qt65-msvc` 清理重建后均 162/162 通过 |
| 依赖 | M1 完成 |

### M3 Phase 1 收口与发布 `v1.1.0`（已完成，已合并 main / tag `v1.1.0`）

| 项 | 内容 |
|---|---|
| 任务 | ① SDK 目录最终布局（`include/lib/bin`、`share/poppler`、`scChatPdf.ini`、`scChatPdfConfig.cmake`）；产物输出到 `dist/`（忽略不入库，`SC_PDF_SDK_DIR` 可指向仓库外）② Electron SDK 雏形：N-API 插件（`qt65-msvc`，x64，加载于 `utilityProcess`）+ `@scpdf/pdf-core` TS 类型封装 + Vue3 最小渲染示例（渲染 RGBA 到 canvas、页面操作）③ 更新 README/对接文档（Qt/Electron 两套 link 示例、工具链匹配矩阵、线程约定、**新项目独立仓库消费 SDK 的方式**）④ 全量回归：四预设构建、v2 符号 diff、旧宿主替换 DLL 冒烟、v2 功能冒烟 ⑤ 合并 `feat/v3-edit` 到 `main`，打 tag `v1.1.0` ⑥ 新项目（独立仓库）的 Qt 与 Electron 工程均可按 SDK 对接（先接只读 + Phase 1 编辑能力） |
| 交付物 | Qt SDK 包 + Electron SDK 雏形（插件/TS 封装/Vue3 示例）+ tag `v1.1.0` + 更新文档 |
| 验收 | Qt 与 Electron 工程仅用对应 SDK 即可 link/加载并跑通打开、渲染、旋转/删页/合并/保存；旧宿主无回归 |
| 进度 | SDK 打包/配置包、Electron SDK + Vue3 示例、导出符号/Electron 冒烟脚本、README/HOST_INTEGRATION/tests 文档已完成；独立 Qt CMake 消费工程（MSVC/MinGW 均用头文件+配置包编译链接运行）、Node 加载 Electron SDK 跑通打开/渲染/编辑/保存；四预设回归与旧宿主桥接冒烟结果及 GUI 预览限制见 `tests/README.md` |
| 依赖 | M2 完成 |

### M4 查找与标注类

| 项 | 内容 |
|---|---|
| 任务 | ① `FindText`（复用 `fz_search_page` 产出 quads，支持指定页/全部页、大小写；同时挂到 `PdfEdit_*` 与 `PdfView_*` 供两套 overlay 共用）② `GetTextQuadsInRects`（按文本行命中，给框选高亮/脱敏用；同上双入口）③ 文本标记 `AddTextMarkup`（高亮/下划线/删除线/波浪线，quad）④ `AddTextAnnot`（便签）、`AddFreeText`、`AddInk`（分段手绘）、`AddShape`（线/箭头/矩形/椭圆）⑤ 保存前统一 `pdf_update_page` 生成 appearance ⑥ `ListAnnotations` / `DeleteAnnotation` ⑦ 标注操作接入撤销栈与批量事务 |
| 交付物 | 查找/文本几何/标注类 C API + 单测 + viewer 验证入口 |
| 验收 | 搜索结果 → 高亮/下划线位置与预览像素级对齐（含旋转/裁剪/缩放）；外部阅读器显示标注；删除/重做正确；`AddInk` 多笔画连续 |
| 进度 | 2026-12-31 工作区落地（未提交）：`src/Edit/PdfEditGeometry.h`（几何辅助）、`PdfEditContentOps.cpp`（`findText` 用 `fz_match_page_cb`、`textQuadsInRects` 按文本行聚合并输出首末字符定向四边形 `PdfTextQuad`）、`PdfEditAnnotOps.cpp`（标注全套 + `listAnnotations`/`deleteAnnotation` + `updateAnnotationAppearances` + 失败回滚）、`PdfEditSession` 接入快照/撤销与保存前 appearance 刷新；引擎层 `IPdfDocument::textLineQuadsInRects`（MuPDF 实现，保留旋转页行方向；Poppler 默认 Unsupported）+ `PdfViewSession::textQuadsInRects`/`findText`（修复 MuPDF 旋转页二次坐标变换）；C API 桥接 `PdfModuleEditApi.cpp`（含新导出 `PdfView_GetTextQuadsInRects`，声明数 97→98）；viewer「标注」演示菜单；新增 `tests/smoke_v3_m4.py`（含旋转页定向 quad 与 `PdfView_FindText` 用例）。2027-01-01 Windows 四预设清理重建通过，`smoke_v3_m4.py` 均 149/149，`check_exports.py` 99 导出全通过（详见 `tests/README.md`） |
| 依赖 | M1/M2（M3 之前可并行开发，合回分支后集成） |

### M5 水印 / 图片签名 / 文本框 / 中文字体

| 项 | 内容 |
|---|---|
| 任务 | ① `PdfEditFontProvider` + 内置 OFL 中文字体打包（构建后随 DLL 资产分发，支持 `fontPath` 覆盖）② `AddTextBox`（排版、自动换行、对齐、行高、颜色、透明度、背景）③ 保存前 `pdf_subset_fonts` 子集化与体积验证 ④ `AddImage`（PNG 透明/JPG、保持比例、透明度）⑤ `AddWatermark`（文字/图片、旋转、平铺、居中、内容上下层）⑥ 展平 POC：`fz_new_pdf_device` 重绘页面验证注释/表单展平保真度，决定 `FlattenAnnotations/FlattenForm` 实现策略与限制 ⑦ 字体/水印/签名测试（中文、多页、大图） |
| 交付物 | 字体资产 + 文本框/图片/签名/水印/展平 API + 测试与限制说明 |
| 验收 | 中文文本与中文水印外部阅读器无乱码、字体已子集化；透明 PNG 签名显示正确；多页水印位置/旋转一致；文档体积增长可控 |
| 进度 | 2026-12-31 工作区落地（未提交，待 Windows 端构建验证）：`resources/fonts/SCPDFSansSC-Regular.ttf`（11MB）+ `SCPDFSerifSC-Regular.ttf`（15MB）+ `OFL.txt`；`PdfEditFontProvider.h/.cpp`（嵌入复用→系统同名→近似→内置 OFL 链、`@document`/`@name:`/`@resolved:n`、字符覆盖与空轮廓检查；静态复审后 `@document` 支持全文档扫描嵌入字体并对本页/跨页来源给出提示）；`PdfEditOverlayOps.h/.cpp` + `PdfEditOverlaySession.cpp`（手写内容流文本框/图片/水印/整页栅格化展平 POC、旋转/裁剪页坐标、撤销快照与失败回滚；静态复审修复本页字体字典挂接、跨页字体复制、PARTIAL 缺字数、FreeText 中文嵌入 AP 与旋转/CropBox 坐标、展平 flags/Widget 参数校验）；C API 实现 `PdfEdit_AddTextBox/AddImage/AddWatermark/FlattenAnnotations/ResolveTextFont`，`PdfEdit_Save/ExportBuffer` 接入临时文档 `pdf_subset_fonts` 子集化（保留原加密时跳过；失败自动回退）；公开头追加 `PdfEditFontMatchInfo` 与 `PdfEdit_ResolveTextFont`（只追加）并明确 `opacity=0` 默认语义；CMake 编译宏 `SCPDF_FONT_SOURCE_DIR`、产物/SDK/Electron 包复制 `bin/resources/fonts/`；viewer 新增「内容」演示菜单；`tests/smoke_v3_m5.py` 补充嵌入复用实际绘制（含跨页）、`opacity=0`、FreeText 嵌入字体与 Flatten 拒绝用例；文档同步。限制：展平 POC 为整页 2x 栅格化（原文字仍可提取但视觉变栅格，612×792 约 6MB），`FlattenForm` 留 M6；2027-01-01 Windows 四预设清理重建通过，`smoke_v3_m5.py` 均 144/144，`check_exports.py` 全通过 |
| 依赖 | M4（标注对象/外观流经验复用）；字体与展平 POC 可在 M4 期间提前启动 |

### M6 表单 / 预览联动 / 编辑工具模式

| 项 | 内容 |
|---|---|
| 任务 | ① 表单：`ListFormFields` / `SetFormFieldValue` / `FlattenForm`（基于 M5 POC 结论）② Qt 宿主预览内存流：扩展 `MuPdfDocument` 支持 `fz_open_memory`，实现 `PdfModule_Preview_LoadFromMemory/ReloadFromMemory`（保留当前页/缩放/视图模式）③ Qt 宿主 `PdfEdit_BindPreview` / `SetAutoPreviewRefresh` / `RefreshPreview`：脏页失效 + 100ms 防抖 + 批量结束单次刷新；编辑态临时切 MuPDF 预览 ④ `src/ui/edit/` Qt 工具模式：`SELECT_TEXT`、高亮/下划线/删除线、`REDACT_RECT`、`NOTE`、`TEXTBOX`（内联 `QTextEdit` 浮层）、`INK`、`SHAPE`、`IMAGE` ⑤ Electron/Vue3 参考 overlay：Canvas/WebGL 渲染 + SVG/DOM 手势层，按脏页调用 `PdfEdit_RenderPage` 刷新，与 Qt overlay 共用同一套编辑/几何 API ⑥ `ChangedCallback`（内容变化/撤销状态/选区变化）与 `ProgressCallback`（长任务进度、取消）⑦ 预览联动与手柄交互测试（含连续模式/旋转页/取消工具/Esc） |
| 进度 | 2026-12-31 工作区落地（未提交，待 Windows 端 Qt/MSVC 构建验证）：新增 `src/Edit/PdfEditFormOps.h/.cpp`（`ListFormFields` 按全限定名去重合并同页多 widget、跨页字段 `page=-1` 不合并坐标、`SetFormFieldValue` 全字段校验文本/复选/单选/下拉、只读/未知/非法值校验、`formFindFieldAt` 按实际 widget 命中、`formFieldOptions` 读取单选/下拉选项、`FlattenForm` 走 `pdf_bake_document` 矢量烘焙；纯 MuPDF harness 26 项已实测）；新增 `src/Edit/PdfEditRenderOps.h/.cpp`（0-based 工作副本渲染 RGBA8888，flags bit0 含注释/bit1 抗锯齿，渲染后恢复调用前 AA 级别，单边 8192/总像素 64M 限制）；`PdfEditSession` 增加预览绑定/100ms 防抖/脏页集合与结构脏标记/工具状态/Changed/Progress 回调/批量延迟刷新，`setAutoPreviewRefresh(true)` 补刷已有脏页，`MuPdfDocument`+`PdfEngineFactory` 支持内存打开；C API 句柄改为带引用计数包装，回调内 `PdfEdit_Close` 延后到最外层 API 返回（Overlay 直调路径走 Qt 队列销毁）防 UAF；C API 实现表单四接口、`PdfEdit_RenderPage`、`PdfModule_Preview_LoadFromMemory/ReloadFromMemory`、`BindPreview/SetAutoPreviewRefresh/RefreshPreview/SetTool/GetTool/SetChangedCallback/SetProgressCallback`；`PdfPreviewWidget` 增加内存加载重载、overlay 安装/销毁、会话工作副本页渲染器与脏页局部刷新（内容级编辑不清空整篇缓存/不整篇重载，页树/旋转/裁剪/undo 等结构变化才明文整篇重载）；`src/ui/edit/PdfEditOverlay.*`/`PdfEditToolController.*` 手势实现（SELECT_TEXT 保留 quads 高亮并通知选区变更，单选/下拉弹选项框，overlay `errorOccurred/redactionReady` 接 Core 信号），新增 `src/Edit/PdfEditOverlayBridge.*`；公开 `PdfEditAnnotStyle` 尾部追加可选 `fontPath/bold` 且兼容旧 structSize，`TEXTBOX` 透传字体与粗体；Electron 插件新增 `editRenderPage/editListFormFields/editSetFormFieldValue/editFlattenForm`（修复表单枚举异常路径泄漏），JS/TS 包装与 Vue3 示例增加表单/脱敏选区参考 overlay；viewer 增加「表单」「工具」菜单并改为复用会话明文/脏页预览刷新（绑定失败才回退明文导出）；新增 `tests/smoke_v3_m6.py` 并补跨页字段/扩展样式/回调内 Close 用例；CMake/文档同步。限制：云主机无 Qt 开发头，Qt/Electron 原生部分待 Windows 端编译验证；`REDACT_RECT` 在 M6 只输出选区不脱敏；`FlattenForm` 仅矢量烘焙无栅格回退；`BindPreview` 需先 `Preview_Attach`；结构级变更仍为准线程同步整篇重载（内容级已走脏页局部刷新）；2027-01-01 Windows 四预设（`qt65-msvc` 含 Electron addon）编译通过，`smoke_v3_m6.py` 均 154/154、`smoke_electron_sdk.cjs` 40/40 |
| 交付物 | 表单 + Qt 预览联动/工具层 + Vue3 参考 overlay + viewer 工具条演示（选择工具、样式由调用方传入） |
| 验收 | 每次编辑预览自动刷新且保持视口不跳动；两套 overlay 手势坐标命中准确（含旋转/缩放/连续模式）；回调线程在 GUI 线程且不重入崩溃；关闭/解绑后无残留对象；表单填写在外部阅读器显示正确 |
| 依赖 | M4、M5；工具 overlay 可在 M4/M5 期间用临时 API 并行开发，M6 集成 |

### M7 脱敏 / 覆盖改字 / 优化 / 发布冻结 `v3.0`（2027-01-02 工作区落地）

| 项 | 内容 |
|---|---|
| 任务 | ① `RedactRects` / `RedactQuads` / `RedactSearchText`（`pdf_apply_redaction` 真实删除内容、填充色/透明、可选去元数据）② `ReplaceText`（脱敏 + 原位置叠加新文本，不重排）③ `Optimize`（图片降采样 `maxImageDpi`、JPEG 重编码质量、对象回收/压缩）④ 长任务后台化与进度/取消完善（保存/优化/脱敏/大文件插入）⑤ 日志埋点主路径接入 ⑥ 性能与内存压测（100 次编辑/撤销、100 次保存、大文件、连续模式滚动刷新）⑦ SDK 增加 `scChatPdfConfig.cmake`；Electron SDK 最终版（N-API 插件/TS 类型文档/Vue3 示例补全）；README/对接文档完善 ⑧ API v3.0 评审冻结，打 tag `v3.0` |
| 交付物 | 脱敏/改字/优化 API + 完整测试报告 + Qt/Electron SDK 最终版 + tag `v3.0`；顺手修复 HTML 导出两处 v2 已知问题（`waitForFinished(3000)` 未考虑 `jsDelayMs`、失败路径未 kill 子进程） |
| 验收 | 脱敏后复制文本/提取文字取不到原内容（非仅画黑块）；外部阅读器显示正确；大文件保存有进度可取消；100 次编辑/保存无内存与句柄泄漏；v2/v3 导出符号与文档一致；Qt 与 Electron 新项目基于 SDK 集成全部通过 |
| 进度 | 2027-01-02 工作区落地：新增 `src/Edit/PdfEditRedactOps.h/.cpp`（`applyRedactMark`/`redactDocumentPages` 走 `pdf_apply_redaction`、`replaceTextInPage`、`optimizeDocumentImages` 走 `pdf_rewrite_images`、`clearDocumentMetadata` 清 Info/XMP、选项归一化）与 `src/Edit/PdfEditRedactSession.cpp`（`RedactRects`/`RedactQuads`/`RedactSearchText`、覆盖式改字 `ReplaceText`（透明脱敏 + 原 bbox 叠加新文本，`fitMode=1` 超宽缩字号下限 50% + 裁剪兜底）、`Optimize`（图片降采样/有损图 JPEG 重编码/`garbage=3` 重写 + 幂等指纹 `m_lastOptimizeKey`，任何修改/撤销/重做后失效））；`PdfEditSession`：`SetPasswords` 独立生效（`KEEP` 沿用、`encryptMode=1` 清除、`2` 覆盖）、`SetHistoryLimit` 的 `maxSnapshotBytes` 字节预算 FIFO（每栈至少留 1 步，调小立即裁剪）、长任务 `m_busy` 重入保护 + RAII `LongTaskRelease`（Save/InsertPdf/脱敏/改字/优化），`InsertPdf` 改逐页进度 + 取消回滚、回调内重入 Undo/Redo 返回 BUSY；C API：`PdfEdit_RedactRects/RedactQuads/RedactSearchText/ReplaceText/Optimize/SetPasswords` 由桩转真实实现 + 主路径日志埋点（Open/Save/Undo/Redo/ExportBuffer/FlattenForm/M7 六接口）；Electron：`scpdf_addon.cpp` 新增 6 个 N-API 方法（`editRedactRects/editRedactQuads/editRedactSearchText/editReplaceText/editOptimize/editSetPasswords`）与解析 helper，`js/index.js` + `index.d.ts` 增加 `RedactOptions/OptimizeOptions` 与 6 个方法，Vue3 示例 `worker.cjs`（`redactRect/replaceText/optimize` + `stateAfterEdit`）与 `renderer/app.js` 的 `onOverlayUp` 真正落脱敏；Qt viewer：`MainWindow` 接收 overlay `redactionReady`（对象树查找 + 字符串信号，保持只依赖 C API）确认后 `PdfEdit_RedactRects` + 刷新预览；`Html2PdfExporter` 修复 `waitForFinished` 超时纳入 `jsDelayMs` 且超时/异常路径 `kill()` 子进程；新增 `tests/smoke_v3_m7.py`（r01~r17）；头文件注释定稿（`SetHistoryLimit` 字节预算、`SetPasswords` 交互矩阵、脱敏/改字/优化语义与已知边界）、版本号 `1.3.0`（CMake/README/对接文档/计划/Electron 包与 README）；2027-01-02 `qt65-mingw` 实跑：`smoke_v3_m7.py` 225/225、回归 `smoke_v3_m2/m4/m5/m6` 172/149/144/154 全过、`check_exports.py` 99 导出与头文件 24+75 声明全命中（`qt515-*` 本机未装 Qt 5.15.2、`qt65-msvc` 的 `vcvars64` 需 `reg.exe` 被沙箱拦截，两分支与 `scpdf_addon.node` 待补跑）。限制：脱敏对 Pattern / Type3 字形 / 软蒙版内部不过滤（MuPDF `recurse=0` 行为）；`Optimize` 重编后明文重开工作副本（原加密需 `SetPasswords` 或 `encryptMode=2/1`）；Electron addon 仍为同步调用（建议放 utilityProcess）；外部阅读器（Chrome/Sumatra/WPS）目视与压测待 Windows 端补录 |
| 依赖 | M6 完成；脱敏 API 可在 M4 的 FindText/Quads 完成后提前实现内部函数 |

---

## 3. 并行轨道

| 轨道 | 负责内容 | 参与里程碑 |
|---|---|---|
| A 编辑内核 | `src/Edit/`：会话、历史、保存、页面、内容、字体、脱敏、优化 | M0~M3、M4~M7 |
| B 预览与交互 | Qt 预览内存流重载/脏页刷新/内置 overlay（`src/ui/edit/`）+ Vue3 参考 overlay | M0（接口研究）、M4~M6 |
| C SDK 与宿主对接 | Qt/Electron SDK 目录、CMake 配置包、导出符号门禁、对接文档、新项目联调支持 | M0、M3、M6、M7 |
| D 测试与语料 | 测试语料库、单测/集成用例、外部阅读器验收、内存/稳定性回归 | 全里程碑持续 |
| E Electron 桥接与无窗口视图 | `src/View/`（`PdfViewSession`）+ `src/api/PdfModuleEditApi.cpp`（`PdfView_*` 桥接）、N-API 插件（`qt65-msvc`，x64）、`@scpdf/pdf-core` TS 封装、Vue3 示例 | M0 POC、M1、M3、M4、M6、M7 |

---

## 4. 关键风险与缓冲安排

| 风险项 | 安排 |
|---|---|
| 中文路径保存 / 原子替换 | M1 第一件事做 POC + 单测，通过后再铺开其他操作 |
| 坐标换算（旋转页/CropBox/连续模式） | M1 封装统一接口并建立坐标回归用例；M4/M6 交互前必须全绿 |
| 展平保真度 | M5 先 POC，不达预期则默认不展平、只提供"栅格化展平"并明确限制，不阻塞主线 |
| 大文件/内存 | M1 定会话内存上限与取消机制；M7 压测兜底 |
| 增量保存兼容性 | Auto 模式出错自动降级 Full；保存前后校验页数/可渲染 |
| 旧宿主回归 | 每个里程碑门禁跑 v2 符号 diff + 旧 host 替换 DLL 冒烟 |
| 新项目对接偏差 | 新项目为独立仓库，只消费 SDK 产物（不引用本仓库源码/不建子目录）；M3 就交付可用 Qt SDK 与 Electron SDK 雏形，让两类宿主尽早接入验证，不等到 M7 |
| Headless 渲染依赖 Qt 应用对象 | M0 先做 POC：不创建 `QApplication/QWidget` 直接渲染 RGBA；不满足则拆无 Widgets 的 headless 变体/去除依赖，禁止让 Electron 起 Qt 事件循环 |
| Electron 桥接/崩溃/性能 | 插件默认放 `utilityProcess`，保留 sidecar 方案切换；渲染帧前端 LRU + 预取 + 防抖；SDK 按 Electron 版本/架构分目录，只用标准 N-API |
| 双宿主手势不一致 | 坐标/错误码/撤销语义由 C API 统一；Qt overlay 与 Vue3 overlay 共用同一回归用例集 |

---

## 5. 每个里程碑统一完成定义（DoD）

1. 代码：功能完成，无编译告警新增，C API 有注释与错误码约定，头文件结构体遵循 `{structSize, version}`。
2. 测试：新增单测/集成用例通过，相关语料回归通过。
3. 兼容：v2 导出符号与 `v1.0.0` 基线一致；旧宿主替换 DLL 冒烟通过。
4. 构建：对应 Qt/工具链预设构建通过，SDK 目录与导出清单更新。
5. 文档：更新 README / 方案文档 / 使用示例；破坏性或有损功能写清限制。
6. 提交：小步提交记录清晰，里程碑验收后合并 `main` 并打对应 tag。

---

## 6. 冻结基线记录：`v1.2.0`（M0~M6 收口，2027-01-01）

> 状态：**已冻结**。`main` 以 tag `v1.2.0` 为 M0~M6 交付基线；M7（脱敏/改字/优化/v3.0 冻结）待用户启动时再开，启动前不改本基线。

| 项 | 内容 |
|---|---|
| 版本号 | `CMakeLists.txt` `project(scChatPdf VERSION 1.2.0)`；`sdk/electron/js/package.json` `1.2.0`；SDK 配置包 `scChatPdfConfigVersion.cmake` / `scChatPdfConfig.cmake` 均为 `1.2.0`；产物名/导出名不变（`scChatPdf_qt65.dll` / `scChatPdf_qt515.dll`） |
| 冻结范围 | ① C API：`include/scChatPdfApi.h`（v2，24 声明，字节级冻结）+ `include/scChatPdfEditApi.h`（v3，75 声明，M1~M6 已实现接口签名/语义冻结，只允许追加）；DLL 导出 99 个（`PdfModule_*` 26 + `PdfEdit_*`/`PdfView_*` 73）<br>② Qt SDK 布局：`dist/scChatPdf-sdk-<qt>-<toolchain>/`（include/lib/bin + 运行时 DLL + share/poppler + scChatPdf.ini + CMake 配置包）<br>③ Electron SDK：`dist/scpdf-sdk-electron-win-x64/`（`addon/scpdf_addon.node` 52 个 N-API 方法 + `@scpdf/pdf-core` JS/TS 包装含 M4/M5/M6 + Vue3 示例） |
| 门禁结果 | 四预设（`qt65-mingw`/`qt515-mingw`/`qt65-msvc`/`qt515-msvc`）在版本号变更后增量全量重编通过（各 44/46 目标，`qt65-msvc` 含 `scpdf_addon` 与 Electron SDK 重新打包）；`smoke_v3_m2.py` 172/172、`smoke_v3_m4.py` 149/149、`smoke_v3_m5.py` 144/144、`smoke_v3_m6.py` 154/154（四预设一致）；`check_exports.py` 四预设全过（v2 基线 24/24、v3 声明 75/75 全导出）；`smoke_electron_sdk.cjs` 92/92 |
| 冻结的已知限制 / 遗留 | ① M7 桩仍返回 `PDF_EDIT_ERR_UNSUPPORTED`：`PdfEdit_RedactRects/RedactQuads/RedactSearchText`、`PdfEdit_ReplaceText`、`PdfEdit_Optimize`、`PdfEdit_SetPasswords`（可用 `Save` 的 `encryptMode=2` 选项重设密码）<br>② `SetHistoryLimit` 的 `maxSnapshotBytes` 仍为预留参数（仅按步数封顶）<br>③ `FlattenAnnotations` 为整页 2 倍栅格化 POC、`FlattenForm` 仅矢量烘焙；`REDACT_RECT` 工具在 Qt overlay 只出选区不脱敏<br>④ Electron N-API 仍为同步调用（JS 方法 Promise 形态），须放 `utilityProcess`；不暴露 `Changed/ProgressCallback`、`SetTool/GetTool`、`BindPreview`、`PdfModule_Preview_*`（Qt 宿主能力）<br>⑤ Electron/Vue3 真实窗口联调与 viewer GUI 工具菜单人工目视未自动化 |
| 冻结后解冻条件 | 仅当启动 M7 并发布 `v3.0` 时解除；M7 实现期间只允许在现有冻结接口上**追加**，不得改 M0~M6 已冻结的签名/语义。M7 桩签名在 `v3.0` 前仍暂定 |
| 新增 tag | `v1.2.0`（annotated tag，指向冻结提交） |

---

## 7. v3.0 冻结声明（M7 收口）

- 公开头 `include/scChatPdfEditApi.h` 的 v2 段与 v3 段 ABI/签名自本版本起冻结，后续版本只追加不修改；
- 6 个 M7 占位接口（`PdfEdit_RedactRects`/`RedactQuads`/`RedactSearchText`、`PdfEdit_ReplaceText`、`PdfEdit_Optimize`、`PdfEdit_SetPasswords`）已转真实实现；M7 同时新增就地改字三接口 `PdfEdit_GetTextInRect`/`GetTextMetricsInRect`/`CommitInlineText`（及 `PdfEditTextMetrics`），当前共 **102** 导出（v2 24 + v3 78，`check_exports.py` 全量命中）；
- `PdfEdit_SetHistoryLimit` 的 `maxSnapshotBytes` 字节预算 FIFO、长任务 `BUSY(-12)` 重入保护、`InsertPdf`/`Save` 进度取消随本次一并生效；
- Electron 插件新增 6 个 M7 方法（`editRedactRects/editRedactQuads/editRedactSearchText/editReplaceText/editOptimize/editSetPasswords`）；
- 版本号 1.3.0（`CMakeLists.txt` / `sdk/electron/js/package.json` / README / 对接文档），tag：`v3.0`。
- `v3.0` 之后按“只追加不改既有签名”追加 6 个预览搜索接口（`PdfModule_Preview_SearchHighlight`/`SearchGetHitCount`/`SearchGetCurrentHit`/`SearchPrev`/`SearchNext`/`SearchClear`），当前导出 **108**（v2 24 + v3 78 + 追加 6）。
