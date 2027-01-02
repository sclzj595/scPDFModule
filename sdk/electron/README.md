# scpdf Electron SDK（Windows x64，v1.3.0 / v3.0 M0~M7 已冻结）

`dist/scpdf-sdk-electron-win-x64/` 是基于 `qt65-msvc` 构建产物打包的 Electron 宿主 SDK：
通过 N-API 原生插件把 scChatPdf 的 v3 Headless/Edit C API（`PdfView_*` / `PdfEdit_*`）暴露给 Node/Electron，
并在 `js/` 下提供 `@scpdf/pdf-core` 封装与 Vue3 最小示例。新项目只需拷贝整个 SDK 目录到自己的
`third_party/`（或引用固定路径），**不需要也不应该引用 PdfModule 源码**。

> 2027-01-01 补齐：N-API 插件与 `@scpdf/pdf-core` 已暴露 **M4 查找/文本几何/标注** 与 **M5 文本框/图片/水印/展平/字体解析** 全部接口
> （此前仅暴露到 M6 的 `editRenderPage/editListFormFields/editSetFormFieldValue/editFlattenForm`）。
> 2027-01-02 M7 补齐：新增 `editRedactRects/editRedactQuads/editRedactSearchText/editReplaceText/editOptimize/editSetPasswords`
> 6 个 N-API 方法及对应 JS/TS 声明（`RedactOptions`/`OptimizeOptions`）。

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
注意：`js/` 与 `README.md` 由 `scpdf_addon` 的 POST_BUILD 拷贝进 SDK 目录，**只改 JS 不会触发重新打包**，
需重编 `scpdf_addon`（或 touch `sdk/electron/addon/scpdf_addon.cpp`）后才会同步到 `dist/`。

## 宿主项目接入（独立仓库）

推荐在 Electron 的 **`utilityProcess`** 或 `worker_threads` 中加载（参考 `js/examples/vue3-viewer/worker.cjs`）：

1. 把整个 `scpdf-sdk-electron-win-x64/` 拷贝到宿主项目（如 `third_party/scpdf-sdk/`），随应用打包进 `resources/`；
   或在宿主 `package.json` 里用 `file:` 依赖指向 SDK 的 `js/` 目录（包名 `@scpdf/pdf-core`）。
2. 主进程 `utilityProcess.fork(path.join(__dirname, 'pdf-worker.cjs'))`，把 `SCPDF_BIN_DIR` 指向
   `<sdk>/bin`（未设置时 `index.js` 也会自动把 `<sdk>/bin` 加进 `PATH`，前提是 `js/` 与 `bin/` 保持 SDK 内的相对位置）。
3. renderer 只通过 `MessagePort`/`ipcRenderer` 收发：**发页面操作指令、收 RGBA Buffer / 命中列表 / 注解列表**；
   不在主进程和 renderer 直接 require 插件做重活。
4. 坐标换算在前端：`ImageView` 像素 → 页面 pt 用 `pageInfo.widthPt/heightPt` 比例；所有 JS API 的 `page` 都是 **0-based**，
   坐标都是**页面显示坐标 pt（左上原点，已含 /Rotate 与 CropBox）**，可直接与 `findText` 返回的 quads 互转。

```js
// pdf-worker.cjs（utilityProcess 子进程；简化版，实际项目按需拆分多会话）
const { parentPort } = require('electron');
const pdf = require('<sdk>/js'); // 或 @scpdf/pdf-core

parentPort.on('message', async (msg) => {
  try {
    if (msg.type === 'render') {
      const view = await pdf.openView(msg.path, '', 0);       // 0 Auto / 2 MuPDF / 1 Poppler
      const info = await view.pageInfo(msg.page);
      const img = await view.renderPage(msg.page, Math.round(info.widthPt * msg.scale), Math.round(info.heightPt * msg.scale), 3);
      view.close();
      parentPort.postMessage({ id: msg.id, img }, [img.data.buffer]); // RGBA Buffer 可直接 transfer
    }
    // ... 编辑类指令见下方 M4/M5 用法
  } catch (e) {
    parentPort.postMessage({ id: msg.id, error: { code: e.code, message: e.message } });
  }
});
```

编辑会话的典型节奏：`openEdit` → `renderPage` 预览 → 用户手势产生 **pt 坐标** → 调 `findText/addTextMarkup/addTextBox/...`
→ 重新 `renderPage` 该页（工作副本直出，不落盘）→ `save` 或 `exportBuffer` → `close`。
每一步都可 `undo/redo`；也可 `beginBatch('批注') … endBatch()` 把多次操作合成一步撤销。

## M4/M5 能力与用法（2027-01-01 补齐）

`PdfEdit` 新增方法（`PdfView` 新增 `getTextQuadsInRects(page, rects?)`）：

```js
// —— M4：查找 / 文本几何 / 标注 ——
const hits = await edit.findText('合同', -1, false);        // page=-1 全部页；hits[].page 0-based；quads 为显示坐标
await edit.addTextMarkup(hits[0].page, hits[0].quads, 0);   // 0 高亮 1 下划线 2 删除线 3 波浪线（也可用 pdf.MARKUP.*）

const quads = await edit.getTextQuadsInRects(0, [{ x: 40, y: 60, w: 300, h: 40 }]); // rects 省略/null = 整页
await edit.addTextMarkup(0, quads, pdf.MARKUP.UNDERLINE, { color: { r: 255, g: 0, b: 0 }, opacity: 0.8 });
await edit.addTextAnnot(0, { x: 40, y: 120 }, '中文便签');           // 便签
await edit.addFreeText(0, { x: 60, y: 180, w: 200, h: 50 }, '中文 FreeText 123', { fontSizePt: 14, color: 0xff0000 });
await edit.addInk(0, [{ x: 100, y: 320 }, { x: 140, y: 290 }], null, { strokeWidthPt: 2 }); // 单笔画
await edit.addInk(0, [                                             // 多笔画：二维点数组自动拍平 + 生成 strokeStarts
  [{ x: 100, y: 360 }, { x: 180, y: 380 }],
  [{ x: 120, y: 390 }, { x: 240, y: 350 }],
]);
await edit.addShape(0, pdf.SHAPE.RECT, { x: 100, y: 420, w: 160, h: 60 }, { strokeWidthPt: 2 }); // 0 线 1 箭头 2 矩形 3 椭圆
const annots = await edit.listAnnotations(0);                      // [{ page, annotType, rect, content }]
await edit.deleteAnnotation(0, annots.length - 1);                 // 按 listAnnotations(page) 的下标删

// —— M5：文本框 / 图片 / 水印 / 字体 / 展平 ——
const fm = await edit.resolveTextFont(0, '', '你好');              // ''=内置：status=5；'@document' 沿原文；'@name:xxx'；字体文件路径
await edit.addTextBox(0, { x: 40, y: 200, w: 260, h: 60 }, 'M5文本框中文 Hello', {
  fontPath: fm.token, fontSizePt: 14, color: { r: 0, g: 0, b: 0 }, alignment: 0, lineHeight: 1.2,
  autoWrap: true, opacity: 1.0, backgroundRgb: 0xffffcc,
});
await edit.addImage(0, { x: 200, y: 60, w: 60, h: 60 }, 'D:/docs/logo.png', 0.8, true); // opacity<=0 用默认 1.0
await edit.addWatermark({ text: '内部资料', opacity: 0.25, rotationDeg: -30 });          // pages 省略 = 全部页
await edit.addWatermark({ imgPath: 'D:/docs/logo.png', tile: true, scale: 0.2 }, [0]);  // 指定 0-based 页
await edit.flattenAnnotations([0], 0);   // POC：整页栅格化后清注解；含表单控件的页抛 INVALID_ARG（先 flattenForm）
```

要点：

- **样式对象**：`AnnotStyle` / `TextStyle` / `WatermarkStyle` 的字段与 C 头同名（`fontSizePt`、`strokeWidthPt`、`opacity`、`rotationDeg`、
  `alignment`、`lineHeight`、`autoWrap`、`backgroundRgb`、`fontPath`、`bold`、`color`…）；`color` 支持 `0xRRGGBB` 或 `{ r, g, b, a? }`，
  `a` 缺省 255，`a: 0` 按 C 语义视为"未指定"用默认色。省略字段走 C API 预设默认（高亮 opacity 0.5、水印 0.3、水印旋转 -45 等）。
- **字体令牌**：`resolveTextFont()` 返回的 `token`（`@resolved:<n>`）在当前文档版本内有效；`undo/redo` 后需重新解析。
  `fontPath: '@document'` 表示"沿用该页原文字体"，缺字会整段回退并给出提示。
- **错误码**：统一抛 `ScPdfError`，`e.code` 为 `PDF_EDIT_ERR_*` 负值；参数越界/样式非法为 `INVALID_ARG(-1)`，图片文件不存在为 `IO(-7)`。
- **枚举常量**：`pdf.ANNOT_TYPE`（TEXT=0/FREETEXT=2/LINE=3/SQUARE=4/CIRCLE=5/HIGHLIGHT=8/UNDERLINE=9/SQUIGGLY=10/STRIKEOUT=11/INK=15…）、
  `pdf.SHAPE`（LINE/ARROW/RECT/ELLIPSE）、`pdf.MARKUP`（HIGHLIGHT/UNDERLINE/STRIKEOUT/SQUIGGLY）。
- **`@scpdf/pdf-core` 导出**：`CODE`、`ANNOT_TYPE`、`SHAPE`、`MARKUP`、`ScPdfError`、`PdfView`、`PdfEdit`、
  `openView`、`openViewFromMemory`、`openEdit`、`openEditFromMemory`；方法签名见 `js/index.d.ts`。

## M7 能力与用法（2027-01-02 补齐）

```js
// —— M7：脱敏 / 覆盖改字 / 优化 / 密码 ——
await edit.redactRects(0, [{ x: 40, y: 60, w: 200, h: 24 }], { fillRgb: 0x000000, fill: true, removeMetadata: false });
const hits = await edit.findText('机密', -1, false);
await edit.redactQuads(hits[0].page, hits[0].quads);          // 直接接 FindText 的 quads（{ul,ur,ll,lr}）
await edit.redactSearchText('身份证号', -1, { fill: false });   // page=-1 全部页；fill:false 透明删除
await edit.replaceText(0, '旧价', '新价', { fontSizePt: 14, color: { r: 0, g: 0, b: 0 } }); // 不重排；newText='' 等价删除
await edit.optimize({ maxImageDpi: 150, jpegQuality: 75, removeMetadata: true });          // 一步 Undo；同参数重复为 no-op
await edit.setPasswords('userpw', 'ownerpw', 3900);           // 后续 save()/exportBuffer() 的 KEEP 沿用；owner 不能为空
```

要点：

- **脱敏语义**：真实删除与矩形/quad 相交的文本、矢量与图片（不是只画黑块），`fill=true` 按 `fillRgb` 填色块、`fill=false` 透明删除；
  `removeMetadata=true` 清 `/Info` 与 XMP。整次调用合并为 1 步 Undo；任何坐标都是页面显示坐标 pt（含 `/Rotate` 与 CropBox）。
- **`replaceText`**：`newText` 单行绘制在原命中 bbox 内，超宽先按比例缩字号（下限原字号 50%），仍超宽则裁剪；
  `style.fontPath` 留空默认 `@document`（原文字体优先）。0 命中时 OK 且不压 Undo/不改 `isModified`。
- **`optimize`**：`maxImageDpi` 0~2400、`jpegQuality` 0~100，越界抛 `INVALID_ARG`；只对原本有损的彩色/灰度图重编码 JPEG，无损图保持 Flate；
  产物为 `garbage=3` 全量重写且工作副本明文重开（原加密文档需先 `setPasswords` 或 `save` 用 `encryptMode: 1/2`）。
- **`setPasswords`**：独立生效（不改当前工作副本、不压 Undo、不影响 `isModified`）；`save(path, {})`（`encryptMode: 0` KEEP）按此设置输出 AES-256；
  `save(..., { encryptMode: 1 })` 输出明文并清除记录；`save(..., { encryptMode: 2 })` 以该次选项覆盖。
- **同步调用**：6 个新方法同样是同步 N-API（与其它方法一致），请放在 utilityProcess 中调用；进度/取消回调在该层尚未暴露。

## 线程模型（M3 原型限制）

- 当前插件是**原始 N-API 同步实现**；JS 方法虽声明为 `async` 返回 Promise，但底层在调用线程同步执行。
  在 Electron 主进程/渲染进程直接调用大文件渲染或保存会卡住事件循环，因此必须放进 `utilityProcess`（示例已如此），
  再把结果经 `MessagePort`/`ipcRenderer` 传回界面。
- M7 的 6 个新接口（脱敏/改字/优化/密码）同样是同步实现，建议继续放 `utilityProcess`；
  长任务异步化（`napi_async_work` / 取消 / 进度桥）与 N-API × Electron 版本矩阵打包列为 v3.0 之后的后续项。

## 页面索引、坐标与渲染约定

- **页码**：JS API 与插件统一 **0-based**（`PdfView_*` C API 的 1-based 只在插件内部换算）。
- **坐标**：页面显示坐标 pt、左上原点，已含 `/Rotate` 与 CropBox；`PdfView.findText()` 返回的 `hits[].page` 为 0-based，`quads` 为显示坐标。
- **渲染尺寸**：`renderPage(page, widthPx, heightPx, flags)` 的 `widthPx/heightPx` 为目标像素尺寸，由宿主按缩放 × devicePixelRatio 算好传入。
  `flags` 默认 `3`（bit0 含注释、bit1 抗锯齿）。编辑态用 `PdfEdit.renderPage`（直接调 `PdfEdit_RenderPage` 渲染工作副本，不落盘）。

## API 与错误码

- `@scpdf/pdf-core` 导出：`CODE`、`ANNOT_TYPE`、`SHAPE`、`MARKUP`、`ScPdfError`、`PdfView`、`PdfEdit`、`openView`、`openViewFromMemory`、`openEdit`、`openEditFromMemory`；
  方法签名见 `js/index.d.ts`。
- 所有原生失败统一抛 `ScPdfError`，`error.code` 为 `PDF_EDIT_ERR_*` 负值：
  `INVALID_ARG=-1`、`NOT_OPEN=-2`、`PASSWORD=-3`、`BAD_PASSWORD=-4`、`PERMISSION=-5`、`UNSUPPORTED=-6`、
  `IO=-7`、`CORRUPT=-8`、`CANCELLED=-9`、`OOM=-10`、`STATE=-11`、`BUSY=-12`、`INTERNAL=-13`。
- 已知限制（与 C API 一致）：`PdfEdit_ChangedCallback/ProgressCallback/SetTool/GetTool` 与预览联动（`BindPreview` 等）属 Qt 宿主能力，Electron 插件不暴露；
  M7 的 6 个接口（`editRedactRects/editRedactQuads/editRedactSearchText/editReplaceText/editOptimize/editSetPasswords`）已于 2027-01-02 暴露，
  但仍是同步调用（无进度/取消回调）；`maxSnapshotBytes` 在 C API 已启用（`setHistoryLimit` 第二参数），JS 层已透传。
- JS 冒烟覆盖见 `tests/smoke_electron_sdk.cjs`（M4/M5 + M7，共 115 项；在 Node 进程直连 N-API 插件）。

## Vue3 最小示例

位置：`js/examples/vue3-viewer/`，依赖 Node.js 18+ 与 npm（`npm install` 会安装 Electron 30），需要本 SDK 目录完整
（`addon/` 与 `bin/` 位于示例的 `../../..`）。启动：

```powershell
cd <sdk>\js\examples\vue3-viewer
npm install
npm start
```

示例主进程只做窗口/IPC，`worker.cjs` 在 `utilityProcess` 中调用 SDK，`renderer/app.js` 把 RGBA Buffer 画到 `<canvas>`，
演示打开/翻页/旋转/删页/插空白页/撤销/重做/另存为/表单字段/展平表单。
**真实 Electron 进程自动化回归**：`tests/smoke_electron_app.cjs` 用 Playwright `_electron` 启动真实 Electron，
驱动 `tests/electron_e2e`（主进程 + preload + renderer + `utilityProcess` worker）走完 打开→Canvas 渲染→就地改字/段落回流→
界面拖拽脱敏→撤销/重做→另存为→重开 校验（35 项），并加载本目录打包后的 Vue3 示例验证「打开 PDF + Canvas 渲染」（4 项）。
前置条件：本机有 Electron 可执行文件（`--electron` 或 `SCPDF_ELECTRON_EXE`；默认查找 `build/electron-dist/electron.exe`）、
全局或本地 Playwright（含 `_electron`），Vue3 示例目录已 `npm install --omit=dev` 安装 `vue`（缺失时自动跳过示例阶段）。
Vue3 示例仍是最小参考，实际项目建议按「宿主项目接入」一节的 worker 结构组织，前端用 `index.d.ts` 做 TS 校验。
