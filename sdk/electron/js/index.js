'use strict';

// @scpdf/pdf-core：scChatPdf v3 C API（PdfView_* / PdfEdit_*）的 JS 封装。
// SDK 目录布局：<sdk>/js/index.js + <sdk>/addon/scpdf_addon.node + <sdk>/bin/*.dll。
// 加载插件前把 <sdk>/bin 放进 PATH，保证 Windows 能解析 scChatPdf_qt65.dll 与 Qt/MuPDF/Poppler 运行时。
// 说明：M3 原型中底层 N-API 调用是同步的，本包方法用 async 暴露 Promise 形态；
//       Electron 中请在 utilityProcess 中调用（参见 examples/vue3-viewer），不要在 renderer/主线程直接跑大文件操作。

const fs = require('fs');
const path = require('path');

const CODE = Object.freeze({
  OK: 0,
  INVALID_ARG: -1,
  NOT_OPEN: -2,
  PASSWORD: -3,
  BAD_PASSWORD: -4,
  PERMISSION: -5,
  UNSUPPORTED: -6,
  IO: -7,
  CORRUPT: -8,
  CANCELLED: -9,
  OOM: -10,
  STATE: -11,
  BUSY: -12,
  INTERNAL: -13,
});

class ScPdfError extends Error {
  constructor(code, message) {
    super(message || 'scChatPdf 操作失败');
    this.name = 'ScPdfError';
    this.code = typeof code === 'number' ? code : CODE.INTERNAL;
  }
}

function resolveAddonPath() {
  const candidates = [];
  if (process.env.SCPDF_ADDON_PATH) candidates.push(process.env.SCPDF_ADDON_PATH);
  candidates.push(path.join(__dirname, '..', 'addon', 'scpdf_addon.node'));
  candidates.push(path.join(__dirname, 'scpdf_addon.node'));
  for (const p of candidates) {
    if (fs.existsSync(p)) return p;
  }
  throw new ScPdfError(
    CODE.IO,
    `找不到 scpdf_addon.node，已查找: ${candidates.join('; ')}（可用环境变量 SCPDF_ADDON_PATH 指定）`
  );
}

function prepareRuntimePath(addonPath) {
  const dirs = [];
  if (process.env.SCPDF_BIN_DIR) dirs.push(process.env.SCPDF_BIN_DIR);
  dirs.push(path.join(__dirname, '..', 'bin'));
  dirs.push(path.dirname(addonPath));
  const existing = (process.env.PATH || '').split(path.delimiter);
  const missing = dirs.filter((d) => fs.existsSync(d) && !existing.includes(d));
  if (missing.length) {
    process.env.PATH = missing.concat(existing).join(path.delimiter);
  }
}

let native = null;
let nativeLoadError = null;
function loadNative() {
  if (native) return native;
  if (nativeLoadError) throw nativeLoadError;
  try {
    const addonPath = resolveAddonPath();
    prepareRuntimePath(addonPath);
    // eslint-disable-next-line global-require, import/no-dynamic-require
    native = require(addonPath);
    return native;
  } catch (e) {
    nativeLoadError = e instanceof ScPdfError
      ? e
      : new ScPdfError(CODE.INTERNAL, `加载 scpdf_addon.node 失败: ${e && e.message ? e.message : e}`);
    throw nativeLoadError;
  }
}

function call(fn, ...args) {
  try {
    return fn(...args);
  } catch (e) {
    if (e instanceof ScPdfError) throw e;
    if (e && typeof e.code === 'number') throw new ScPdfError(e.code, e.message);
    throw new ScPdfError(CODE.INTERNAL, e && e.message ? e.message : String(e));
  }
}

class PdfView {
  constructor(id) {
    this._id = id;
  }

  _ensure() {
    if (!this._id) throw new ScPdfError(CODE.NOT_OPEN, '视图会话已关闭');
    return this._id;
  }

  async pageCount() {
    return call(loadNative().viewPageCount, this._ensure());
  }

  /** page 0-based */
  async pageInfo(page) {
    return call(loadNative().viewPageInfo, this._ensure(), page | 0);
  }

  async engineName() {
    return call(loadNative().viewEngineName, this._ensure());
  }

  /** engine: 0 Auto / 1 Poppler / 2 MuPDF；返回切换后的引擎名 */
  async setEngine(engine) {
    return call(loadNative().viewSetEngine, this._ensure(), engine | 0);
  }

  /** 渲染整页为 RGBA8888（返回 { width, height, stride, format, data: Buffer }） */
  async renderPage(page, widthPx, heightPx, flags = 3) {
    return call(loadNative().viewRenderPage, this._ensure(), page | 0, widthPx | 0, heightPx | 0, flags | 0);
  }

  /** page: -1 全部页，否则 0-based 指定页；hits[].page 为 0-based，quads 为显示坐标 pt（左上原点） */
  async findText(query, page = -1, caseSensitive = false) {
    return call(loadNative().viewFindText, this._ensure(), String(query), page | 0, !!caseSensitive);
  }

  close() {
    if (!this._id) return;
    const id = this._id;
    this._id = 0;
    try {
      call(loadNative().closeView, id);
    } catch (_) {
      // close 语义幂等：忽略关闭失败
    }
  }
}

class PdfEdit {
  constructor(id) {
    this._id = id;
  }

  _ensure() {
    if (!this._id) throw new ScPdfError(CODE.NOT_OPEN, '编辑会话已关闭');
    return this._id;
  }

  async pageCount() {
    return call(loadNative().editPageCount, this._ensure());
  }

  /** page 0-based */
  async pageInfo(page) {
    return call(loadNative().editPageInfo, this._ensure(), page | 0);
  }

  async isModified() {
    return call(loadNative().editIsModified, this._ensure());
  }

  async canUndo() {
    return call(loadNative().editCanUndo, this._ensure());
  }

  async canRedo() {
    return call(loadNative().editCanRedo, this._ensure());
  }

  async undo() {
    call(loadNative().editUndo, this._ensure());
  }

  async redo() {
    call(loadNative().editRedo, this._ensure());
  }

  async setHistoryLimit(maxSteps, maxSnapshotBytes = 0) {
    call(loadNative().editSetHistoryLimit, this._ensure(), maxSteps | 0, maxSnapshotBytes | 0);
  }

  async beginBatch(name = '') {
    call(loadNative().editBeginBatch, this._ensure(), name);
  }

  async endBatch() {
    call(loadNative().editEndBatch, this._ensure());
  }

  async cancelBatch() {
    call(loadNative().editCancelBatch, this._ensure());
  }

  /** 删除 0-based 页数组 */
  async deletePages(pages) {
    call(loadNative().editDeletePages, this._ensure(), pages);
  }

  async movePage(from, to) {
    call(loadNative().editMovePage, this._ensure(), from | 0, to | 0);
  }

  /** 绝对角度：degrees ∈ {0,90,180,270} */
  async rotatePage(page, degrees) {
    call(loadNative().editRotatePage, this._ensure(), page | 0, degrees | 0);
  }

  async setPageRotation(page, degrees) {
    return this.rotatePage(page, degrees);
  }

  async insertBlankPage(at, widthPt, heightPt) {
    call(loadNative().editInsertBlankPage, this._ensure(), at | 0, widthPt, heightPt);
  }

  /** options: { password?: string, pages?: number[] }；pages 省略或空数组表示插入全部页 */
  async insertPdf(at, srcPath, options = {}) {
    const opts = options || {};
    call(loadNative().editInsertPdf, this._ensure(), at | 0, String(srcPath), opts.password || '', opts.pages || null);
  }

  async extractPages(pages, outPath, options = {}) {
    call(loadNative().editExtractPages, this._ensure(), pages, String(outPath), options || null);
  }

  /** rect: {x,y,w,h}（页面显示坐标 pt）；传 null 重置 CropBox */
  async setCropBox(page, rect) {
    call(loadNative().editSetCropBox, this._ensure(), page | 0, rect == null ? null : rect);
  }

  async setMetadata(key, value) {
    call(loadNative().editSetMetadata, this._ensure(), String(key), String(value));
  }

  async save(outPath, options = {}) {
    call(loadNative().editSave, this._ensure(), String(outPath), options || null);
  }

  /** 导出当前工作副本为 PDF Buffer（不落盘） */
  async exportBuffer(options = {}) {
    return call(loadNative().editExportBuffer, this._ensure(), options || null);
  }

  /** 渲染当前工作副本指定页（M6 原生 PdfEdit_RenderPage，不再先导出 buffer 再建临时视图） */
  async renderPage(page, widthPx, heightPx, flags = 3) {
    return call(loadNative().editRenderPage, this._ensure(), page | 0, widthPx | 0, heightPx | 0, flags | 0);
  }

  /** 枚举表单字段（M6）：同名多 widget 合并为一个字段，page 为 0-based（跨页 -1） */
  async listFormFields() {
    return call(loadNative().editListFormFields, this._ensure());
  }

  /** 设置表单字段值（M6）：复选传 true/false 或 Yes/Off；下拉值需在选项内 */
  async setFormFieldValue(name, value) {
    call(loadNative().editSetFormFieldValue, this._ensure(), String(name), value == null ? '' : String(value));
  }

  /** 展平表单（M6）：矢量烘焙 widgets 到页面内容并移除 AcroForm */
  async flattenForm(flags = 0) {
    call(loadNative().editFlattenForm, this._ensure(), flags | 0);
  }

  close() {
    if (!this._id) return;
    const id = this._id;
    this._id = 0;
    try {
      call(loadNative().closeEdit, id);
    } catch (_) {
      // ignore
    }
  }
}

async function openView(pdfPath, password = '', engine = 0) {
  const id = call(loadNative().openView, String(pdfPath), password || '', engine | 0);
  return new PdfView(id);
}

async function openViewFromMemory(data, password = '', engine = 0) {
  const buf = Buffer.isBuffer(data) ? data : Buffer.from(data);
  const id = call(loadNative().openViewFromMemory, buf, password || '', engine | 0);
  return new PdfView(id);
}

async function openEdit(pdfPath, password = '') {
  const id = call(loadNative().openEdit, String(pdfPath), password || '');
  return new PdfEdit(id);
}

async function openEditFromMemory(data, password = '') {
  const buf = Buffer.isBuffer(data) ? data : Buffer.from(data);
  const id = call(loadNative().openEditFromMemory, buf, password || '');
  return new PdfEdit(id);
}

module.exports = {
  CODE,
  ScPdfError,
  PdfView,
  PdfEdit,
  openView,
  openViewFromMemory,
  openEdit,
  openEditFromMemory,
};
