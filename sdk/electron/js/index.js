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

// PDF 注解类型枚举值（与 MuPDF pdf_annot_type 一致，可直接与 listAnnotations() 的 annotType 比较）
const ANNOT_TYPE = Object.freeze({
  TEXT: 0,
  LINK: 1,
  FREETEXT: 2,
  LINE: 3,
  SQUARE: 4,
  CIRCLE: 5,
  POLYGON: 6,
  POLYLINE: 7,
  HIGHLIGHT: 8,
  UNDERLINE: 9,
  SQUIGGLY: 10,
  STRIKEOUT: 11,
  INK: 15,
  WIDGET: 20,
});

// addShape 的 shape 取值
const SHAPE = Object.freeze({
  LINE: 0,
  ARROW: 1,
  RECT: 2,
  ELLIPSE: 3,
});

// addTextMarkup 的 kind 取值
const MARKUP = Object.freeze({
  HIGHLIGHT: 0,
  UNDERLINE: 1,
  STRIKEOUT: 2,
  SQUIGGLY: 3,
});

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

  /** 取指定页（0-based）矩形范围内的文本行 quads：rects 为 [{x,y,w,h}]，省略/null/空数组 = 整页 */
  async getTextQuadsInRects(page, rects = null) {
    return call(loadNative().viewGetTextQuadsInRects, this._ensure(), page | 0, rects || null);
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

  // -----------------------------------------------------------------------
  // M4：查找 / 文本几何 / 标注
  // -----------------------------------------------------------------------

  /** 查找文本（M4）：page -1 = 全部页，否则 0-based；返回 [{ page, quads }]（page 为 0-based） */
  async findText(query, page = -1, caseSensitive = false) {
    return call(loadNative().editFindText, this._ensure(), String(query), page | 0, !!caseSensitive);
  }

  /** 取指定页（0-based）矩形范围内的文本行 quads：rects 为 [{x,y,w,h}]，省略/null = 整页 */
  async getTextQuadsInRects(page, rects = null) {
    return call(loadNative().editGetTextQuadsInRects, this._ensure(), page | 0, rects || null);
  }

  /** 取指定页（0-based）矩形范围内的原文（多行以 \n 连接）：rect 省略/null = 整页 */
  async getTextInRect(page, rect = null) {
    return call(loadNative().editGetTextInRect, this._ensure(), page | 0, rect || null);
  }

  /** 取指定页（0-based）矩形范围内的文本度量（真实字号/行高）：rect 省略/null = 整页 */
  async getTextMetricsInRect(page, rect = null) {
    return call(loadNative().editGetTextMetricsInRect, this._ensure(), page | 0, rect || null);
  }

  /** 就地改字：rect 内文字行透明删除后原位重写（原字号/原字色/原行宽换行，空文本=只删除） */
  async commitInlineText(page, rect, text) {
    return call(loadNative().editCommitInlineText, this._ensure(), page | 0, rect, String(text ?? ''));
  }

  /**
   * 文本标注（M4）：kind 见 MARKUP（0 高亮 1 下划线 2 删除线 3 波浪线）。
   * quads 可直接用 findText() 命中的 quads 或 getTextQuadsInRects() 的返回值。
   */
  async addTextMarkup(page, quads, kind = 0, style = null) {
    call(loadNative().editAddTextMarkup, this._ensure(), page | 0, quads || [], kind | 0, style || null);
  }

  /** 便签/文本注解（M4）：at = {x,y} 页面显示坐标；style 可选（AnnotStyle） */
  async addTextAnnot(page, at, text, style = null) {
    call(loadNative().editAddTextAnnot, this._ensure(), page | 0, at, String(text), style || null);
  }

  /** 自由文本（M4）：rect = {x,y,w,h}；中文走内置/嵌入字体并写自包含 AP；style 可选（AnnotStyle） */
  async addFreeText(page, rect, text, style = null) {
    call(loadNative().editAddFreeText, this._ensure(), page | 0, rect, String(text), style || null);
  }

  /**
   * 手绘/签名（M4）。两种写法：
   *   addInk(page, [{x,y}, ...], null, style)                 单笔画
   *   addInk(page, [{x,y}, ...], [0, 4, ...], style)           多笔画（strokeStarts 为各段起点下标）
   *   addInk(page, [[{x,y}, ...], [{x,y}, ...]], null, style)  多笔画（自动拍平并生成 strokeStarts）
   */
  async addInk(page, points, strokeStarts = null, style = null) {
    let pts = points || [];
    let starts = strokeStarts;
    if (Array.isArray(points) && points.length && Array.isArray(points[0])) {
      pts = [];
      starts = [];
      for (const stroke of points) {
        if (!Array.isArray(stroke) || stroke.length === 0) continue;
        starts.push(pts.length);
        for (const p of stroke) pts.push(p);
      }
      if (!starts.length) starts = null;
    } else if (pts.length && (!starts || starts.length === 0)) {
      // C API 要求 strokeStarts 非空且首项为 0：单笔画平铺点默认补 [0]
      starts = [0];
    }
    call(loadNative().editAddInk, this._ensure(), page | 0, pts, starts || null, style || null);
  }

  /** 形状（M4）：shape 见 SHAPE（0 线 1 箭头 2 矩形 3 椭圆）；rect = {x,y,w,h}；style 可选 */
  async addShape(page, shape, rect, style = null) {
    call(loadNative().editAddShape, this._ensure(), page | 0, shape | 0, rect, style || null);
  }

  /** 列举注解（M4）：page -1 = 全部页，否则 0-based；返回 [{ page, annotType, rect, content }] */
  async listAnnotations(page = -1) {
    return call(loadNative().editListAnnotations, this._ensure(), page | 0);
  }

  /** 删除注解（M4）：annotIndex 为 listAnnotations(page) 返回数组的下标（页内序号） */
  async deleteAnnotation(page, annotIndex) {
    call(loadNative().editDeleteAnnotation, this._ensure(), page | 0, annotIndex | 0);
  }

  // -----------------------------------------------------------------------
  // M5：文本框 / 图片 / 水印 / 展平 / 字体解析
  // -----------------------------------------------------------------------

  /**
   * 文本框（M5）：style = TextStyle，fontPath 支持 ''（内置中文字体）、'@document'（沿用原文字体）、
   * '@name:<字体名>'、'@resolved:<n>'（resolveTextFont 返回的 token）或字体文件路径。
   */
  async addTextBox(page, rect, text, style = null) {
    call(loadNative().editAddTextBox, this._ensure(), page | 0, rect, String(text), style || null);
  }

  /** 图片（M5）：rect = {x,y,w,h}；opacity <= 0 用默认 1.0；keepAspect 默认 true */
  async addImage(page, rect, imgPath, opacity = 1.0, keepAspect = true) {
    call(loadNative().editAddImage, this._ensure(), page | 0, rect, String(imgPath), +opacity, !!keepAspect);
  }

  /**
   * 水印（M5）：style = WatermarkStyle（text 与 imgPath 二选一，同时给或都不给抛 INVALID_ARG）。
   * pages 为 0-based 页数组，null/空数组 = 全部页。
   */
  async addWatermark(style, pages = null) {
    call(loadNative().editAddWatermark, this._ensure(), style || null, pages || null);
  }

  /** 展平注解（M5 POC）：pages 0-based，null/空 = 全部页；含表单控件的页抛 INVALID_ARG（先 flattenForm） */
  async flattenAnnotations(pages = null, flags = 0) {
    call(loadNative().editFlattenAnnotations, this._ensure(), pages || null, flags | 0);
  }

  /**
   * 解析"和原文一样"的字体（M5）：page 0-based；rect 可选（原文字体所在区域）；fontRequest 可传
   * ''（内置）、'@document'、'@name:<字体名>'、'@resolved:<n>' 或字体文件路径；text 用于字符覆盖检查。
   * 返回 { status, coversAll, embedded, missingGlyphCount, matchScore, fontName, token, message }。
   */
  async resolveTextFont(page, fontRequest = '', text = '', rect = null) {
    return call(loadNative().editResolveTextFont, this._ensure(), page | 0, rect || null,
      String(fontRequest), String(text));
  }

  // -----------------------------------------------------------------------
  // M7：脱敏 / 改字 / 优化 / 密码
  // -----------------------------------------------------------------------

  /** 脱敏（M7）：rects=[{x,y,w,h}]；opt={ fillRgb, fill, removeMetadata } */
  async redactRects(page, rects, opt = null) {
    call(loadNative().editRedactRects, this._ensure(), page | 0, rects, opt);
  }

  /** quads 直接接 View/FindText 的 quads（{ul,ur,ll,lr}） */
  async redactQuads(page, quads, opt = null) {
    call(loadNative().editRedactQuads, this._ensure(), page | 0, quads, opt);
  }

  /** page: -1=全部页；忽略大小写匹配 */
  async redactSearchText(query, page = -1, opt = null) {
    call(loadNative().editRedactSearchText, this._ensure(), String(query), page | 0, opt);
  }

  /** 覆盖式改字：oldText 命中脱敏 + 原位置叠加 newText（不重排） */
  async replaceText(page, oldText, newText, style = null) {
    call(loadNative().editReplaceText, this._ensure(), page | 0, String(oldText), String(newText == null ? '' : newText), style);
  }

  /** 优化：{ maxImageDpi?: 0..2400, jpegQuality?: 0..100, removeMetadata?: boolean } */
  async optimize(opt = null) {
    call(loadNative().editOptimize, this._ensure(), opt);
  }

  /** 记住后续 save()/exportBuffer() KEEP 沿用的加密设置 */
  async setPasswords(userPassword, ownerPassword, permissions) {
    call(loadNative().editSetPasswords, this._ensure(), userPassword || '', ownerPassword || '', (permissions >>> 0));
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
  ANNOT_TYPE,
  SHAPE,
  MARKUP,
  ScPdfError,
  PdfView,
  PdfEdit,
  openView,
  openViewFromMemory,
  openEdit,
  openEditFromMemory,
};
