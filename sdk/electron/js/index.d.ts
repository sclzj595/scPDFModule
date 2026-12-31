// @scpdf/pdf-core 类型声明（scChatPdf v3 Headless/Edit C API，M3 原型）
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

export class PdfView {
  pageCount(): Promise<number>;
  pageInfo(page: number): Promise<PageInfo>;
  engineName(): Promise<string>;
  setEngine(engine: 0 | 1 | 2): Promise<string>;
  renderPage(page: number, widthPx: number, heightPx: number, flags?: number): Promise<ImageView>;
  findText(query: string, page?: number, caseSensitive?: boolean): Promise<TextHit[]>;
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
  close(): void;
}

export function openView(pdfPath: string, password?: string, engine?: 0 | 1 | 2): Promise<PdfView>;
export function openViewFromMemory(data: Buffer | Uint8Array, password?: string, engine?: 0 | 1 | 2): Promise<PdfView>;
export function openEdit(pdfPath: string, password?: string): Promise<PdfEdit>;
export function openEditFromMemory(data: Buffer | Uint8Array, password?: string): Promise<PdfEdit>;
