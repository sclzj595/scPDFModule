# Vue3 最小示例（Electron SDK / M3 原型）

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
- `renderer/app.js` 直接把 `PdfView/PdfEdit.renderPage()` 返回的 RGBA8888 Buffer 通过 `ImageData` 画到 `<canvas>`；
  `PdfEdit.renderPage()` 在原型阶段通过「导出内存工作副本 → 内存视图渲染」实现，不落盘。
- 页面索引在 JS 层统一 0-based；坐标均为页面显示坐标 pt（左上原点，已含 `/Rotate` 与 CropBox）。
- 当前版本只演示页面级操作；overlay 手势/标注/表单在后续里程碑（M4~M6）补全。
