'use strict';

// utilityProcess worker：所有 PdfView/PdfEdit 调用都在这个独立进程里执行。
// 直接按相对路径加载 SDK 里的 @scpdf/pdf-core（<sdk>/js），不依赖 npm link。
const path = require('path');
const pdf = require(path.resolve(__dirname, '..', '..'));

let view = null;
let edit = null;

async function stateAfterEdit() {
  return {
    pageCount: await edit.pageCount(),
    modified: await edit.isModified(),
    canUndo: await edit.canUndo(),
    canRedo: await edit.canRedo(),
  };
}

function closeAll() {
  if (edit) { try { edit.close(); } catch (_) {} edit = null; }
  if (view) { try { view.close(); } catch (_) {} view = null; }
}

const methods = {
  async open(pdfPath) {
    closeAll();
    view = await pdf.openView(pdfPath, '', 0);
    let editable = false;
    try {
      edit = await pdf.openEdit(pdfPath, '');
      editable = true;
    } catch (_) {
      edit = null;
    }
    return { pageCount: await view.pageCount(), editable, engine: await view.engineName() };
  },

  async close() {
    closeAll();
    return true;
  },

  async pageInfo(page) {
    const s = edit || view;
    if (!s) throw new Error('尚未打开 PDF');
    return s.pageInfo(page);
  },

  async render(page, width, height) {
    const s = edit || view;
    if (!s) throw new Error('尚未打开 PDF');
    return s.renderPage(page, width, height, 3);
  },

  async rotatePage(page, degrees) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.rotatePage(page, degrees);
    return { pageCount: await edit.pageCount(), modified: await edit.isModified() };
  },

  async deletePage(page) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.deletePages([page]);
    return { pageCount: await edit.pageCount(), modified: await edit.isModified() };
  },

  async insertBlankPage(page, widthPt, heightPt) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.insertBlankPage(page, widthPt, heightPt);
    return { pageCount: await edit.pageCount(), modified: await edit.isModified() };
  },

  async undo() {
    if (!edit) throw new Error('当前文档为只读');
    await edit.undo();
    return { pageCount: await edit.pageCount(), modified: await edit.isModified() };
  },

  async redo() {
    if (!edit) throw new Error('当前文档为只读');
    await edit.redo();
    return { pageCount: await edit.pageCount(), modified: await edit.isModified() };
  },

  async formFields() {
    if (!edit) throw new Error('当前文档为只读');
    return edit.listFormFields();
  },

  async setFormFieldValue(name, value) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.setFormFieldValue(name, value);
    return { modified: await edit.isModified() };
  },

  async flattenForm() {
    if (!edit) throw new Error('当前文档为只读');
    await edit.flattenForm(0);
    return {
      pageCount: await edit.pageCount(),
      modified: await edit.isModified(),
      canUndo: await edit.canUndo(),
      canRedo: await edit.canRedo(),
    };
  },

  // ---- M7：脱敏 / 改字 / 优化 ----

  async redactRect(page, rect, opt) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.redactRects(page, [rect], opt || { fillRgb: 0x000000, fill: true });
    return stateAfterEdit();
  },

  async replaceText(page, oldText, newText, style) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.replaceText(page, oldText, newText, style || null);
    return stateAfterEdit();
  },

  async optimize(opt) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.optimize(opt || { maxImageDpi: 150, jpegQuality: 75, removeMetadata: true });
    return stateAfterEdit();
  },

  async state() {
    if (!edit) return { pageCount: view ? await view.pageCount() : 0, modified: false, canUndo: false, canRedo: false };
    return {
      pageCount: await edit.pageCount(),
      modified: await edit.isModified(),
      canUndo: await edit.canUndo(),
      canRedo: await edit.canRedo(),
    };
  },

  async save(outPath) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.save(outPath, {});
    return { saved: outPath, modified: await edit.isModified() };
  },
};

if (!process.parentPort) {
  // 允许直接用 node 运行此脚本做简单自检（Electron 外不会走这里）
  console.error('worker.cjs 需要在 Electron utilityProcess 中运行');
  process.exit(1);
}

process.parentPort.on('message', async (event) => {
  const { id, method, args } = event.data || {};
  try {
    const fn = methods[method];
    if (!fn) throw new Error(`未知方法: ${method}`);
    const result = await fn(...(args || []));
    process.parentPort.postMessage({ id, result });
  } catch (e) {
    process.parentPort.postMessage({ id, error: { code: e && e.code, message: e && e.message ? e.message : String(e) } });
  }
});
