# scpdf Electron SDK（Windows x64，v1.1.0 / M3 原型）

`dist/scpdf-sdk-electron-win-x64/` 是基于 `qt65-msvc` 构建产物打包的 Electron 宿主 SDK：
通过 N-API 原生插件把 scChatPdf 的 v3 Headless/Edit C API（`PdfView_*` / `PdfEdit_*`）暴露给 Node/Electron，
并在 `js/` 下提供 `@scpdf/pdf-core` 封装与 Vue3 最小示例。新项目只需拷贝整个 SDK 目录到自己的
`third_party/`（或引用固定路径），**不需要也不应该引用 PdfModule 源码**。

## 目录结构

```
scpdf-sdk-electron-win-x64/
├─ include/                        scChatPdfApi.h / scChatPdfEditApi.h（自行封装 C 调用时用）
├─ lib/                            scChatPdf_qt65.lib
├─ bin/                            scChatPdf_qt65.dll + Qt6/MuPDF/Poppler 运行时 DLL
│  ├─ share/poppler/               poppler-data（中文 CMap）
│  └─ scChatPdf.ini                [Engine] type=auto（MuPDF 优先）
├─ addon/scpdf_addon.node          原始 N-API 插件（NAPI_VERSION 8，同步调用）
├─ js/                             @scpdf/pdf-core 本地包
│  ├─ index.js / index.d.ts
│  └─ examples/vue3-viewer/        Vue3 + Canvas 最小可运行示例（utilityProcess）
├─ scChatPdfConfig.cmake           可选：C/C++ SDK 的 CMake imported target 配置
└─ scChatPdfConfigVersion.cmake
```

## 构建与打包

在仓库根目录（`F:\CODE\C++_code\PdfModule`），需要 VS 2019 x64 环境（`vcvars64.bat`）、Qt 6.5.3 msvc2019_64、
以及 Node 头文件/导入库（自动探测 `%LOCALAPPDATA%\node-gyp\Cache\<ver>\include\node` 与 `x64\node.lib`）：

```bat
call "E:\IDE_FOR_ALL\visual studio 2019 professional\VC\Auxiliary\Build\vcvars64.bat"
set CMAKE="F:\Apps\QT\Tools\CMake_64\bin\cmake.exe"
%CMAKE% -S . -B build\qt65-msvc -DSC_PDF_BUILD_SDK=ON -DSC_PDF_BUILD_ELECTRON_ADDON=ON
%CMAKE% --build build\qt65-msvc --target scpdf_addon
```

输出目录默认 `${PROJECT_SOURCE_DIR}/dist/scpdf-sdk-electron-win-x64`，可用 `-DSC_PDF_ELECTRON_SDK_DIR=<路径>` 覆盖；
Node 头/库路径可用 `-DSC_PDF_NODE_INCLUDE_DIR=<include/node>`、`-DSC_PDF_NODE_LIB=<node.lib>` 显式指定。

## 宿主项目接入（独立仓库）

推荐在 Electron 的 **`utilityProcess`** 或 `worker_threads` 中加载（参考 `js/examples/vue3-viewer/worker.cjs`）：

```js
// worker.cjs（utilityProcess 子进程）
const pdf = require('<sdk>/js'); // 或把 js/ 作为本地依赖安装后的包名 @scpdf/pdf-core

const view = await pdf.openView('D:/docs/demo.pdf', '', 0); // engine: 0 Auto / 2 MuPDF / 1 Poppler
const info = await view.pageInfo(0);                        // page 0-based
const img = await view.renderPage(0, info.widthPt, info.heightPt, 3);
// img = { width, height, stride, format: 0, data: Buffer(RGBA8888) }
view.close();

const edit = await pdf.openEdit('D:/docs/demo.pdf');
await edit.rotatePage(0, 90);           // 绝对角度 0/90/180/270
await edit.deletePages([2]);            // 0-based 页数组
await edit.insertBlankPage(1, 200, 300);
await edit.beginBatch('批量');
await edit.movePage(0, 1);
await edit.endBatch();
await edit.undo();
await edit.save('D:/docs/out.pdf', { makeBackup: 1 });
edit.close();
```

- 加载路径解析：`index.js` 按 `SCPDF_ADDON_PATH` → `<sdk>/addon/scpdf_addon.node` → `js/` 同目录寻找插件；
  并自动把 `SCPDF_BIN_DIR`、`<sdk>/bin`、插件所在目录加入 `process.env.PATH`（也可在宿主启动前自行设置）。
- 渲染结果 `ImageView.data` 是紧凑 RGBA8888 Buffer（`stride = width * 4`，与 Canvas `ImageData` 字节序一致），
  在 renderer 侧 `new ImageData(new Uint8ClampedArray(img.data), img.width, img.height)` → `ctx.putImageData`。
- 生命周期与线程约定：每个句柄只在**同一个线程/worker**内创建与使用，避免多线程并发调用；
  `PdfView/PdfEdit` 的 `close()` 幂等，`PdfEdit` 未保存的修改在 `close()` 时丢弃。

## 线程模型（M3 原型限制）

- 当前插件是**原始 N-API 同步实现**；JS 方法虽声明为 `async` 返回 Promise，但底层在调用线程同步执行。
  在 Electron 主进程/渲染进程直接调用大文件渲染或保存会卡住事件循环，因此必须放进 `utilityProcess`（示例已如此），
  再把结果经 `MessagePort`/`ipcRenderer` 传回界面。
- 长任务异步化（`napi_async_work` / 取消 / 进度）、TS 文档完善、N-API 与 Electron 版本矩阵打包属于 M7 的最终版工作；
  M3 只验证 `Addon → scChatPdf_qt65.dll` 的加载、渲染与页面级编辑链路。

## 页面索引、坐标与渲染约定

- **页码**：JS API 与插件统一 **0-based**（`PdfView_*` C API 的 1-based 只在插件内部换算）。
- **坐标**：页面显示坐标 pt、左上原点，已含 `/Rotate` 与 CropBox；`PdfView.findText()` 返回的 `hits[].page` 为 0-based，`quads` 为显示坐标。
- **渲染尺寸**：`renderPage(page, widthPx, heightPx, flags)` 的 `widthPx/heightPx` 为目标像素尺寸，由宿主按缩放 × devicePixelRatio 算好传入。
  `flags` 默认 `3`（bit0 含注释、bit1 抗锯齿）。
- **`PdfEdit.renderPage` 的原型实现**：通过 `exportBuffer({encryptMode:1, makeBackup:0})` 导出当前内存工作副本 →
  `openViewFromMemory` → `viewRenderPage` → 关闭临时视图，不落盘；C API 的 `PdfEdit_RenderPage` 仍是桩（M6 落地直接工作副本渲染）。

## API 与错误码

- `@scpdf/pdf-core` 导出：`CODE`、`ScPdfError`、`PdfView`、`PdfEdit`、`openView`、`openViewFromMemory`、`openEdit`、`openEditFromMemory`；
  方法签名见 `js/index.d.ts`。
- 所有原生失败统一抛 `ScPdfError`，`error.code` 为 `PDF_EDIT_ERR_*` 负值：
  `INVALID_ARG=-1`、`NOT_OPEN=-2`、`PASSWORD=-3`、`BAD_PASSWORD=-4`、`PERMISSION=-5`、`UNSUPPORTED=-6`、
  `IO=-7`、`CORRUPT=-8`、`CANCELLED=-9`、`OOM=-10`、`STATE=-11`、`BUSY=-12`、`INTERNAL=-13`。
- 已知限制（与 C API 一致）：`PdfEdit_SetPasswords` 尚未实现；`maxSnapshotBytes` 参数未启用；N-API 插件目前只覆盖 M3 页面/撤销保存、v2 预览查找和 M6 表单/RenderPage/exportBuffer；M4 编辑侧 `FindText/GetTextQuadsInRects/Add*` 标注与 M5 `AddTextBox/AddImage/AddWatermark/FlattenAnnotations/ResolveTextFont` 尚未暴露原生/JS 方法（需在 M7 最终版补齐）。

## Vue3 最小示例

位置：`js/examples/vue3-viewer/`，依赖 Node.js 18+ 与 npm（`npm install` 会安装 Electron 30），需要本 SDK 目录完整
（`addon/` 与 `bin/` 位于示例的 `../../..`）。启动：

```powershell
cd <sdk>\js\examples\vue3-viewer
npm install
npm start
```

示例主进程只做窗口/IPC，`worker.cjs` 在 `utilityProcess` 中调用 SDK，`renderer/app.js` 把 RGBA Buffer 画到 `<canvas>`，
演示打开/翻页/旋转/删页/插空白页/撤销/重做/另存为。尚未在真实 Electron 中做自动化回归（M3 以 `node tests/smoke_electron_sdk.cjs`
验证同一 N-API 插件的加载与全链路）。
