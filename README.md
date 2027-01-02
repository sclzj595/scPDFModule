# scPDFModule（scChatPdf）

面向 Qt 桌面/嵌入端应用的 **PDF 预览与 HTML 导出模块**：以 `C API 动态库（DLL） + 单头文件` 的形式提供给宿主（如 scChat）集成，同时自带一个仅通过 C API 调用的独立预览器 `scChatPdfViewer` 用于联调与验证。

- 当前版本：`scChatPdf 1.3.0`（C API v2.0.0 已冻结；v3 `PdfView_*` / `PdfEdit_*` M0~M7 已全部落地，含脱敏/改字/优化/密码与长任务进度，随 `v3.0` 冻结）
- 语言/标准：C++17（对外为纯 C ABI）
- 支持矩阵：Qt 5.15.2 / Qt 6.5.3 × MinGW（GCC 8.1 / 11.2）/ MSVC 2019 x64（Windows），Linux 方向预留

---

## 特性

### 双 PDF 引擎

| 引擎 | 版本 | 说明 |
|---|---|---|
| MuPDF（C API） | 1.28.2 | 默认首选引擎，纯 C DLL；同时是 v3 编辑引擎 |
| Poppler（poppler-qt5 / poppler-qt6） | 24.03.0 | 备选/回退引擎（最后一个 C++17 版本） |

- 运行期选择：`scChatPdf.ini` 的 `[Engine] type`（`auto/poppler/mupdf`）或接口 `PdfModule_Preview_SetEngine(0/1/2)`；**接口设置优先于 ini**。
- 指定引擎未编入（缺 DLL）或打开失败（文件损坏/不支持等）时自动回退到可用引擎，宿主无感；`PdfModule_Preview_GetEngineName` 可查询当前文档实际使用的引擎名。
- 密码错误、参数非法等不可回退错误不会切换引擎。

### 预览（C API v2.0.0）

- 挂载到宿主窗口（`winId`）：内部创建预览控件并随宿主尺寸自适应。
- 基础操作：加载 PDF、上一页/下一页、跳页、放大/缩小、文本搜索（命中高亮/自动定位/上下导航）、页数/当前页查询。
- 视图模式：`0` 单页（翻页由上层驱动）、`1` 纵向连续滚动（内部处理滚动、懒渲染、当前页计算）。
- 缩放与适应：`10% ~ 800%` 百分比缩放；`0` 保持当前 / `1` 适应宽度 / `2` 适应整页，窗口尺寸变化自动重算。
- 跳页滚动：`PdfModule_Preview_ScrollToPage`，连续模式滚到页顶并更新当前页。
- 当前页变化回调：`PdfModule_Preview_SetPageChangedCallback`（可为 NULL 取消）。
- 画布底色：`PdfModule_Preview_SetCanvasColor`（`0xRRGGBB`，`0xFFFFFFFF` 恢复白色）。
- 渲染与性能：页位图 LRU 缓存（上限 8 页 / 96MB）、滚动停止后防抖预渲染相邻页、尺寸变化防抖重算适应缩放、内容超出视口时按住左键拖拽平移、`QImage` 缩放锚点保持（换页/缩放不跳动）。

### HTML → PDF 导出

- 通过外部 `wkhtmltopdf` 子进程导出；探测顺序：显式 `wkPath`（`PdfModule_ExportHtmlToPdfEx`）> 环境变量 `SCPDF_WKHTMLTOPDF` > `scChatPdf.ini [HtmlExport] wkPath` > 程序目录及 `bin/`、`tools/`、`wkhtmltopdf/bin/` > `PATH`；配置了路径但找不到时直接失败并指出来源，未配置时列出全部已搜索位置与安装引导。
- 可配置：页尺寸（mm）、四边距（mm）、横竖屏、JS 渲染等待延迟（适配 ECharts 等图表，v2 `PdfExportConf`，`conf=NULL` 走默认 A4/10mm）；扩展选项（追加 `PdfModule_ExportHtmlToPdfEx` + `PdfExportOptions`，或 ini `[HtmlExport]`）：`wkPath`、`timeoutMs`、`dpi`、`zoom`、`disableSmartShrinking`、`extraArgs`。
- 依赖治理：每次调用独立临时目录并在返回前删除；输出先写同目录临时文件并校验 `%PDF` 头后原子替换（已有输出失败时保持不变）；启动失败/超时/非零退出/产物无效均有带上下文的诊断，超时强制 `kill` 子进程。详见 [docs/HTML_EXPORT.md](docs/HTML_EXPORT.md)。

### v3 无窗口视图与编辑（`include/scChatPdfEditApi.h`，M0~M7）

- **无窗口视图 `PdfView_*`**：打开/内存打开、页数/页信息、引擎切换/查询、按目标像素渲染 RGBA8888、
  全文/单页文本查找与文本行 quads，不创建 `QApplication/QWidget`，供 Electron/QML/自绘 UI 使用（页索引 1-based）。
- **编辑内核 `PdfEdit_*`**（仅 MuPDF，M0~M7 全部落地）：打开/内存打开（内存工作副本，不改原文件）、
  页面增删移、旋转、CropBox、插入/提取、元数据、批量事务与 Undo/Redo（步数 + 快照字节预算 FIFO）、
  Full/Incremental 保存（`.bak` 备份 + 原子替换）、`ExportBuffer`、AES-256 加密/解密/权限。
- **查找/标注/内容叠加**：全文/单页查找与 quads 几何、四种文本标注、便签/FreeText/Ink/形状/图片、
  文本/图片水印、文本框与字体解析（`@document`/`@name`/路径、内置 OFL 中文字体、保存时子集化）、
  表单字段枚举/改值/展平、注解展平（默认矢量烘焙：注解 `/AP` 作 Form XObject 挂入页面、文字保持可搜索，
  `PDF_EDIT_FLATTEN_RASTER` 可回退整页 2x 栅格；含 Widget 页自动先整表展平；进度回调可取消并回滚）。
- **M7 编辑能力**：脱敏（矩形/quads/关键字真实删除，支持填色/透明/清元数据；深层过滤 Tiling Pattern
  周期平铺预像、ExtGState `/SMask` 软蒙版 Form、Type3 未用 CharProcs）、覆盖式改字
  （不重排，原位叠字并自动缩放/裁剪）、图片降采样/重编码优化（一步 Undo、同参数幂等）、
  就地改字（`GetTextInRect`/`GetTextMetricsInRect`/`CommitInlineText`）、密码设置与长任务取消/BUSY 保护。
- **宿主联动（M6）**：内存加载/重载预览、编辑会话绑定预览与自动刷新、编辑工具模式（0~18）、
  变更回调与进度回调、编辑工作副本渲染 `PdfEdit_RenderPage`。
- **SDK 打包**：构建时生成 `dist/scChatPdf-sdk-<qt>-<toolchain>/`（头、导入库、DLL、运行时、`share/poppler`、
  `scChatPdf.ini`、`scChatPdfConfig.cmake`）；MSVC + Qt6 可额外构建 Electron SDK
  `dist/scpdf-sdk-electron-win-x64/`（N-API 插件 + `@scpdf/pdf-core` + Vue3 示例，见 `sdk/electron/README.md`）。
- **回归脚本**：`tests/smoke_v3_m2/m4/m5/m6/m7.py`、`tests/check_exports.py`（导出符号门禁）、
  `tests/smoke_electron_sdk.cjs`（Electron SDK Node 冒烟）、`tests/smoke_electron_app.cjs`
  （真实 Electron 进程 E2E：`tests/electron_e2e` 应用 + Playwright `_electron` + 打包后的 Vue3 示例）、
  `tests/qt_preview_async_test.cpp`（Qt 预览控件异步渲染与搜索高亮定位，Qt 目标可选 `-DSC_PDF_BUILD_TESTS=ON` 构建）、
  `tests/smoke_html_export.py`（HTML 导出探测/配置/失败诊断/超时/临时文件清理，配 `tests/fake_wkhtmltopdf.cpp` 假后端），用法见 `tests/README.md`。

### 工程能力

- 内置 spdlog 适配层（`src/Logger`，仅一个 TU include spdlog，异步 + 轮转，Release 编译期裁掉低级别日志）；v3 编辑 C API 主路径与 HTML 导出（`html` tag，成功/失败/二进制来源）已埋点，v2 预览主路径尚未埋点。
- CMake 预设覆盖 Qt5/Qt6 × MinGW/MSVC 四个组合，构建后自动部署运行时 DLL、`poppler-data`、`scChatPdf.ini`，可选用 `windeployqt` 与额外安装目录同步。
- 内置日志、引擎、渲染层按职责分层，DLL 与独立 viewer 复用同一份 `scpdf_core` 静态库。

---

## 目录结构

```
PdfModule/
├─ include/
│  ├─ scChatPdfApi.h             对外唯一 C API 头（v2.0.0 冻结）
│  └─ scChatPdfEditApi.h         v3 编辑 / 无窗口视图 C API 头（随里程碑追加）
├─ src/
│  ├─ api/                       C API 实现：PdfModuleApi（v2）/ PdfModuleCore（句柄桥接）
│  │                             + PdfModuleEditApi（PdfEdit_* / PdfView_* 桥接）
│  ├─ Edit/                      v3 编辑内核：Session/PageOps/Save/Content/Annot/Font/Redact/Form/Overlay 等（M0~M7）
│  ├─ View/                      无窗口视图会话 PdfViewSession（PdfView_* 委托层）
│  ├─ ui/                        PdfPreviewWidget：预览控件（视图模式/缩放/缓存/预渲染/回调）
│  │  └─ edit/                   v3 编辑工具 overlay / 工具状态机（M6，工具 0~18 手势层）
│  ├─ Engine/                    引擎抽象 IPdfDocument + PdfEngineFactory（选择/回退/ini）
│  │  ├─ poppler/                poppler-qt5 / poppler-qt6 适配
│  │  └─ muPDF/                  MuPDF 适配
│  ├─ Render/                    异步渲染线程层 PdfRenderService/Worker/PageCache + PdfRenderLimits（已接入预览控件）
│  ├─ export/                    Html2PdfExporter（wkhtmltopdf 调用）
│  ├─ Logger/                    内置日志适配层 + 内置 spdlog 头
│  └─ PrivateExport.h            库内导出宏
├─ app/                          独立预览器 scChatPdfViewer（仅通过 C API 链接使用）
├─ tests/                        C API 冒烟、导出符号门禁、Electron SDK/E2E 回归、Qt 预览控件异步渲染测试（见 tests/README.md）
├─ sdk/electron/                 Electron SDK 源码：N-API 插件、@scpdf/pdf-core、Vue3 最小示例与说明
├─ config/scChatPdf.ini          引擎配置模板（构建时复制到产物目录，不覆盖已有配置）
├─ cmake/                        部署辅助、SDK 打包脚本、scChatPdfConfig.cmake 配置包模板
├─ docs/                         v3 方案 / 排期 / 多宿主对接文档
├─ CMakeLists.txt / CMakePresets.json
└─ 3rdparty/                     第三方依赖（不随仓库提交，说明见 3rdparty/README.md）
```

---

## 环境要求

- CMake ≥ 3.16（使用 `CMakePresets.json` 需 ≥ 3.21）
- Ninja
- Qt 5.15.2 或 Qt 6.5.3（`Core`、`Gui`、`Widgets`；Qt5 运行时另需 `Qt5Xml`）
- MinGW-w64（GCC 8.1 / 11.2，对应 Qt 自带 kit）或 Visual Studio 2019 x64（MSVC 14.29）
- 第三方引擎依赖（见下节）

---

## 第三方依赖获取

仓库**不提交** `3rdparty/` 下的二进制与源码包，仅保留 [3rdparty/README.md](3rdparty/README.md)（完整目录布局、各预设构建命令、踩坑记录）与 [3rdparty/SHA256SUMS.txt](3rdparty/SHA256SUMS.txt)（校验清单）。克隆后需自行准备依赖放到 `3rdparty/` 对应位置。

### 下载地址

| 组件 | 版本 | 来源 |
|---|---|---|
| MuPDF（MSYS2 mingw64 包，含 `libmupdf.dll` / 头 / 导入库） | 1.28.2-1 | `https://mirror.msys2.org/mingw/mingw64/mingw-w64-x86_64-libmupdf-1.28.2-1-any.pkg.tar.zst` |
| MuPDF 运行时依赖（freetype/jpeg/openjp2/harfbuzz 等） | MSYS2 仓库 | `https://mirror.msys2.org/mingw/mingw64/` |
| Poppler 源码 | 24.03.0 | `https://poppler.freedesktop.org/poppler-24.03.0.tar.xz` |
| poppler-data（中文 CMap 等运行期数据） | 0.4.12 | `https://poppler.freedesktop.org/poppler-data-0.4.12.tar.gz` |
| 编译期 C 依赖（freetype/zlib/libjpeg-turbo/openjpeg2） | MSYS2 仓库 | `https://mirror.msys2.org/mingw/mingw64/` |
| wkhtmltopdf（可选，HTML 导出用） | 0.12.6 等 | `https://wkhtmltopdf.org/downloads.html` |

### 关于 Poppler 预编译包

- Poppler 面向 Qt 5.15.2 / Qt 6.5.3 的 Windows 预编译前缀（`qt515-mingw`、`qt65-mingw`、`qt515-msvc`、`qt65-msvc`）**没有可直接使用的官方现成包**：MSYS2 的 `poppler-qt6 26.12.0` 链接的是 Qt 6.12，符号与 Qt 6.5.3 不兼容（且 24.04 起要求 C++20）。只能按 [3rdparty/README.md](3rdparty/README.md) 中的命令自编（24.03.0 源码 + 对应 Qt kit，约 149 个目标）。
- MuPDF 的 `mingw64` 前缀可直接用 MSYS2 包拼出；`msvc2019_64` 前缀是把同一份 `libmupdf.dll`（纯 C ABI）用 `dumpbin /exports` + `lib /def` 生成 `.lib` 导入库后补齐的。

### 期望的依赖目录布局

```
3rdparty/
├─ mupdf/
│  ├─ mingw64/       {bin/, include/mupdf/, lib/libmupdf.dll.a}
│  └─ msvc2019_64/   {bin/, include/mupdf/, lib/mupdf.lib}
└─ poppler/
   ├─ poppler-data-0.4.12/       运行期 CMap 数据（构建后拷到产物 share/poppler）
   ├─ deps/                      MinGW 编译 poppler 用的 C 依赖前缀
   ├─ deps-msvc/                 MSVC 编译 poppler 用的 C 依赖前缀
   ├─ qt65-mingw/                {include/poppler/qt6/, lib/, bin/}
   ├─ qt515-mingw/               {include/poppler/qt5/, lib/, bin/}
   ├─ qt65-msvc/                 {include/poppler/qt6/, lib/, bin/}
   └─ qt515-msvc/                {include/poppler/qt5/, lib/, bin/}
```

---

## 构建

预设（`CMakePresets.json`）中的 Qt / MinGW / Ninja 路径是开发机路径，克隆后请先改成自己机器上的路径；也可直接用下面的裸 CMake 命令。

### 方式一：CMake 预设（推荐，需改本机路径）

```bash
# Qt 6.5.3 + MinGW GCC 11.2（Ninja）
cmake --preset qt65-mingw
cmake --build --preset qt65-mingw-build

# Qt 5.15.2 + MinGW GCC 8.1
cmake --preset qt515-mingw
cmake --build --preset qt515-mingw-build
```

MSVC 预设需先进入 **x64 Native Tools Command Prompt for VS 2019**（或先 `call vcvars64.bat`）：

```bat
cmake --preset qt65-msvc
cmake --build --preset qt65-msvc-build

cmake --preset qt515-msvc
cmake --build --preset qt515-msvc-build
```

### 方式二：裸 CMake 命令

```bash
cmake -S . -B build/qt65-mingw -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=<Qt6.5.3 mingw_64 路径> \
  -DSC_PDF_QT_MAJOR=6 \
  -DSC_POPPLER_ROOT=${PWD}/3rdparty/poppler/qt65-mingw \
  -DSC_PDF_MUPDF_ROOT=${PWD}/3rdparty/mupdf/mingw64

cmake --build build/qt65-mingw
```

MSVC：`-DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -DSC_POPPLER_ROOT=.../poppler/qt65-msvc -DSC_PDF_MUPDF_ROOT=.../mupdf/msvc2019_64`，Qt6 头强制要求 `/Zc:__cplusplus`（本工程已加），必要时加 `-DSC_PDF_STRICT_CONFORMANCE=ON` 追加 `/permissive-`。

### 常用 CMake 选项

| 选项 | 默认 | 说明 |
|---|---|---|
| `SC_PDF_QT_MAJOR` | `AUTO` | Qt 主版本：`AUTO` / `5` / `6` |
| `SC_POPPLER_ROOT` | 空 | poppler-qt 安装前缀（含 `include/ lib/ bin/`），回退引擎 |
| `SC_PDF_MUPDF_ROOT` | 空 | MuPDF 安装前缀；找不到时跳过 MuPDF 引擎 |
| `SC_PDF_OUTPUT_DIR` | `build/.../bin` | DLL / exe 输出目录 |
| `SC_PDF_INSTALL_TO` | 空 | 构建后额外把产物部署到该目录（如宿主程序目录） |
| `SC_PDF_WKHTMLTOPDF` | 空 | wkhtmltopdf 可执行文件路径，随构建拷到产物目录 |
| `SC_PDF_BUILD_DLL` | `ON` | 构建 C API 动态库 `scChatPdf` |
| `SC_PDF_BUILD_VIEWER` | `ON` | 构建独立预览器 `scChatPdfViewer` |
| `SC_PDF_DEPLOY_QT` | `OFF` | 对 viewer 执行 `windeployqt` |
| `SC_PDF_ENABLE_LOGGER` | `ON` | 编入内置 Logger（spdlog） |
| `SC_PDF_RELEASE_LOG_MIN_LEVEL` | `2` | Release 编译期日志下限（2 = Info 及以上） |
| `SC_PDF_COPY_POPPLER_RUNTIME` | `ON` | 构建后同步 poppler 及其依赖 DLL 到产物目录 |
| `SC_PDF_COPY_MUPDF_RUNTIME` | `ON` | 构建后同步 MuPDF 及其依赖 DLL 到产物目录 |
| `SC_PDF_COPY_POPPLER_DATA` | `ON` | 构建后同步 poppler-data 到产物 `share/poppler` |
| `SC_PDF_BUILD_SDK` | `ON` | 构建后生成完整 SDK 目录（头/导入库/DLL/运行时/配置包） |
| `SC_PDF_SDK_DIR` | `dist/scChatPdf-sdk-<qt>-<toolchain>` | Qt SDK 输出目录（可指向仓库外） |
| `SC_PDF_BUILD_ELECTRON_ADDON` | `OFF` | 构建 Electron N-API 插件并打包 Electron SDK（需 MSVC + Qt6 + Node 头/库） |
| `SC_PDF_NODE_INCLUDE_DIR` / `SC_PDF_NODE_LIB` | 自动探测 node-gyp 缓存 | N-API 编译所需 Node 头目录与 `node.lib` |
| `SC_PDF_ELECTRON_SDK_DIR` | `dist/scpdf-sdk-electron-win-x64` | Electron SDK 输出目录 |
| `SC_PDF_LTO` | `OFF` | Release 启用 LTO |
| `SC_PDF_POPPLER_REQUIRED` | `ON` | 找不到 poppler-qt 时中止配置 |

---

## 产物与部署

构建产物位于 `build/<preset>/bin/`（如 `qt65` 对应 Qt 6.5）：

| 产物 | 说明 |
|---|---|
| `scChatPdf_qt65.dll`（或 `_qt515`） | 对外 C API 动态库 |
| `libscChatPdf_qt65.dll.a` / `scChatPdf_qt65.lib` | 导入库（MinGW / MSVC，**不可混用**） |
| `scChatPdfViewer_qt65.exe` | 独立预览器（验证用） |
| `scChatPdf.ini` | 引擎配置（首次生成，已有不覆盖） |
| `libmupdf.dll` 等 18 个 MuPDF 运行时 DLL | 含 freetype/jpeg/openjp2/harfbuzz 等传递依赖 |
| `libpoppler-135.dll`、`libpoppler-qt6-3.dll`（Qt5 为 `libpoppler-qt5-1.dll`）、`libz-1.dll` | Poppler 运行时（MSVC 版为 `poppler.dll` / `poppler-qtX.dll`） |
| `share/poppler/` | poppler-data（中文等 CJK 文本正常渲染依赖） |
| `wkhtmltopdf.exe`（可选） | 放在宿主 exe 同目录（或其 `bin/`、`tools/`、`wkhtmltopdf/bin/`）即可被导出模块找到，也可用 `SCPDF_WKHTMLTOPDF` / `scChatPdf.ini [HtmlExport] wkPath` / `PdfExportOptions.wkPath` 指定 |

集成到宿主时，优先直接使用构建生成的 SDK 目录（`dist/` 不入库，可整体拷贝到宿主 `third_party/`）：

- **Qt SDK**：`dist/scChatPdf-sdk-qt65-mingw/`、`dist/scChatPdf-sdk-qt65-msvc/`（以及对应的 `qt515-*`），
  含 `include/ lib/ bin/ share/poppler/ scChatPdf.ini scChatPdfConfig.cmake`。宿主可用
  `find_package(scChatPdf CONFIG REQUIRED)` + `target_link_libraries(app PRIVATE scChatPdf::scChatPdf)`，
  或手工拷 `include/scChatPdfApi.h`、导入库、DLL、运行时 DLL、`share/`、`scChatPdf.ini`（也可设置 `SC_PDF_INSTALL_TO=<宿主目录>` 自动同步产物）。
- **Electron SDK（雏形）**：`dist/scpdf-sdk-electron-win-x64/`，含 `addon/scpdf_addon.node`、`js/@scpdf/pdf-core`（JS + `.d.ts`）与
  Vue3 示例；基于 `qt65-msvc` + `SC_PDF_BUILD_ELECTRON_ADDON=ON` 生成，说明见 [sdk/electron/README.md](sdk/electron/README.md)。
  2027-01-01 起 N-API/JS 层已补齐 M4 查找/标注与 M5 文本框/图片/水印/字体/展平全部接口；2027-01-02 随 M7 补齐脱敏/改字/优化/密码/就地改字（`tests/smoke_electron_sdk.cjs` 115 项通过），并以 `tests/smoke_electron_app.cjs` 做真实 Electron 进程 + Vue3 示例自动化回归（39 项通过）。

> 依赖细节：host 程序必须已有 Qt `QApplication` 与 Qt 事件循环；`PdfModule_Preview_Attach` 的 `hostWid` 必须是 **Qt 控件**的 `winId()`（内部通过 `QWidget::find` 定位宿主窗口）。无窗口的 `PdfView_*` / `PdfEdit_*` 不需要 Qt 应用对象。

---

## 快速开始（C API）

```c
#include "scChatPdfApi.h"
#include <stdio.h>

static void onPageChanged(int currentPage, void *userData)
{
    // 注意：回调内不要同步调用 Attach / Detach / Destroy（避免滚动条信号重入）
    printf("page -> %d\n", currentPage);
}

void demo(void *hostWidget)  // hostWidget: 宿主 Qt 控件指针
{
    PdfHandle h = PdfModule_Create();

    // 1) 挂载到宿主控件（宿主需为 Qt 控件）
    PdfModule_Preview_Attach(h, (PdfWinformId)(uintptr_t)hostWidget);

    // 2) 引擎与视图配置（Attach 之后设置）
    PdfModule_Preview_SetEngine(h, 0);        // 0 Auto / 1 Poppler / 2 MuPDF
    PdfModule_Preview_SetViewMode(h, 1);      // 1 = 纵向连续滚动
    PdfModule_Preview_SetFitMode(h, 1);       // 1 = 适应宽度
    PdfModule_Preview_SetCanvasColor(h, 0x2B2B2B);
    PdfModule_Preview_SetPageChangedCallback(h, onPageChanged, NULL);

    // 3) 加载 PDF
    char err[PDF_ERROR_BUF_LEN] = {0};
    if (PdfModule_Preview_Load(h, "F:/docs/demo.pdf", err, PDF_ERROR_BUF_LEN) != 0) {
        fprintf(stderr, "load failed: %s\n", err);   // err 为 UTF-8
        PdfModule_Preview_Detach(h);
        PdfModule_Destroy(h);
        return;
    }

    int total = PdfModule_Preview_GetPageCount(h);
    PdfModule_Preview_ScrollToPage(h, total > 1 ? 1 : 0);

    // ... 运行期间可继续 ZoomIn/Out、SetZoomPercent、SetFitMode、SearchText 等

    PdfModule_Preview_Detach(h);
    PdfModule_Destroy(h);
}
```

### API 速览（详见 `include/scChatPdfApi.h`）

| 分类 | 接口 |
|---|---|
| 生命周期 | `PdfModule_Create` / `PdfModule_Destroy` |
| HTML 导出 | `PdfModule_ExportHtmlToPdf(h, html, outPath, conf, errMsg, errBufLen)`，`PdfExportConf{pageSizeW/H, margin*Mm, jsDelayMs, landscape}`；v3.0 后追加 `PdfModule_ExportHtmlToPdfEx(..., const PdfExportOptions* opt, ...)`（`wkPath/timeoutMs/dpi/zoom/flags/extraArgs`，见 `scChatPdfEditApi.h` 与 [docs/HTML_EXPORT.md](docs/HTML_EXPORT.md)） |
| 预览挂载 | `PdfModule_Preview_Attach(hostWid)` / `PdfModule_Preview_Detach` / `PdfModule_Preview_Load` |
| 翻页/缩放 | `PrevPage` / `NextPage` / `SetPage` / `ZoomIn` / `ZoomOut` / `GetPageCount` / `GetCurrentPage` |
| 搜索 | `PdfModule_Preview_SearchText`（命中高亮并定位到首个命中，返回是否命中）；v3.0 后追加 `Preview_SearchHighlight`（返回命中数）/ `SearchGetHitCount` / `SearchGetCurrentHit` / `SearchPrev` / `SearchNext` / `SearchClear` |
| 引擎 | `PdfModule_Preview_SetEngine(0/1/2)` / `PdfModule_Preview_GetEngineName` |
| v2 视图 | `SetViewMode` / `GetViewMode` / `SetZoomPercent` / `GetZoomPercent` / `SetFitMode` / `ScrollToPage` / `SetPageChangedCallback` / `SetCanvasColor` |

约定：
- 字符串参数/返回值均为 UTF-8；错误信息写入 `errMsg`（不足 `PDF_ERROR_BUF_LEN` 时保证 `\0` 结尾）。
- 返回 `0` 成功、`-1` 失败；所有接口在 `h == NULL` 或预览未挂载时安全返回。
- v2 视图/滚动/回调接口需在 `Attach` 之后调用；`SetEngine` 对下一次 `Load` 生效。

---

## 引擎配置 `scChatPdf.ini`

放在宿主 exe 同目录（缺失时按 `auto` 处理）：

```ini
[Engine]
; auto     默认，优先 MuPDF，打开失败自动回退 Poppler
; poppler  强制 Poppler
; mupdf    强制 MuPDF
type=auto
```

- 改动在下一次 `PdfModule_Preview_Load` 生效，无需重启。
- 上层显式调用 `PdfModule_Preview_SetEngine(1/2)` 时以接口设置为准，不读 ini。
- 配成某引擎但当前库未编入该引擎 DLL 时自动回退到可用引擎。

---

## 已知限制与路线图

**已知限制**

- 预览控件已接入 `src/Render/` 异步渲染：后台线程独立打开同一来源文档（路径或内存流）并按队列渲染页图，UI 线程首帧返回占位并在 `pageReady` 后贴图；翻页/缩放/换文档会取消过期请求（排队中的旧请求直接跳过，整页单带渲染中的请求完成后丢弃）。编辑态 `PdfEdit_BindPreview` 的工作副本渲染器仍按原语义在主线程同步渲染（会话非线程安全），`refreshDirtyPages` 同时失效控件缓存与后台服务页缓存；退出编辑态后自动回到异步渲染。`PdfRenderLimits`（10%~800% 缩放、8192px 单边、64M 像素）已在控件与后台渲染生效。
- 文本搜索：`PdfModule_Preview_SearchText` 保持 v2 返回语义（是否命中），同时把全部命中以半透明黄色高亮绘出并自动滚动定位到首个命中；高亮用 `PdfModule_Preview_SearchHighlight` 返回命中数并定位首个命中，`SearchGetHitCount`/`SearchGetCurrentHit` 查询状态，`SearchNext`/`SearchPrev` 循环切换并跨页滚动居中，`SearchClear` 清除高亮（换文档/重载/进入或退出编辑/脏页刷新也会自动清空）。高亮坐标按显示页归一化（处理 Poppler 未旋转坐标与 /Rotate、CropBox），当前命中以橙框强调。
- 内置 Logger 已编入库，但预览/导出主路径尚未埋点。
- HTML 导出仍依赖外部 `wkhtmltopdf`（不随仓库分发，需自行下载放置）：已做探测顺序/错误引导/参数扩展/临时目录清理/输出校验与原子替换（详见 [docs/HTML_EXPORT.md](docs/HTML_EXPORT.md)），超时等待覆盖 `jsDelayMs`（`3000ms + jsDelayMs + 7000ms`，可用 `timeoutMs >= 1000` 覆盖）且超时/异常退出会 `kill` 子进程；替换后端（WebEngine/Chromium/QTextDocument）评估结论为暂保留 wkhtmltopdf，接口已留扩展位。
- v3 进度：M0~M7 已全部落地并随 `v3.0` 冻结（含脱敏、覆盖改字、优化、密码、快照字节预算、长任务进度取消/BUSY 保护与就地改字）；`v3.0` 之后按“只追加符号”追加 6 个预览搜索接口，`check_exports.py` 对当前头文件全量命中（共 **108** 导出 = v2 24 + v3 78 + 追加 6），冒烟脚本 `smoke_v3_m2/m4/m5/m6/m7.py` 与 `smoke_electron_sdk.cjs` 见 `tests/README.md`。仍存边界：脱敏深层过滤为词法级扫描（深度上限 12、单流访问 64、任务 4096），Pattern 超 512 平铺单元或 1024 预像矩形时退化为整单元脱敏，Type3 仅按单字节编码（`/Differences`）映射字符码且无 `/Differences` 时保守跳过；`FlattenAnnotations` 仅对矢量外观与文字保真，栅格回退（`flags=1`）受 8192px 单边 / 64M 总像素限制；`Optimize` 后工作副本为明文（原加密文档需 `SetPasswords` 或 `encryptMode=2/1`）。
- Electron SDK：N-API 插件已暴露 M0~M7 全量接口（含 M7 脱敏/改字/优化/密码），但仍为同步调用（JS 方法为 Promise 形态、底层同步，须放 `utilityProcess`）；Vue3 示例未做真实 Electron 自动化回归；N-API 异步化/取消/进度桥列为 `v3.0` 之后后续项。
- 第三方依赖（MuPDF/Poppler 预编译前缀）不随仓库提交，需按 `3rdparty/README.md` 获取或自编。

**性能关注点**

- 大页面/高缩放的渲染耗时与内存：页位图按 `缩放 × devicePixelRatio` 在后台线程渲染，控件 LRU 上限 8 页 / 96MB（`kMaxCachedPages` / `kMaxCacheBytes`），后台服务内部缓存上限 48MB（`kServiceCacheBytes`）；渲染尺寸按 `PdfRenderLimits.h` 限幅（10%~800%、8192px 单边、64M 像素），避免 UI 线程被整页光栅化阻塞。
- 连续模式快速滚动：通过滚动停止防抖预渲染相邻页，避免频繁同步渲染卡顿。
- 窗口缩放/适应模式：80ms 防抖后重算缩放，避免拖动窗口时反复重排与重绘。
- 日志为异步 + `overrun_oldest`，UI 线程不等待落盘；Release 默认编译期裁掉 Trace/Debug。

**后续迭代方向**

1. 可选增强：页码缩略图/大纲，以及搜索大小写敏感/整词等选项。
2. 日志埋点补齐 v2 预览主路径，并补充日志配置（级别/目录/轮转）开关。

---

## 相关文档

- [docs/EDIT_V3_PLAN.md](docs/EDIT_V3_PLAN.md)：v3 编辑功能设计方案（C API v3、架构、模块拆分、迭代路线与验收矩阵；v2 基线已冻结为 tag `v1.0.0`）。
- [docs/EDIT_V3_SCHEDULE.md](docs/EDIT_V3_SCHEDULE.md)：v3 开发排期（M0~M7 里程碑、任务拆分、并行轨道、验收门禁与风险缓冲）。
- [docs/HOST_INTEGRATION.md](docs/HOST_INTEGRATION.md)：多技术栈宿主对接方案（Qt 嵌入式预览 / Electron + Vue3 Headless API + N-API/sidecar 桥接、SDK 布局与风险）。
- [docs/HTML_EXPORT.md](docs/HTML_EXPORT.md)：HTML 导出依赖治理（wkhtmltopdf 探测顺序、配置项、错误诊断、临时文件与原子替换、替换/并行方案评估）。
- [sdk/electron/README.md](sdk/electron/README.md)：Electron SDK 目录结构、构建打包、独立宿主接入、线程模型与 API 约定。
- [tests/README.md](tests/README.md)：C API 冒烟、导出符号门禁与 Electron SDK 冒烟脚本用法。
- [3rdparty/README.md](3rdparty/README.md)：第三方依赖目录布局、下载来源、各工具链自编 Poppler/MuPDF 的完整命令与坑点记录。
- [3rdparty/SHA256SUMS.txt](3rdparty/SHA256SUMS.txt)：依赖包与产物校验值。
