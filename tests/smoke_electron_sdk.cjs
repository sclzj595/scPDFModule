#!/usr/bin/env node
'use strict';

// Electron SDK（@scpdf/pdf-core + scpdf_addon.node）Node 冒烟测试。
// 用法:
//   node tests/smoke_electron_sdk.cjs [--sdk dist/scpdf-sdk-electron-win-x64]
// 说明：N-API 是跨运行时稳定 ABI，Node 22 下通过即可被 Electron utilityProcess 加载；
//       本脚本不启动 Electron，只验证插件加载、View 渲染与 Edit 页面操作/保存/M4 标注/M5 内容全链路。

const fs = require('fs');
const os = require('os');
const path = require('path');
const zlib = require('zlib');

function parseArgs() {
  const args = process.argv.slice(2);
  let sdk = process.env.SCPDF_ELECTRON_SDK;
  for (let i = 0; i < args.length; i++) {
    if (args[i] === '--sdk' && args[i + 1]) { sdk = args[++i]; }
  }
  if (!sdk) sdk = path.resolve(__dirname, '..', 'dist', 'scpdf-sdk-electron-win-x64');
  return { sdk: path.resolve(sdk) };
}

let passed = 0;
let failed = 0;
function check(cond, msg) {
  if (cond) {
    passed++;
    console.log(`ok: ${msg}`);
  } else {
    failed++;
    console.error(`FAIL: ${msg}`);
  }
}

async function expectError(expectedCode, fn, msg) {
  try {
    await fn();
    failed++;
    console.error(`FAIL(no throw): ${msg}`);
  } catch (e) {
    check(e && e.code === expectedCode,
      `${msg} -> code ${expectedCode} (got ${e && e.code}: ${e && e.message})`);
  }
}

// 生成最小合法 PDF（Helvetica 文本 + 多页不同 MediaBox）
function buildPdf(sizes) {
  const objs = [];
  const fontNum = 3 + sizes.length * 2;
  objs.push('<< /Type /Catalog /Pages 2 0 R >>');            // obj 1
  const kids = sizes.map((_, i) => `${3 + i * 2} 0 R`).join(' ');
  objs.push(`<< /Type /Pages /Kids [${kids}] /Count ${sizes.length} >>`); // obj 2
  for (let i = 0; i < sizes.length; i++) {
    const [w, h] = sizes[i];
    const pageNum = 3 + i * 2;
    const contentNum = pageNum + 1;
    objs.push(`<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ${w} ${h}] ` +
      `/Resources << /Font << /F1 ${fontNum} 0 R >> >> /Contents ${contentNum} 0 R >>`);
    const stream = `BT /F1 18 Tf 24 ${h - 40} Td (Page ${i + 1} Hello scPdf) Tj ET`;
    objs.push(`<< /Length ${Buffer.byteLength(stream, 'ascii')} >>\nstream\n${stream}\nendstream`);
  }
  objs.push('<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>');

  let out = '%PDF-1.4\n';
  const offsets = [0];
  for (let i = 0; i < objs.length; i++) {
    offsets.push(Buffer.byteLength(out, 'latin1'));
    out += `${i + 1} 0 obj\n${objs[i]}\nendobj\n`;
  }
  const xrefPos = Buffer.byteLength(out, 'latin1');
  out += `xref\n0 ${objs.length + 1}\n0000000000 65535 f \n`;
  for (let i = 1; i <= objs.length; i++) {
    out += `${String(offsets[i]).padStart(10, '0')} 00000 n \n`;
  }
  out += `trailer\n<< /Size ${objs.length + 1} /Root 1 0 R >>\nstartxref\n${xrefPos}\n%%EOF\n`;
  return Buffer.from(out, 'latin1');
}

function hasNonWhitePixel(img) {
  const d = img.data;
  for (let i = 0; i + 3 < d.length; i += 4) {
    if (d[i] !== 255 || d[i + 1] !== 255 || d[i + 2] !== 255) return true;
  }
  return false;
}

function crc32(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) {
    c ^= buf[i];
    for (let k = 0; k < 8; k++) c = (c >>> 1) ^ (0xedb88320 & -(c & 1));
  }
  return (c ^ 0xffffffff) >>> 0;
}

// 生成 RGBA 半透明 PNG（无第三方依赖，仅用 Node 内置 zlib）
function makePng(width, height) {
  const raw = Buffer.alloc((width * 4 + 1) * height);
  for (let y = 0; y < height; y++) {
    const row = y * (width * 4 + 1);
    raw[row] = 0; // filter: none
    for (let x = 0; x < width; x++) {
      const o = row + 1 + x * 4;
      raw[o] = 0x30; raw[o + 1] = 0x80; raw[o + 2] = 0xd0; raw[o + 3] = 0x80;
    }
  }
  const chunk = (type, data) => {
    const len = Buffer.alloc(4); len.writeUInt32BE(data.length, 0);
    const td = Buffer.concat([Buffer.from(type, 'latin1'), data]);
    const crc = Buffer.alloc(4); crc.writeUInt32BE(crc32(td), 0);
    return Buffer.concat([len, td, crc]);
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8;   // bit depth
  ihdr[9] = 6;   // color type: RGBA
  const sig = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  return Buffer.concat([
    sig,
    chunk('IHDR', ihdr),
    chunk('IDAT', zlib.deflateSync(raw)),
    chunk('IEND', Buffer.alloc(0)),
  ]);
}

async function main() {
  const { sdk } = parseArgs();
  const jsDir = path.join(sdk, 'js');
  if (!fs.existsSync(path.join(jsDir, 'index.js'))) {
    console.error(`找不到 SDK JS 包: ${jsDir}`);
    process.exit(1);
  }
  const pdfcore = require(jsDir);
  console.log(`SDK: ${sdk}`);
  console.log(`导出: ${Object.keys(pdfcore).join(', ')}`);

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'scpdf_electron_test_'));
  const pdfPath = path.join(tmpDir, '测试-electron.pdf');
  const mergePath = path.join(tmpDir, '合并源.pdf');
  const outPath = path.join(tmpDir, '测试-electron-out.pdf');
  const extractPath = path.join(tmpDir, '测试-electron-extract.pdf');
  fs.writeFileSync(pdfPath, buildPdf([[300, 400], [400, 500], [200, 300]]));
  fs.writeFileSync(mergePath, buildPdf([[250, 350]]));

  // ---------- PdfView ----------
  const v = await pdfcore.openView(pdfPath, '', 0);
  check(typeof v.pageCount === 'function', 'openView 返回 PdfView');
  check(await v.pageCount() === 3, 'View pageCount=3');
  const eng = await v.engineName();
  check(typeof eng === 'string' && eng.length > 0, `View engineName=${eng}`);
  const vpi = await v.pageInfo(0);
  check(vpi.widthPt === 300 && vpi.heightPt === 400 && vpi.rotation === 0,
    `View pageInfo(0) 300x400 rot0（got ${vpi.widthPt}x${vpi.heightPt} rot${vpi.rotation}）`);

  const img = await v.renderPage(0, 300, 400, 3);
  check(img.width === 300 && img.height === 400 && img.stride === 1200 &&
    img.data.length === 300 * 400 * 4, `View renderPage 尺寸/字节数正确（${img.width}x${img.height} len=${img.data.length}）`);
  check(Buffer.isBuffer(img.data) && hasNonWhitePixel(img), 'View renderPage 有非白像素（文本已渲染）');

  const hits = await v.findText('Hello', -1, false);
  check(Array.isArray(hits) && hits.length >= 1, `View findText('Hello') 命中 ${hits.length} 处`);
  if (hits.length) {
    check(hits[0].page >= 0 && hits[0].page < 3 && hits[0].quads.length > 0,
      `View findText 首命中 page=${hits[0].page} quads=${hits[0].quads.length}`);
  }

  const vquads = await v.getTextQuadsInRects(0);
  check(Array.isArray(vquads) && vquads.length >= 1 && vquads[0].ul && typeof vquads[0].ul.x === 'number' && vquads[0].lr,
    `View getTextQuadsInRects(0) 返回 ${vquads.length} 个文本行 quad`);
  await expectError(pdfcore.CODE.INVALID_ARG, () => v.getTextQuadsInRects(9),
    'View getTextQuadsInRects 越界页 -> INVALID_ARG');

  const switched = await v.setEngine(2);
  check(typeof switched === 'string' && switched.includes('MuPDF'), `View setEngine(2) -> ${switched}`);
  v.close();

  const memBuf = fs.readFileSync(pdfPath);
  const vm = await pdfcore.openViewFromMemory(memBuf, '', 0);
  check(await vm.pageCount() === 3, 'openViewFromMemory pageCount=3');
  vm.close();

  // ---------- PdfEdit ----------
  const e = await pdfcore.openEdit(pdfPath, '');
  check(await e.pageCount() === 3, 'Edit pageCount=3');
  check(await e.isModified() === false, 'Edit 初始 isModified=false');
  const epi = await e.pageInfo(0);
  check(epi.mediaWPt === 300 && epi.mediaHPt === 400, `Edit pageInfo(0) MediaBox 300x400（${epi.mediaWPt}x${epi.mediaHPt}）`);

  await e.rotatePage(0, 90);
  const epiRot = await e.pageInfo(0);
  check(epiRot.rotation === 90 && epiRot.widthPt === 400 && epiRot.heightPt === 300,
    `Edit rotatePage(0,90) 后 400x300 rot90（${epiRot.widthPt}x${epiRot.heightPt} rot${epiRot.rotation}）`);
  check(await e.isModified() === true, 'Edit rotatePage 后 isModified=true');

  await e.deletePages([2]);
  check(await e.pageCount() === 2, 'Edit deletePages([2]) pageCount=2');
  check(await e.canUndo() === true, 'Edit deletePages 后 canUndo=true');
  await e.undo();
  check(await e.pageCount() === 3, 'Edit undo 恢复 pageCount=3');
  await e.redo();
  check(await e.pageCount() === 2, 'Edit redo 恢复 pageCount=2');

  await e.insertBlankPage(1, 200, 300);
  check(await e.pageCount() === 3, 'Edit insertBlankPage(1,200x300) pageCount=3');
  const blankInfo = await e.pageInfo(1);
  check(blankInfo.rotation === 0 && blankInfo.mediaWPt === 200 && blankInfo.mediaHPt === 300,
    `Edit 空白页尺寸 200x300（${blankInfo.mediaWPt}x${blankInfo.mediaHPt} rot${blankInfo.rotation}）`);

  await e.beginBatch('交换+插页');
  await e.movePage(0, 1);
  await e.endBatch();
  check(await e.pageCount() === 3, 'Edit 批量事务后 pageCount=3');
  const afterMove0 = await e.pageInfo(0);
  const afterMove1 = await e.pageInfo(1);
  check(afterMove0.rotation === 0 && afterMove1.rotation === 90,
    `Edit beginBatch+movePage 后页序正确（p0 rot${afterMove0.rotation}, p1 rot${afterMove1.rotation}）`);
  await e.undo();
  const undoBatch0 = await e.pageInfo(0);
  check(await e.pageCount() === 3 && undoBatch0.rotation === 90, 'Edit 批量事务 undo 一步回滚');
  await e.redo();
  check((await e.pageInfo(0)).rotation === 0, 'Edit 批量事务 redo 恢复');

  await e.insertPdf(3, mergePath, { pages: [0] });
  check(await e.pageCount() === 4 && (await e.pageInfo(3)).mediaWPt === 250,
    'Edit insertPdf 追加合并源第 0 页（pageCount=4）');

  await e.extractPages([1], extractPath);
  check(fs.existsSync(extractPath), 'Edit extractPages 生成文件');
  const ve = await pdfcore.openView(extractPath, '', 0);
  const veInfo = await ve.pageInfo(0);
  check(await ve.pageCount() === 1 && veInfo.rotation === 90,
    `Edit extractPages 产物可独立打开（pages=${await ve.pageCount()} rot=${veInfo.rotation}）`);
  ve.close();

  await e.setMetadata('title', 'Electron 测试文档');
  const exported = await e.exportBuffer();
  check(exported.length > 0 && exported.slice(0, 5).toString('latin1') === '%PDF-',
    `Edit exportBuffer 返回 PDF Buffer（${exported.length} bytes）`);

  const workImg = await e.renderPage(1, 160, 120, 3);
  check(workImg.width === 160 && workImg.height === 120 && workImg.data.length === 160 * 120 * 4,
    `Edit renderPage 工作副本 160x120（len=${workImg.data.length}）`);

  await e.save(outPath, { makeBackup: true });
  check(fs.existsSync(outPath), 'Edit save 生成输出文件');
  check(await e.isModified() === false, 'Edit save 后 isModified=false');
  check(await e.canUndo() === false, 'Edit save 后撤销历史清空');
  e.close();

  await expectError(pdfcore.CODE.NOT_OPEN, () => e.pageCount(), '关闭后的 Edit 句柄访问 -> NOT_OPEN');

  const vo = await pdfcore.openView(outPath, '', 0);
  const voInfo1 = await vo.pageInfo(1);
  const voInfo3 = await vo.pageInfo(3);
  check(await vo.pageCount() === 4 && voInfo1.rotation === 90 && voInfo3.widthPt === 250,
    `save 产物可打开且页序/旋转保留（pages=${await vo.pageCount()} p1 rot=${voInfo1.rotation} p3 w=${voInfo3.widthPt}）`);
  vo.close();

  const em = await pdfcore.openEditFromMemory(memBuf, '');
  check(await em.pageCount() === 3, 'openEditFromMemory pageCount=3');
  em.close();

  await expectError(pdfcore.CODE.IO, () => pdfcore.openView(path.join(tmpDir, '不存在.pdf'), '', 0),
    'openView 不存在文件 -> IO');
  await expectError(pdfcore.CODE.IO, () => pdfcore.openEdit(path.join(tmpDir, '不存在.pdf'), ''),
    'openEdit 不存在文件 -> IO');
  const corrupt = path.join(tmpDir, 'corrupt.pdf');
  fs.writeFileSync(corrupt, 'not a pdf');
  await expectError(pdfcore.CODE.CORRUPT, () => pdfcore.openView(corrupt, '', 0),
    'openView 损坏文件 -> CORRUPT');
  await expectError(pdfcore.CODE.CORRUPT, () => pdfcore.openEdit(corrupt, ''),
    'openEdit 损坏文件 -> CORRUPT');

  // ---------- M4：查找 / 文本几何 / 标注 ----------
  const m4 = await pdfcore.openEdit(pdfPath, '');
  const fhits = await m4.findText('Hello', -1, false);
  check(Array.isArray(fhits) && fhits.length === 3, `Edit findText('Hello', -1) 命中 ${fhits.length} 处（预期 3）`);
  check(fhits.every((h) => typeof h.page === 'number' && h.page >= 0 && h.page < 3 &&
      Array.isArray(h.quads) && h.quads.length > 0),
    'Edit findText hits[].page 0-based 且带 quads');
  const fhitsPage0 = await m4.findText('hello', 0, false);
  check(fhitsPage0.length === 1 && fhitsPage0[0].page === 0, 'Edit findText page=0 不区分大小写命中 1 处');
  const fhitsCase = await m4.findText('hello', 0, true);
  check(fhitsCase.length === 0, 'Edit findText caseSensitive=true 不命中小写 hello');
  const fhitsNone = await m4.findText('不存在的文本XYZ', -1, false);
  check(Array.isArray(fhitsNone) && fhitsNone.length === 0, 'Edit findText 无命中返回空数组');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.findText('Hello', 9, false),
    'Edit findText 越界页 -> INVALID_ARG');

  const quadsAll = await m4.getTextQuadsInRects(0);
  check(Array.isArray(quadsAll) && quadsAll.length >= 1 && quadsAll[0].ul && quadsAll[0].lr,
    `Edit getTextQuadsInRects(0) 整页返回 ${quadsAll.length} 个 quad`);
  const quadsSub = await m4.getTextQuadsInRects(0, [{ x: 0, y: 0, w: 300, h: 400 }]);
  check(quadsSub.length === quadsAll.length, 'Edit getTextQuadsInRects 全页矩形与整页一致');
  const quadsEmpty = await m4.getTextQuadsInRects(0, [{ x: 0, y: 0, w: 1, h: 1 }]);
  check(quadsEmpty.length === 0, 'Edit getTextQuadsInRects 空白区域 0 个');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.getTextQuadsInRects(9),
    'Edit getTextQuadsInRects 越界页 -> INVALID_ARG');

  // findText 的 quads 直接回传 AddTextMarkup
  await m4.addTextMarkup(0, fhitsPage0[0].quads, pdfcore.MARKUP.HIGHLIGHT);
  await m4.addTextMarkup(0, [quadsAll[0]], pdfcore.MARKUP.UNDERLINE, { color: { r: 255, g: 0, b: 0 }, opacity: 0.8 });
  await m4.addTextAnnot(0, { x: 40, y: 120 }, '中文便签 note');
  await m4.addFreeText(0, { x: 60, y: 180, w: 200, h: 50 }, '中文 FreeText 123', { fontSizePt: 14, color: 0xff0000 });
  await m4.addInk(0, [{ x: 100, y: 320 }, { x: 140, y: 290 }, { x: 180, y: 320 }, { x: 220, y: 290 }], null,
    { strokeWidthPt: 2 });
  // 两笔画：二维点数组自动拍平并生成 strokeStarts
  await m4.addInk(0, [
    [{ x: 100, y: 360 }, { x: 180, y: 380 }],
    [{ x: 120, y: 390 }, { x: 240, y: 350 }],
  ], null);
  await m4.addShape(0, pdfcore.SHAPE.RECT, { x: 100, y: 420, w: 160, h: 60 }, { strokeWidthPt: 2 });
  await m4.addShape(0, pdfcore.SHAPE.ELLIPSE, { x: 100, y: 490, w: 160, h: 60 });
  check(await m4.isModified() === true, 'M4 标注后 isModified=true');

  const annots = await m4.listAnnotations(0);
  const atypes = annots.map((a) => a.annotType);
  check(annots.length === 8, `listAnnotations(0) 共 8 个注解（got ${annots.length}）`);
  check(atypes.includes(pdfcore.ANNOT_TYPE.HIGHLIGHT) && atypes.includes(pdfcore.ANNOT_TYPE.UNDERLINE),
    'listAnnotations 含 Highlight/Underline（findText quads 回传）');
  check(atypes.includes(pdfcore.ANNOT_TYPE.TEXT) && atypes.includes(pdfcore.ANNOT_TYPE.FREETEXT),
    'listAnnotations 含 Text/FreeText');
  check(atypes.filter((t) => t === pdfcore.ANNOT_TYPE.INK).length === 2, 'listAnnotations 含 2 个 Ink（单笔画 + 多笔画）');
  check(atypes.includes(pdfcore.ANNOT_TYPE.SQUARE) && atypes.includes(pdfcore.ANNOT_TYPE.CIRCLE),
    'listAnnotations 含 Square/Circle（RECT/ELLIPSE）');
  check(annots.every((a) => a.page === 0 && a.rect && typeof a.rect.w === 'number' && typeof a.rect.h === 'number'),
    'listAnnotations 字段完整（page/annotType/rect/content）');
  const textAnnot = annots.find((a) => a.annotType === pdfcore.ANNOT_TYPE.TEXT);
  check(textAnnot && textAnnot.content === '中文便签 note',
    `Text 注解 content UTF-8 往返（got ${textAnnot && textAnnot.content}）`);
  const freeTextAnnot = annots.find((a) => a.annotType === pdfcore.ANNOT_TYPE.FREETEXT);
  check(freeTextAnnot && freeTextAnnot.content === '中文 FreeText 123',
    `FreeText 注解 content UTF-8 往返（got ${freeTextAnnot && freeTextAnnot.content}）`);
  const allAnnots = await m4.listAnnotations(-1);
  check(allAnnots.length === annots.length, 'listAnnotations(-1) 全页总数与单页一致');

  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.addTextMarkup(9, [quadsAll[0]], 0),
    'addTextMarkup 越界页 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.addInk(0, [], null),
    'addInk 空点集 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.addFreeText(0, { x: 0, y: 0, w: 0, h: 10 }, 'x'),
    'addFreeText 宽 0 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.addShape(0, 9, { x: 0, y: 0, w: 10, h: 10 }),
    'addShape shape=9 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.deleteAnnotation(0, 999),
    'deleteAnnotation 越界下标 -> INVALID_ARG');

  // 删除 + Undo 恢复
  const beforeDelete = annots.length;
  await m4.deleteAnnotation(0, beforeDelete - 1);
  check((await m4.listAnnotations(0)).length === beforeDelete - 1, 'deleteAnnotation 后注解少 1 个');
  await m4.undo();
  check((await m4.listAnnotations(0)).length === beforeDelete, 'undo 恢复被删注解');

  // 展平注解（默认 flags=0 矢量烘焙）：注解消失、Undo 可恢复；flags=1 为栅格回退、非法位 INVALID_ARG
  await m4.flattenAnnotations([0], 0);
  check((await m4.listAnnotations(0)).length === 0, `flattenAnnotations([0]) 后注解清空（原 ${beforeDelete} 个）`);
  await expectError(pdfcore.CODE.INVALID_ARG, () => m4.flattenAnnotations([0], 2),
    'flattenAnnotations flags=2（非法位）-> INVALID_ARG');
  await m4.undo();
  check((await m4.listAnnotations(0)).length === beforeDelete, 'undo 恢复展平前的注解');
  const m4Out = path.join(tmpDir, '测试-m4-annot-out.pdf');
  await m4.save(m4Out, { makeBackup: false });
  check(fs.existsSync(m4Out), 'M4 save 生成输出文件');
  m4.close();

  const m4v = await pdfcore.openView(m4Out, '', 0);
  const m4vAnn = await m4v.findText('Hello', -1, false);
  check(m4vAnn.length >= 3, `M4 save 产物可打开且文本仍可搜索（${m4vAnn.length} 处）`);
  m4v.close();

  // ---------- M5：文本框 / 图片 / 水印 / 字体解析 ----------
  const m5 = await pdfcore.openEdit(pdfPath, '');
  const fmBuiltin = await m5.resolveTextFont(0, '', '你好');
  check(fmBuiltin.status === 5 && fmBuiltin.coversAll === true && /^@resolved:/.test(fmBuiltin.token),
    `resolveTextFont('') 内置 -> status=${fmBuiltin.status} token=${fmBuiltin.token}`);
  const fmDoc = await m5.resolveTextFont(0, '@document', '你好测试', { x: 0, y: 0, w: 300, h: 80 });
  check((fmDoc.status === 2 || fmDoc.status === 3) && /^@resolved:/.test(fmDoc.token),
    `resolveTextFont('@document') -> status=${fmDoc.status} token=${fmDoc.token}`);
  const fmApprox = await m5.resolveTextFont(0, '@name:NoSuchFontXYZ123', '你好');
  check(fmApprox.status === 3 && fmApprox.coversAll === true,
    `resolveTextFont('@name:NoSuchFontXYZ123') -> status=${fmApprox.status}（近似替换兜底）`);

  await m5.addTextBox(0, { x: 40, y: 200, w: 260, h: 60 }, 'M5文本框中文 Hello',
    { fontPath: fmBuiltin.token, fontSizePt: 14, color: { r: 0, g: 0, b: 0 }, backgroundRgb: 0xffffcc });
  await m5.addTextBox(0, { x: 40, y: 270, w: 260, h: 50 }, '默认样式文本框');
  await m5.addTextBox(0, { x: 40, y: 330, w: 260, h: 50 }, '@document 复用字体', { fontPath: '@document' });
  check(await m5.isModified() === true, 'addTextBox 后 isModified=true');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m5.addTextBox(0, { x: 40, y: 380, w: 0, h: 50 }, 'x'),
    'addTextBox 宽 0 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m5.addTextBox(0, { x: 40, y: 380, w: 100, h: 50 }, ''),
    'addTextBox 空文本 -> INVALID_ARG');

  const pngPath = path.join(tmpDir, '测试图片.png');
  fs.writeFileSync(pngPath, makePng(32, 32));
  await m5.addImage(0, { x: 200, y: 60, w: 60, h: 60 }, pngPath, 0.8, true);
  await m5.addImage(0, { x: 200, y: 130, w: 60, h: 60 }, pngPath);   // 默认 opacity/keepAspect
  await expectError(pdfcore.CODE.IO, () => m5.addImage(0, { x: 0, y: 0, w: 10, h: 10 }, path.join(tmpDir, '不存在.png')),
    'addImage 文件不存在 -> IO');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m5.addImage(0, { x: 0, y: 0, w: 0, h: 10 }, pngPath),
    'addImage 宽 0 -> INVALID_ARG');

  await m5.addWatermark({ text: '水印M5测试', opacity: 0.25, rotationDeg: -30 });
  await m5.addWatermark({ text: '第一行\n第二行', rotationDeg: 0 });
  await m5.addWatermark({ imgPath: pngPath, opacity: 0.4, rotationDeg: 20, tile: true, scale: 0.2 }, [0]);
  await expectError(pdfcore.CODE.INVALID_ARG, () => m5.addWatermark({ text: 'x', imgPath: pngPath }),
    'addWatermark text+img 同时给 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m5.addWatermark({}),
    'addWatermark 无 text/img -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m5.addWatermark({ text: 'x' }, [9]),
    'addWatermark 越界页 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m5.addWatermark(null),
    'addWatermark style=null -> INVALID_ARG');

  const m5Out = path.join(tmpDir, '测试-m5-content-out.pdf');
  await m5.save(m5Out, { makeBackup: false });
  check(fs.existsSync(m5Out), 'M5 save 生成输出文件');
  const m5Raw = fs.readFileSync(m5Out);
  check(m5Raw.includes('/ImScM5_'), 'M5 产物含图片 XObject（/ImScM5_）');
  m5.close();

  const m5v = await pdfcore.openView(m5Out, '', 0);
  const m5WmHits = await m5v.findText('水印M5测试', -1, false);
  check(m5WmHits.length >= 3, `水印文字保存后可搜索（${m5WmHits.length} 处，预期 >=3）`);
  const m5LineHits = await m5v.findText('第一行', -1, false);
  check(m5LineHits.length >= 3, `多行水印第一行可搜索（${m5LineHits.length} 处）`);
  const m5TbHits = await m5v.findText('默认样式文本框', -1, false);
  check(m5TbHits.length >= 1, `默认样式文本框保存后可搜索（${m5TbHits.length} 处）`);
  const m5DocHits = await m5v.findText('@document', -1, false);
  check(m5DocHits.length >= 1, `@document 复用字体文本框保存后可搜索（${m5DocHits.length} 处）`);
  m5v.close();

  // ---------- M7：脱敏 / 改字 / 优化 / 密码 ----------
  const m7 = await pdfcore.openEdit(pdfPath, '');
  check(await m7.pageCount() === 3, 'M7 openEdit pageCount=3');
  const m7Hits = await m7.findText('Hello', 0, false);
  check(m7Hits.length >= 1 && m7Hits[0].quads.length > 0,
    `M7 findText('Hello') 命中 ${m7Hits.length} 处`);
  await m7.redactQuads(0, m7Hits[0].quads);
  check((await m7.findText('Hello', 0, false)).length === 0, 'redactQuads 删除第 0 页 Hello');
  check((await m7.findText('Hello', 1, false)).length >= 1, 'redactQuads 保留第 1 页 Hello');
  await m7.undo();
  check((await m7.findText('Hello', 0, false)).length >= 1, 'undo 恢复 redactQuads 前文本');

  await m7.redactRects(0, [{ x: 20, y: 15, w: 280, h: 60 }], { fillRgb: 0xff0000, fill: true });
  check((await m7.findText('Hello', 0, false)).length === 0, 'redactRects 删除第 0 页 Hello');
  await m7.undo();
  check((await m7.findText('Hello', 0, false)).length >= 1, 'undo 恢复 redactRects 前文本');

  await m7.redactSearchText('scPdf', -1, null);
  check((await m7.findText('scPdf', -1, false)).length === 0, 'redactSearchText 全页删除 scPdf');
  await m7.undo();
  check((await m7.findText('scPdf', -1, false)).length >= 1, 'undo 恢复 redactSearchText 前文本');

  await m7.replaceText(0, 'Hello', 'World', null);
  check((await m7.findText('Hello', 0, false)).length === 0 &&
    (await m7.findText('World', 0, false)).length === 1,
    'replaceText Hello -> World（旧词 0 命中、新词 1 命中）');
  await m7.undo();
  check((await m7.findText('Hello', 0, false)).length >= 1, 'undo 恢复 replaceText 前文本');
  await m7.replaceText(0, 'Hello', 'World', { fontSizePt: 14, color: { r: 0, g: 0, b: 0 } });
  check((await m7.findText('World', 0, false)).length === 1, 'replaceText 带 style 生效');
  await m7.undo();

  await expectError(pdfcore.CODE.INVALID_ARG, () => m7.replaceText(9, 'Hello', 'X', null),
    'M7 replaceText 越界页 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m7.redactRects(0, [], null),
    'M7 redactRects 空数组 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m7.redactSearchText('Hello', 9, null),
    'M7 redactSearchText 越界页 -> INVALID_ARG');

  await m7.optimize({ maxImageDpi: 150, jpegQuality: 80, removeMetadata: true });
  check(await m7.pageCount() === 3 && (await m7.findText('Hello', -1, false)).length >= 3,
    'optimize 后页数/文本不变');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m7.optimize({ maxImageDpi: -1 }),
    'M7 optimize maxImageDpi=-1 -> INVALID_ARG');
  await expectError(pdfcore.CODE.INVALID_ARG, () => m7.optimize({ jpegQuality: 101 }),
    'M7 optimize jpegQuality=101 -> INVALID_ARG');
  await m7.undo();

  await expectError(pdfcore.CODE.INVALID_ARG, () => m7.setPasswords('u', '', 3900),
    'M7 setPasswords owner 空 -> INVALID_ARG');
  await m7.setPasswords('userpw', 'ownerpw', 3900);
  const m7Out = path.join(tmpDir, '测试-m7-out.pdf');
  await m7.save(m7Out, { makeBackup: false });
  check(fs.existsSync(m7Out), 'M7 save（KEEP 沿用 SetPasswords）生成输出文件');
  m7.close();
  await expectError(pdfcore.CODE.PASSWORD, () => pdfcore.openEdit(m7Out, ''),
    'M7 加密产物无密码打开 -> PASSWORD');
  await expectError(pdfcore.CODE.BAD_PASSWORD, () => pdfcore.openEdit(m7Out, 'wrongpw'),
    'M7 加密产物错密码打开 -> BAD_PASSWORD');
  const m7Open = await pdfcore.openEdit(m7Out, 'userpw');
  check(await m7Open.pageCount() === 3, 'M7 加密产物用 userpw 可打开且页数=3');
  m7Open.close();

  try { fs.rmSync(tmpDir, { recursive: true, force: true }); } catch (_) {}

  console.log(`\n${passed} passed, ${failed} failed`);
  if (failed) process.exit(1);
  console.log('ALL OK');
}

main().catch((e) => {
  console.error('UNEXPECTED ERROR:', e && e.stack ? e.stack : e);
  process.exit(1);
});
