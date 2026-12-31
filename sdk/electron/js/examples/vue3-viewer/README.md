# Vue3 示例（Electron SDK / M6 表单与 overlay 参考）

演示通过 `@scpdf/pdf-core`（`../../index.js`）在 Electron `utilityProcess` 中调用 scChatPdf：
打开 PDF → `PdfView` / `PdfEdit` 渲染 RGBA 到 Canvas → 旋转 / 删页 / 插入空白页 / 撤销重做 / 另存为。

## 运行

需要 Node.js 18+（以安装 Electron）与当前 SDK 目录下的 `addon/scpdf_addon.node`、`bin/` 运行时（由 PdfModule 构建生成）。

```powershell
cd <sdk>\js\examples\vue3-viewer
npm install
npm start
```

说明：

- Electron 主进程只做窗口与 IPC；所有 PDF 原生调用在 `worker.cjs`（`utilityProcess`）里执行，避免阻塞界面线程。
- `renderer/app.js` 直接把 `PdfEdit.renderPage()` 返回的 RGBA8888 Buffer 通过 `ImageData` 画到 `<canvas>`；
  M6 起 `PdfEdit.renderPage()` 直接调用原生 `editRenderPage`（`PdfEdit_RenderPage` 工作副本渲染），不再先导出 buffer 建临时视图，不落盘。
- 页面索引在 JS 层统一 0-based；坐标均为页面显示坐标 pt（左上原点，已含 `/Rotate` 与 CropBox）。
- M6 参考 overlay（`renderer/app.js` + 透明 `<canvas class="overlay">`）：
  - 「显示表单字段」：调用 `edit.listFormFields()` 在 overlay 上画字段框，点击非只读字段弹输入框/切换复选框并调用 `setFormFieldValue`，随后用 `renderPage` 刷新页面位图；
  - 「框选脱敏区域」：在 overlay 上拖拽画出红色虚线框，状态栏输出 `page + rect(pt)`（M6 仅记录选区，不调用脱敏；M7 接 `RedactRects`）；
  - 「展平表单」：调用 `edit.flattenForm()` 并刷新预览与字段列表。
- overlay 坐标为 overlay 像素坐标，换算到页面 pt：`xPt = x / overlay.width * pageInfo.widthPt`（y 同理）；旋转/裁剪页由 DLL 统一输出显示坐标，前端不重复换算。
