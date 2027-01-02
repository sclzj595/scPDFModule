// @scpdf/pdf-core 类型声明（scChatPdf v3 Headless/Edit C API，M3 原型 + M4/M5 暴露）
// 约定：所有 page 均为 0-based；坐标为页面显示坐标 pt（左上原点，已含 /Rotate 与 CropBox）；
// 错误统一抛 ScPdfError（code 为 PDF_EDIT_ERR_* 负值）。

export const CODE: Readonly<{
  OK: 0;
  INVALID_ARG: -1;
  NOT_OPEN: -2;
  PASSWORD: -3;
  BAD_PASSWORD: -4;
  PERMISSION: -5;
  UNSUPPORTED: -6;
  IO: -7;
  CORRUPT: -8;
  CANCELLED: -9;
  OOM: -10;
  STATE: -11;
  BUSY: -12;
  INTERNAL: -13;
}>;

/** 与 listAnnotations() 返回的 annotType 同口径（MuPDF pdf_annot_type） */
export const ANNOT_TYPE: Readonly<{
  TEXT: 0;
  LINK: 1;
  FREETEXT: 2;
  LINE: 3;
  SQUARE: 4;
  CIRCLE: 5;
  POLYGON: 6;
  POLYLINE: 7;
  HIGHLIGHT: 8;
  UNDERLINE: 9;
  SQUIGGLY: 10;
  STRIKEOUT: 11;
  INK: 15;
  WIDGET: 20;
}>;

/** addShape 的 shape 取值 */
export const SHAPE: Readonly<{ LINE: 0; ARROW: 1; RECT: 2; ELLIPSE: 3 }>;

/** addTextMarkup 的 kind 取值 */
export const MARKUP: Readonly<{ HIGHLIGHT: 0; UNDERLINE: 1; STRIKEOUT: 2; SQUIGGLY: 3 }>;

export class ScPdfError extends Error {
  constructor(code: number, message?: string);
  code: number;
}

export interface Point {
  x: number;
  y: number;
}

export interface Quad {
  ul: Point;
  ur: Point;
  ll: Point;
  lr: Point;
}

export interface Rect {
  x: number;
  y: number;
  w: number;
  h: number;
}

export interface ImageView {
  width: number;
  height: number;
  stride: number;
  format: 0;
  /** RGBA8888，长度 = stride * height（stride = width * 4） */
  data: Buffer;
}

export interface PageInfo {
  rotation: number;
  widthPt: number;
  heightPt: number;
  cropX: number;
  cropY: number;
  cropWPt: number;
  cropHPt: number;
  mediaX?: number;
  mediaY?: number;
  mediaWPt?: number;
  mediaHPt?: number;
}

export interface TextHit {
  page: number;
  quads: Quad[];
}

export interface FormFieldInfo {
  page: number;
  rect: Rect;
  /** 0 文本 1 复选 2 单选 3 下拉 4 签名 */
  type: 0 | 1 | 2 | 3 | 4;
  readOnly: boolean;
  name: string;
  value: string;
}

export interface Color {
  r: number;
  g: number;
  b: number;
  /** 0~255；缺省 255。a=0 表示“未指定”，由 C API 用默认色 */
  a?: number;
}

/** 颜色入参：0xRRGGBB 整数或 {r,g,b,a?} */
export type ColorInput = Color | number;

/** 标注样式（PdfEdit_AnnotStyle）；未提供的字段用该标注类型的预设默认 */
export interface AnnotStyle {
  color?: ColorInput;
  /** 形状填充色；不传或 a=0 不填充 */
  interiorColor?: ColorInput;
  strokeWidthPt?: number;
  /** 0 或缺省 = 预设默认（高亮 0.5，其余 1.0） */
  opacity?: number;
  dash?: boolean | 0 | 1;
  fontSizePt?: number;
  alignment?: 0 | 1 | 2;
  rotationDeg?: number;
  /** 仅 FreeText/文本框生效：''（内置中文字体）/'@document'/'@name:xxx'/'@resolved:n'/字体文件路径 */
  fontPath?: string;
  bold?: boolean | 0 | 1;
}

/** 文本框样式（PdfEdit_TextStyle） */
export interface TextStyle {
  /** ''（内置中文字体）、'@document'、'@name:<字体名>'、'@resolved:<n>' 或 TTF/OTF/TTC 路径 */
  fontPath?: string;
  /** 默认 12 */
  fontSizePt?: number;
  color?: ColorInput;
  bold?: boolean | 0 | 1;
  alignment?: 0 | 1 | 2;
  /** 行高倍数，默认 1.2 */
  lineHeight?: number;
  /** 默认 1.0；(0,1] 为实际透明度 */
  opacity?: number;
  /** 默认 true */
  autoWrap?: boolean | 0 | 1;
  /** 默认 -1（无背景）；否则 0xRRGGBB */
  backgroundRgb?: number;
}

/** 水印样式（PdfEdit_WatermarkStyle）：text 与 imgPath 必须二选一 */
export interface WatermarkStyle {
  text?: string;
  imgPath?: string;
  /** 文字水印字号，默认 36 */
  fontSizePt?: number;
  color?: ColorInput;
  /** 默认 0.3 */
  opacity?: number;
  /** 旋转角，默认 -45；显式传 0 为水平 */
  rotationDeg?: number;
  /** 0 居中单个 1 平铺 */
  tile?: boolean | 0 | 1;
  /** 图片水印缩放，默认 0.35 */
  scale?: number;
  /** 0 内容之上 1 内容之下 */
  behindContent?: boolean | 0 | 1;
}

/** 注解信息（listAnnotations 返回） */
export interface AnnotInfo {
  /** 0-based；跨页字段为 -1 */
  page: number;
  /** 见 ANNOT_TYPE */
  annotType: number;
  rect: Rect;
  content: string;
}

/** 字体解析结果（resolveTextFont 返回） */
export interface FontMatchInfo {
  /** 0 复用嵌入 1 部分可用 2 外部同名 3 近似替换 4 自定义字体文件 5 内置字体 */
  status: 0 | 1 | 2 | 3 | 4 | 5;
  coversAll: boolean;
  embedded: boolean;
  missingGlyphCount: number;
  matchScore: number;
  fontName: string;
  /** 可直接作为 TextStyle.fontPath 传入的令牌 "@resolved:<n>" */
  token: string;
  message: string;
}

export interface SaveOptions {
  /** 0=Auto 1=Full 2=Incremental */
  mode?: 0 | 1 | 2;
  garbage?: 0 | 1 | 2 | 3;
  compress?: boolean | 0 | 1;
  compressImages?: boolean | 0 | 1;
  compressFonts?: boolean | 0 | 1;
  makeBackup?: boolean | 0 | 1;
  preserveMetadata?: boolean | 0 | 1;
  /** 0=保留原加密 1=去加密 2=重设加密(AES-256) */
  encryptMode?: 0 | 1 | 2;
  userPassword?: string;
  ownerPassword?: string;
  permissions?: number;
  linearize?: boolean | 0 | 1;
}

/** 脱敏选项（M7）：真实移除内容 */
export interface RedactOptions {
  /** 0xRRGGBB，默认 0x000000 */
  fillRgb?: number;
  removeMetadata?: boolean;
  /** true 填色块（默认），false 透明删除 */
  fill?: boolean;
}

/** 优化选项（M7） */
export interface OptimizeOptions {
  /** 0 = 不降采样；超过阈值的图按有效 DPI 缩到该值 */
  maxImageDpi?: number;
  /** 0 = 不重编码；1~100 只重编原本有损的彩色/灰度图为 JPEG */
  jpegQuality?: number;
  removeMetadata?: boolean;
}

export class PdfView {
  pageCount(): Promise<number>;
  pageInfo(page: number): Promise<PageInfo>;
  engineName(): Promise<string>;
  setEngine(engine: 0 | 1 | 2): Promise<string>;
  renderPage(page: number, widthPx: number, heightPx: number, flags?: number): Promise<ImageView>;
  findText(query: string, page?: number, caseSensitive?: boolean): Promise<TextHit[]>;
  /** 页面文本行 quads：rects 省略/null = 整页 */
  getTextQuadsInRects(page: number, rects?: Rect[] | null): Promise<Quad[]>;
  close(): void;
}

export class PdfEdit {
  pageCount(): Promise<number>;
  pageInfo(page: number): Promise<PageInfo>;
  isModified(): Promise<boolean>;
  canUndo(): Promise<boolean>;
  canRedo(): Promise<boolean>;
  undo(): Promise<void>;
  redo(): Promise<void>;
  setHistoryLimit(maxSteps: number, maxSnapshotBytes?: number): Promise<void>;
  beginBatch(name?: string): Promise<void>;
  endBatch(): Promise<void>;
  cancelBatch(): Promise<void>;
  deletePages(pages: number[]): Promise<void>;
  movePage(from: number, to: number): Promise<void>;
  rotatePage(page: number, degrees: 0 | 90 | 180 | 270): Promise<void>;
  setPageRotation(page: number, degrees: 0 | 90 | 180 | 270): Promise<void>;
  insertBlankPage(at: number, widthPt: number, heightPt: number): Promise<void>;
  insertPdf(at: number, srcPath: string, options?: { password?: string; pages?: number[] }): Promise<void>;
  extractPages(pages: number[], outPath: string, options?: SaveOptions): Promise<void>;
  setCropBox(page: number, rect: Rect | null): Promise<void>;
  setMetadata(key: 'title' | 'author' | 'subject' | 'keywords' | 'creator' | 'producer' | string, value: string): Promise<void>;
  save(outPath: string, options?: SaveOptions): Promise<void>;
  exportBuffer(options?: SaveOptions): Promise<Buffer>;
  /** 原生编辑态渲染（PdfEdit_RenderPage，page 0-based；不落盘） */
  renderPage(page: number, widthPx: number, heightPx: number, flags?: number): Promise<ImageView>;
  listFormFields(): Promise<FormFieldInfo[]>;
  setFormFieldValue(name: string, value: string): Promise<void>;
  flattenForm(flags?: number): Promise<void>;

  // ---- M4：查找 / 文本几何 / 标注 ----

  /** 编辑态查找文本：page -1 = 全部页，否则 0-based；返回的 quads 可直接回传 addTextMarkup */
  findText(query: string, page?: number, caseSensitive?: boolean): Promise<TextHit[]>;
  /** 页面文本行 quads：rects 省略/null = 整页 */
  getTextQuadsInRects(page: number, rects?: Rect[] | null): Promise<Quad[]>;
  /** 页面指定矩形内的原文（多行以 \n 连接）：rect 省略/null = 整页 */
  getTextInRect(page: number, rect?: Rect | null): Promise<string>;
  /** 页面指定矩形内的文本度量：fontSizePt 为真实字号（就地改字用）；rect 省略/null = 整页 */
  getTextMetricsInRect(page: number, rect?: Rect | null): Promise<{
    fontSizePt: number;
    lineHeightPt: number;
    lineCount: number;
    charCount: number;
    /** 原文字色 0xRRGGBB；-1 = 未能判定 */
    colorRgb: number;
  }>;
  /** 就地改字：rect 内文字行透明删除后原位重写（原字号/原字色/原行宽换行；空文本 = 只删除） */
  commitInlineText(page: number, rect: Rect, text: string): Promise<void>;
  /** 文本标注：kind 见 MARKUP */
  addTextMarkup(page: number, quads: Quad[], kind?: 0 | 1 | 2 | 3, style?: AnnotStyle | null): Promise<void>;
  /** 便签/文本注解：at = {x,y} 显示坐标 */
  addTextAnnot(page: number, at: Point, text: string, style?: AnnotStyle | null): Promise<void>;
  /** 自由文本（支持中文，自包含 AP） */
  addFreeText(page: number, rect: Rect, text: string, style?: AnnotStyle | null): Promise<void>;
  /** 手绘/签名：平铺点 + strokeStarts，或直接传二维点数组 strokes[][] */
  addInk(
    page: number,
    points: Point[] | Point[][],
    strokeStarts?: number[] | null,
    style?: AnnotStyle | null
  ): Promise<void>;
  /** 形状：shape 见 SHAPE */
  addShape(page: number, shape: 0 | 1 | 2 | 3, rect: Rect, style?: AnnotStyle | null): Promise<void>;
  /** 列举注解：page -1 = 全部页，否则 0-based */
  listAnnotations(page?: number): Promise<AnnotInfo[]>;
  /** 删除注解：annotIndex 为 listAnnotations(page) 返回数组的下标 */
  deleteAnnotation(page: number, annotIndex: number): Promise<void>;

  // ---- M5：文本框 / 图片 / 水印 / 展平 / 字体解析 ----

  addTextBox(page: number, rect: Rect, text: string, style?: TextStyle | null): Promise<void>;
  addImage(page: number, rect: Rect, imgPath: string, opacity?: number, keepAspect?: boolean): Promise<void>;
  /** 水印：pages 为 0-based 页数组，null/空 = 全部页 */
  addWatermark(style: WatermarkStyle, pages?: number[] | null): Promise<void>;
  /** 展平注解（POC）：含表单控件的页抛 INVALID_ARG（先 flattenForm） */
  flattenAnnotations(pages?: number[] | null, flags?: number): Promise<void>;
  /** 解析"和原文一样"的字体，token 可回填 TextStyle.fontPath */
  resolveTextFont(
    page: number,
    fontRequest?: string,
    text?: string,
    rect?: Rect | null
  ): Promise<FontMatchInfo>;

  // ---- M7：脱敏 / 改字 / 优化 / 密码 ----

  /** 脱敏：rects 为页面显示坐标 pt；opt 省略 = 黑色不透明填充 */
  redactRects(page: number, rects: Rect[], opt?: RedactOptions | null): Promise<void>;
  /** quads 直接接 View/FindText 的 quads（{ul,ur,ll,lr}） */
  redactQuads(page: number, quads: Quad[], opt?: RedactOptions | null): Promise<void>;
  /** page: -1 = 全部页；忽略大小写匹配 */
  redactSearchText(query: string, page?: number, opt?: RedactOptions | null): Promise<void>;
  /** 覆盖式改字：oldText 命中脱敏 + 原位置叠加 newText（不重排） */
  replaceText(page: number, oldText: string, newText: string, style?: TextStyle | null): Promise<void>;
  optimize(opt?: OptimizeOptions | null): Promise<void>;
  /** 记住后续 save()/exportBuffer() KEEP 沿用的加密设置 */
  setPasswords(userPassword: string, ownerPassword: string, permissions?: number): Promise<void>;

  close(): void;
}

export function openView(pdfPath: string, password?: string, engine?: 0 | 1 | 2): Promise<PdfView>;
export function openViewFromMemory(data: Buffer | Uint8Array, password?: string, engine?: 0 | 1 | 2): Promise<PdfView>;
export function openEdit(pdfPath: string, password?: string): Promise<PdfEdit>;
export function openEditFromMemory(data: Buffer | Uint8Array, password?: string): Promise<PdfEdit>;
