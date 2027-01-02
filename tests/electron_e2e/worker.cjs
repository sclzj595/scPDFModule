'use strict';

// utilityProcess worker：通过 utilityProcess 隔离 N-API 同步调用，避免阻塞主进程/渲染进程。
// SDK 位置由 SCPDF_SDK_DIR 指定（dist 打包目录）。
const path = require('path');
const sdkDir = process.env.SCPDF_SDK_DIR;
if (!sdkDir) throw new Error('SCPDF_SDK_DIR 未设置');
// SDK 根目录（<sdk>/js/index.js + <sdk>/addon/scpdf_addon.node）；也兼容直接传 <sdk>/js
const sdkJs = path.join(sdkDir, 'index.js') && require('fs').existsSync(path.join(sdkDir, 'js', 'index.js'))
  ? path.join(sdkDir, 'js')
  : sdkDir;
const pdf = require(sdkJs);

let view = null;
let edit = null;

function closeAll() {
  if (edit) { try { edit.close(); } catch (_) { /* ignore */ } edit = null; }
  if (view) { try { view.close(); } catch (_) { /* ignore */ } view = null; }
}

async function stateAfterEdit() {
  return {
    pageCount: await edit.pageCount(),
    modified: await edit.isModified(),
    canUndo: await edit.canUndo(),
    canRedo: await edit.canRedo(),
  };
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
    return {
      pageCount: await view.pageCount(),
      editable,
      engine: await view.engineName(),
      viewId: view._id,
      editId: edit ? edit._id : 0,
    };
  },

  async close() {
    closeAll();
    return true;
  },

  async pageInfo(page) {
    const s = edit || view;
    if (!s) throw new Error('尚未打开 PDF');
    return s.pageInfo(page | 0);
  },

  async render(page, width, height) {
    const s = edit || view;
    if (!s) throw new Error('尚未打开 PDF');
    return s.renderPage(page | 0, width | 0, height | 0, 3);
  },

  async state() {
    if (!edit) {
      return {
        pageCount: view ? await view.pageCount() : 0,
        modified: false,
        canUndo: false,
        canRedo: false,
      };
    }
    return stateAfterEdit();
  },

  async findText(text, page = -1) {
    const s = edit || view;
    if (!s) throw new Error('尚未打开 PDF');
    return s.findText(String(text), page | 0, false);
  },

  async getTextInRect(page, rect = null) {
    if (!edit) throw new Error('当前文档为只读');
    return edit.getTextInRect(page | 0, rect || null);
  },

  async getTextMetricsInRect(page, rect = null) {
    if (!edit) throw new Error('当前文档为只读');
    return edit.getTextMetricsInRect(page | 0, rect || null);
  },

  async commitInlineText(page, rect, text) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.commitInlineText(page | 0, rect, String(text == null ? '' : text));
    return stateAfterEdit();
  },

  async redactRect(page, rect, opt) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.redactRects(page | 0, [rect], opt || { fillRgb: 0x000000, fill: true });
    return stateAfterEdit();
  },

  async undo() {
    if (!edit) throw new Error('当前文档为只读');
    await edit.undo();
    return stateAfterEdit();
  },

  async redo() {
    if (!edit) throw new Error('当前文档为只读');
    await edit.redo();
    return stateAfterEdit();
  },

  async save(outPath) {
    if (!edit) throw new Error('当前文档为只读');
    await edit.save(String(outPath), {});
    return { saved: outPath, modified: await edit.isModified() };
  },
};

if (!process.parentPort) {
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
    process.parentPort.postMessage({
      id,
      error: { code: e && e.code, message: e && e.message ? e.message : String(e) },
    });
  }
});
