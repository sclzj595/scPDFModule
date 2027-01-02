#!/usr/bin/env node
'use strict';

// Electron 真实进程自动化回归（Windows，Playwright _electron 驱动）：
// 启动真实 Electron 主进程 + preload + renderer + utilityProcess（N-API 插件）
// 的 tests/electron_e2e 应用，走完整 打开 → Canvas 渲染 → 就地改字（段落回流）→
// 界面拖拽脱敏 → 撤销/重做 → 另存为 → 重开校验 链路。
//
// 用法:
//   node tests/smoke_electron_app.cjs [--sdk dist/scpdf-sdk-electron-win-x64]
//        [--electron <electron.exe 路径>] [--app tests/electron_e2e]
//
// 依赖:
//   - Electron 可执行文件：--electron / 环境变量 SCPDF_ELECTRON_EXE /
//     build/electron-dist/electron.exe / 示例 node_modules/electron/dist/electron.exe
//   - Playwright：本地 require('playwright') 或全局 npm 目录（%APPDATA%/npm/node_modules/playwright）

const fs = require('fs');
const os = require('os');
const path = require('path');

const REPO_ROOT = path.resolve(__dirname, '..');

function parseArgs(argv) {
  const out = {
    sdk: path.join(REPO_ROOT, 'dist', 'scpdf-sdk-electron-win-x64'),
    electron: process.env.SCPDF_ELECTRON_EXE || '',
    app: path.join(REPO_ROOT, 'tests', 'electron_e2e'),
  };
  for (let i = 0; i < argv.length; i += 1) {
    const a = argv[i];
    if (a === '--sdk' && argv[i + 1]) out.sdk = path.resolve(argv[++i]);
    else if (a === '--electron' && argv[i + 1]) out.electron = path.resolve(argv[++i]);
    else if (a === '--app' && argv[i + 1]) out.app = path.resolve(argv[++i]);
  }
  return out;
}

function findElectron(explicit) {
  const candidates = [];
  if (explicit) candidates.push(explicit);
  candidates.push(path.join(REPO_ROOT, 'build', 'electron-dist', 'electron.exe'));
  candidates.push(path.join(REPO_ROOT, 'sdk', 'electron', 'js', 'examples', 'vue3-viewer',
    'node_modules', 'electron', 'dist', 'electron.exe'));
  for (const p of candidates) {
    if (p && fs.existsSync(p)) return p;
  }
  return '';
}

function loadPlaywright() {
  const candidates = ['playwright', 'playwright-core'];
  if (process.env.APPDATA) {
    candidates.push(path.join(process.env.APPDATA, 'npm', 'node_modules', 'playwright'));
    candidates.push(path.join(process.env.APPDATA, 'npm', 'node_modules', 'playwright-core'));
  }
  for (const c of candidates) {
    try {
      // eslint-disable-next-line global-require, import/no-dynamic-require
      const pw = require(c);
      if (pw && pw._electron) return pw;
    } catch (_) { /* try next */ }
  }
  return null;
}

// ---------------------------------------------------------------------------
// 最小 PDF 生成（2 页 Helvetica 文本；无需第三方依赖）
// ---------------------------------------------------------------------------
function buildPdf(pages) {
  const n = pages.length;
  const pageIds = [];
  const contentIds = [];
  for (let i = 0; i < n; i += 1) {
    pageIds.push(3 + i * 2);
    contentIds.push(4 + i * 2);
  }
  const fontId = 3 + n * 2;
  const objs = [];
  objs.push(Buffer.from('<< /Type /Catalog /Pages 2 0 R >>'));
  objs.push(Buffer.from(`<< /Type /Pages /Kids [${pageIds.map((id) => `${id} 0 R`).join(' ')}] /Count ${n} >>`));
  for (let i = 0; i < n; i += 1) {
    const lines = pages[i].lines;
    const parts = [];
    for (const [text, x, y, size] of lines) {
      const esc = text.replace(/\\/g, '\\\\').replace(/\(/g, '\\(').replace(/\)/g, '\\)');
      parts.push(`BT /F1 ${size} Tf ${x} ${y} Td (${esc}) Tj ET`);
    }
    const content = Buffer.from(parts.join('\n'), 'latin1');
    objs.push(Buffer.from(`<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 ${fontId} 0 R >> >> /Contents ${contentIds[i]} 0 R >>`));
    objs.push(Buffer.concat([
      Buffer.from(`<< /Length ${content.length} >>\nstream\n`), content, Buffer.from('\nendstream'),
    ]));
  }
  objs.push(Buffer.from('<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>'));

  const chunks = [Buffer.from('%PDF-1.4\n', 'latin1')];
  const offsets = [];
  let len = chunks[0].length;
  for (let i = 0; i < objs.length; i += 1) {
    offsets.push(len);
    const head = Buffer.from(`${i + 1} 0 obj\n`, 'latin1');
    const tail = Buffer.from('\nendobj\n', 'latin1');
    chunks.push(head, objs[i], tail);
    len += head.length + objs[i].length + tail.length;
  }
  let xref = `xref\n0 ${objs.length + 1}\n0000000000 65535 f \n`;
  for (const off of offsets) xref += `${String(off).padStart(10, '0')} 00000 n \n`;
  xref += `trailer\n<< /Size ${objs.length + 1} /Root 1 0 R >>\nstartxref\n${len}\n%%EOF\n`;
  chunks.push(Buffer.from(xref, 'latin1'));
  return Buffer.concat(chunks);
}

let PASS = 0;
let FAIL = 0;
function check(cond, msg) {
  if (cond) {
    PASS += 1;
    console.log(`ok: ${msg}`);
  } else {
    FAIL += 1;
    console.log(`FAIL: ${msg}`);
  }
}
function expectEq(actual, expected, msg) {
  check(actual === expected, `${msg} (got ${JSON.stringify(actual)}, want ${JSON.stringify(expected)})`);
}
function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}
async function waitUntil(fn, timeoutMs, label) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    let v = false;
    try { v = await fn(); } catch (_) { v = false; }
    if (v) return true;
    if (Date.now() > deadline) {
      console.log(`  wait timeout: ${label}`);
      return false;
    }
    await sleep(100);
  }
}

function hitBox(hit) {
  let minX = Infinity; let minY = Infinity; let maxX = -Infinity; let maxY = -Infinity;
  for (const q of hit.quads || []) {
    for (const p of [q.ul, q.ur, q.ll, q.lr]) {
      minX = Math.min(minX, p.x); minY = Math.min(minY, p.y);
      maxX = Math.max(maxX, p.x); maxY = Math.max(maxY, p.y);
    }
  }
  return { x: minX, y: minY, w: maxX - minX, h: maxY - minY };
}

// 真实 Electron 进程加载打包后的 Vue3 示例（dist SDK 内 js/examples/vue3-viewer）：
// 验证示例自身（Vue 全局构建 + preload + utilityProcess worker）能打开 PDF 并在 Canvas 渲染。
async function runVueExampleSmoke(pw, electronExe, sdkDir, pdfPath) {
  console.log('== Electron + Vue3 示例冒烟 ==');
  const exampleDir = path.join(sdkDir, 'js', 'examples', 'vue3-viewer');
  const vueJs = path.join(exampleDir, 'node_modules', 'vue', 'dist', 'vue.global.js');
  if (!fs.existsSync(vueJs)) {
    console.log(`skip: Vue3 示例未安装 vue（在 ${exampleDir} 执行 npm install --omit=dev 后重跑）`);
    return;
  }
  const env = { ...process.env };
  delete env.ELECTRON_RUN_AS_NODE;
  delete env.NODE_OPTIONS;
  const app = await pw._electron.launch({
    executablePath: electronExe,
    args: [exampleDir, '--no-sandbox', '--disable-gpu'],
    env,
    timeout: 60000,
  });
  try {
    const page = await app.firstWindow({ timeout: 30000 });
    const errs = [];
    page.on('console', (m) => { if (m.type() === 'error') errs.push(m.text()); });
    page.on('pageerror', (e) => errs.push(`pageerror: ${e.message}`));
    await page.waitForSelector('button', { timeout: 15000 });
    await app.evaluate(({ dialog }, p) => {
      dialog.showOpenDialog = async () => ({ canceled: false, filePaths: [p] });
    }, pdfPath);
    await page.click('button:has-text("打开 PDF")');
    const opened = await waitUntil(async () => page.evaluate(() => {
      const st = document.querySelector('.status');
      const c = document.querySelector('canvas:not(.overlay)');
      return !!st && st.textContent.startsWith('已打开') && c && c.width > 300 && c.height > 150;
    }), 30000, 'vue example open+render');
    check(opened, 'Vue3 示例点击「打开 PDF」后完成渲染');
    const status = ((await page.textContent('.status')) || '').trim();
    check(status.startsWith('已打开'), `Vue3 示例状态栏显示已打开（${status}）`);
    const ink = await page.evaluate(() => {
      const c = document.querySelector('canvas:not(.overlay)');
      const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
      let n = 0;
      for (let i = 0; i < d.length; i += 4 * 13) {
        if (d[i] < 200 || d[i + 1] < 200 || d[i + 2] < 200) n += 1;
      }
      return { w: c.width, h: c.height, ink: n };
    });
    check(ink.w >= 612 && ink.h >= 792 && ink.ink > 60,
      `Vue3 示例 Canvas 按页尺寸渲染有墨迹（${ink.w}x${ink.h}, ink=${ink.ink}）`);
    check(errs.length === 0, `Vue3 示例无 console error / pageerror（${errs.length} 条${errs.length ? `: ${errs[0]}` : ''}）`);
  } finally {
    try { await app.close(); } catch (_) { /* ignore */ }
  }
}

async function main() {
  const args = parseArgs(process.argv.slice(2));
  if (!fs.existsSync(path.join(args.sdk, 'addon', 'scpdf_addon.node'))) {
    throw new Error(`SDK 目录无效（缺 addon/scpdf_addon.node）: ${args.sdk}`);
  }
  const electronExe = findElectron(args.electron);
  if (!electronExe) {
    throw new Error('找不到 Electron 可执行文件：请用 --electron 或 SCPDF_ELECTRON_EXE 指定（可解压 Electron win32-x64 包到 build/electron-dist/）');
  }
  const pw = loadPlaywright();
  if (!pw || !pw._electron) {
    throw new Error('找不到 Playwright（需要含 _electron 的 playwright/playwright-core，可全局 npm i -g playwright）');
  }
  if (!fs.existsSync(path.join(args.app, 'main.cjs'))) {
    throw new Error(`测试应用不存在: ${args.app}`);
  }

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'scpdf_e2e_'));
  const pdfPath = path.join(tmpDir, 'input.pdf');
  const outPath = path.join(tmpDir, 'output.pdf');
  const pages = [
    {
      lines: [
        ['Invoice E2E SECRET', 72, 700, 14],
        ['Second line for inline edit', 72, 680, 12],
        ['Third line tail stays put', 72, 662, 12],
        ['Next paragraph body line', 72, 540, 12],
      ],
    },
    { lines: [['Page two text', 72, 700, 12]] },
  ];
  fs.writeFileSync(pdfPath, buildPdf(pages));

  console.log(`electron: ${electronExe}`);
  console.log(`sdk:      ${args.sdk}`);
  console.log(`app:      ${args.app}`);

  // 宿主若带 ELECTRON_RUN_AS_NODE=1（如 WorkBuddy/VS Code 终端）会让 electron.exe 退化成纯 Node，
  // 启动真实窗口前必须剔除；NODE_OPTIONS 的宿主注入 shim 也不应带入被测 Electron 进程。
  const childEnv = {
    ...process.env,
    SCPDF_SDK_DIR: args.sdk,
    ELECTRON_DISABLE_SECURITY_WARNINGS: '1',
  };
  delete childEnv.ELECTRON_RUN_AS_NODE;
  delete childEnv.NODE_OPTIONS;

  const electronApp = await pw._electron.launch({
    executablePath: electronExe,
    args: [args.app, '--no-sandbox', '--disable-gpu'],
    env: childEnv,
    timeout: 60000,
  });

  const consoleErrors = [];
  let page;
  try {
    page = await electronApp.firstWindow({ timeout: 30000 });
    page.on('console', (m) => {
      if (m.type() === 'error') consoleErrors.push(m.text());
    });
    page.on('pageerror', (e) => consoleErrors.push(`pageerror: ${e.message}`));
    await page.waitForSelector('#btnOpen', { timeout: 15000 });

    const call = (method, ...a) => page.evaluate(
      ([m, list]) => window.scpdf.call(m, ...list), [method, a]);
    const findHits = async (text, pg = -1) => {
      const hits = await call('findText', text, pg);
      return Array.isArray(hits) ? hits : [];
    };
    const findBox = async (text, pg = 0) => {
      const hits = await findHits(text, pg);
      return hits.length ? hitBox(hits[0]) : null;
    };
    const canvasInk = () => page.evaluate(() => {
      const c = document.getElementById('view');
      const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data;
      let ink = 0;
      for (let i = 0; i < d.length; i += 4 * 13) {
        if (d[i] < 200 || d[i + 1] < 200 || d[i + 2] < 200) ink += 1;
      }
      return { w: c.width, h: c.height, ink };
    });
    const regionDark = (ptBox, pageW = 612, pageH = 792) => page.evaluate(([b, pw, ph]) => {
      const c = document.getElementById('view');
      const sx = c.width / pw;
      const sy = c.height / ph;
      const x0 = Math.max(0, Math.floor(b.x * sx));
      const y0 = Math.max(0, Math.floor(b.y * sy));
      const x1 = Math.min(c.width, Math.ceil((b.x + b.w) * sx));
      const y1 = Math.min(c.height, Math.ceil((b.y + b.h) * sy));
      const d = c.getContext('2d').getImageData(x0, y0, Math.max(1, x1 - x0), Math.max(1, y1 - y0)).data;
      let dark = 0; let total = 0;
      for (let i = 0; i < d.length; i += 4) {
        total += 1;
        if (d[i] < 60 && d[i + 1] < 60 && d[i + 2] < 60) dark += 1;
      }
      return total ? dark / total : 0;
    }, [ptBox, pageW, pageH]);

    // 主进程对话框打桩：指向临时 PDF / 输出文件
    await electronApp.evaluate(({ dialog }, paths) => {
      dialog.showOpenDialog = async () => ({ canceled: false, filePaths: [paths.pdf] });
      dialog.showSaveDialog = async () => ({ canceled: false, filePath: paths.out });
    }, { pdf: pdfPath, out: outPath });

    // ---- 1) 界面点击打开 + Canvas 渲染 ----
    console.log('== Electron 打开与渲染 ==');
    await page.click('#btnOpen');
    const opened = await waitUntil(async () => page.evaluate(() => {
      const st = document.getElementById('status').textContent;
      return st.startsWith('已打开') && document.getElementById('pageLabel').textContent.trim() === '1 / 2';
    }), 30000, 'open status');
    check(opened, '点击「打开 PDF」后状态为已打开且页码 1 / 2');
    const statusText = await page.textContent('#status');
    check(statusText.includes('可编辑'), `主进程 → worker 打开文档并可编辑（${statusText}）`);
    await waitUntil(async () => (await canvasInk()).ink > 60, 15000, 'canvas ink');
    const ink0 = await canvasInk();
    expectEq(ink0.w, 612, 'Canvas 宽度 = 页面宽 612pt');
    expectEq(ink0.h, 792, 'Canvas 高度 = 页面高 792pt');
    check(ink0.ink > 60, `Canvas 渲染出文本墨迹（采样墨点 ${ink0.ink}）`);
    const st0 = await call('state');
    expectEq(st0.pageCount, 2, 'worker state 页数 = 2');

    // ---- 2) M7 就地改字 + 段落回流（经 utilityProcess → addon → DLL）----
    console.log('== Electron 就地改字与段落回流 ==');
    const line2Hits = await findHits('Second line for inline edit', 0);
    expectEq(line2Hits.length, 1, 'findText 命中第二行');
    const thirdBefore = await findBox('Third line tail stays put', 0);
    check(thirdBefore !== null, '改字前第三行可定位');
    const line2Box = line2Hits.length ? hitBox(line2Hits[0]) : null;
    const editState = await call('commitInlineText', 0, line2Box,
      'Second line for inline edit with extra words that wrap to a new line');
    check(editState && editState.canUndo === true, 'commitInlineText 成功且产生 1 步可撤销');
    expectEq((await findHits('extra words that wrap', 0)).length, 1, '加长后的换行文本可搜');
    const thirdAfter = await findBox('Third line tail stays put', 0);
    check(thirdAfter !== null && thirdBefore !== null && (thirdAfter.y - thirdBefore.y) > 10,
      `同段第三行随回流下移（Δy=${thirdAfter && thirdBefore ? (thirdAfter.y - thirdBefore.y).toFixed(2) : 'n/a'}）`);
    const pageText = (await call('getTextInRect', 0, null)) || '';
    check(pageText.replace(/\s+/g, ' ').includes('Second line for inline edit with extra words'),
      `getTextInRect 整页含改写后的第二行（${JSON.stringify(pageText.slice(0, 90))}）`);
    const undoState = await call('undo');
    expectEq(undoState.canUndo, false, 'worker undo 后无剩余撤销步');
    expectEq((await findHits('extra words that wrap', 0)).length, 0, 'undo 后新增文本消失');
    const thirdRestored = await findBox('Third line tail stays put', 0);
    check(thirdRestored !== null && Math.abs(thirdRestored.y - thirdBefore.y) < 0.6, 'undo 后第三行回到原位');

    // ---- 3) 界面拖拽框选脱敏 + 撤销/重做 ----
    console.log('== Electron 界面框选脱敏与撤销/重做 ==');
    await page.click('#btnRedact');
    const redactHint = await page.textContent('#status');
    check(redactHint.includes('脱敏框选'), '点击「框选脱敏区域」进入框选模式');
    const secretBefore = await findBox('SECRET', 0);
    check(secretBefore !== null, '脱敏前 SECRET 可定位');
    const ovBox = await page.locator('#overlay').boundingBox();
    check(ovBox && ovBox.width > 100, `overlay 画布可见（${ovBox ? `${ovBox.width}x${ovBox.height}` : 'null'}）`);
    const sx = ovBox.width / 612;
    const sy = ovBox.height / 792;
    const x0 = ovBox.x + Math.max(0, secretBefore.x - 3) * sx;
    const y0 = ovBox.y + Math.max(0, secretBefore.y - 3) * sy;
    const x1 = ovBox.x + (secretBefore.x + secretBefore.w + 3) * sx;
    const y1 = ovBox.y + (secretBefore.y + secretBefore.h + 3) * sy;
    await page.mouse.move(x0, y0);
    await page.mouse.down();
    await page.mouse.move(x1, y1, { steps: 6 });
    await page.mouse.up();
    const redacted = await waitUntil(async () => page.evaluate(() => document.getElementById('status').textContent.includes('已脱敏')), 20000, 'redact status');
    check(redacted, '松手后执行脱敏并刷新状态');
    expectEq((await findHits('SECRET', 0)).length, 0, '脱敏后 SECRET 0 命中');
    expectEq((await findHits('Second line for inline edit', 0)).length, 1, '脱敏只影响选区，其它文本保留');
    const darkAfterRedact = await regionDark(secretBefore);
    check(darkAfterRedact > 0.5, `脱敏区域 Canvas 渲染为黑块（dark=${darkAfterRedact.toFixed(2)}）`);
    const undoEnabled = await page.evaluate(() => !document.getElementById('btnUndo').disabled);
    check(undoEnabled, '脱敏后界面「撤销」按钮可用');

    await page.click('#btnUndo');
    await waitUntil(async () => page.evaluate(() => document.getElementById('status').textContent === '已撤销'), 15000, 'undo status');
    expectEq((await findHits('SECRET', 0)).length, 1, '界面撤销恢复 SECRET');
    const darkAfterUndo = await regionDark(secretBefore);
    check(darkAfterUndo < 0.2, `撤销后 Canvas 不再黑块（dark=${darkAfterUndo.toFixed(2)}）`);
    await page.click('#btnRedo');
    await waitUntil(async () => page.evaluate(() => document.getElementById('status').textContent === '已重做'), 15000, 'redo status');
    expectEq((await findHits('SECRET', 0)).length, 0, '界面重做再次删除 SECRET');

    // ---- 4) 界面另存为 + 重开校验 ----
    console.log('== Electron 另存为与重开校验 ==');
    await page.click('#btnSave');
    const saved = await waitUntil(async () => {
      if (!fs.existsSync(outPath)) return false;
      const size = fs.statSync(outPath).size;
      const st = await page.evaluate(() => document.getElementById('status').textContent);
      return size > 1000 && st.startsWith('已保存');
    }, 20000, 'save file');
    check(saved, `另存为落盘（${fs.existsSync(outPath) ? fs.statSync(outPath).size : 0} bytes）`);
    const head = fs.existsSync(outPath) ? fs.readFileSync(outPath).subarray(0, 5).toString('latin1') : '';
    expectEq(head, '%PDF-', '输出文件 PDF 头正确');
    const saveStatus = await page.textContent('#status');
    check(saveStatus.includes(outPath) || saveStatus.startsWith('已保存'), '状态显示已保存路径');

    // 对话框改指向另存文件，界面再次打开校验
    await electronApp.evaluate(({ dialog }, out) => {
      dialog.showOpenDialog = async () => ({ canceled: false, filePaths: [out] });
    }, outPath);
    await page.click('#btnOpen');
    const reopened = await waitUntil(async () => page.evaluate(() => {
      const st = document.getElementById('status').textContent;
      return st.startsWith('已打开') && document.getElementById('pageLabel').textContent.trim() === '1 / 2';
    }), 30000, 'reopen saved');
    check(reopened, '界面重开另存文件成功');
    expectEq((await findHits('SECRET', 0)).length, 0, '重开后脱敏结果持久化（SECRET 仍为 0 命中）');
    expectEq((await findHits('Third line tail stays put', 0)).length, 1, '重开后其它文本仍在');
    expectEq((await findHits('Page two text', 1)).length, 1, '重开后第 2 页文本可搜');
    await waitUntil(async () => (await canvasInk()).ink > 60, 15000, 'reopen ink');
    const inkReopen = await canvasInk();
    check(inkReopen.ink > 60, `重开后 Canvas 渲染正常（墨点 ${inkReopen.ink}）`);

    // ---- 5) 无渲染进程错误 ----
    console.log('== Electron 控制台错误检查 ==');
    const errs = consoleErrors.filter((s) => !/Autofill\./i.test(s));
    check(errs.length === 0, `renderer 无 console error / pageerror（${errs.length} 条${errs.length ? `: ${errs[0]}` : ''}）`);
  } finally {
    try { await electronApp.close(); } catch (_) { /* ignore */ }
  }

  await runVueExampleSmoke(pw, electronExe, args.sdk, pdfPath);

  console.log(`\n${PASS} passed, ${FAIL} failed`);
  if (FAIL) process.exit(1);
  console.log('ALL OK');
}

main().catch((e) => {
  console.error('FATAL:', e && e.stack ? e.stack : e);
  process.exit(1);
});
