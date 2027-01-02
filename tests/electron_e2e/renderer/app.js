'use strict';

// 极简渲染/交互层：真实 Electron 窗口内 Canvas 渲染 + overlay 脱敏框选 + 撤销/重做/保存。
const $ = (id) => document.getElementById(id);

const view = $('view');
const overlay = $('overlay');
const statusEl = $('status');
const pageLabel = $('pageLabel');

let pageCount = 0;
let page = 0;
let editable = false;
let busy = false;
let canUndo = false;
let canRedo = false;
let pageInfo = null;
let redactMode = false;
let dragStart = null;
let redactRect = null; // 页面显示坐标 pt

function setStatus(s) {
  statusEl.textContent = s;
}

function call(method, ...args) {
  return window.scpdf.call(method, ...args);
}

function refreshButtons() {
  $('btnUndo').disabled = busy || !editable || !canUndo;
  $('btnRedo').disabled = busy || !editable || !canRedo;
  $('btnRedact').disabled = busy || !pageCount || !editable;
  $('btnSave').disabled = busy || !editable;
  $('btnRedact').textContent = redactMode ? '退出脱敏框选' : '框选脱敏区域';
  pageLabel.textContent = pageCount ? `${page + 1} / ${pageCount}` : '未打开';
}

async function refreshState() {
  const st = await call('state');
  pageCount = st.pageCount;
  canUndo = !!st.canUndo;
  canRedo = !!st.canRedo;
  refreshButtons();
  return st;
}

function paintOverlay() {
  const ctx = overlay.getContext('2d');
  ctx.clearRect(0, 0, overlay.width, overlay.height);
  if (!pageInfo || !redactRect || redactRect.w <= 0 || redactRect.h <= 0) return;
  const sx = overlay.width / pageInfo.widthPt;
  const sy = overlay.height / pageInfo.heightPt;
  const x = redactRect.x * sx;
  const y = redactRect.y * sy;
  const w = redactRect.w * sx;
  const h = redactRect.h * sy;
  ctx.fillStyle = 'rgba(220, 38, 38, 0.18)';
  ctx.fillRect(x, y, w, h);
  ctx.strokeStyle = '#dc2626';
  ctx.setLineDash([6, 4]);
  ctx.strokeRect(x, y, w, h);
  ctx.setLineDash([]);
}

async function render() {
  if (!pageCount) return;
  const info = await call('pageInfo', page);
  pageInfo = info;
  const width = Math.max(1, Math.round(info.widthPt));
  const height = Math.max(1, Math.round(info.heightPt));
  const img = await call('render', page, width, height);
  view.width = img.width;
  view.height = img.height;
  const bytes = img.data instanceof Uint8Array ? img.data : new Uint8Array(img.data);
  const pixels = new Uint8ClampedArray(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  let src = pixels;
  if (img.stride && img.stride !== img.width * 4) {
    const packed = new Uint8ClampedArray(img.width * img.height * 4);
    for (let y = 0; y < img.height; y += 1) {
      packed.set(pixels.subarray(y * img.stride, y * img.stride + img.width * 4), y * img.width * 4);
    }
    src = packed;
  }
  view.getContext('2d').putImageData(new ImageData(src, img.width, img.height), 0, 0);
  overlay.width = img.width;
  overlay.height = img.height;
  redactRect = null;
  dragStart = null;
  paintOverlay();
  refreshButtons();
}

async function run(task) {
  if (busy) return;
  busy = true;
  refreshButtons();
  try {
    await task();
  } catch (e) {
    setStatus(`错误: ${e && e.code ? `[${e.code}] ` : ''}${e && e.message ? e.message : e}`);
  } finally {
    busy = false;
    refreshButtons();
  }
}

function openFile() {
  return run(async () => {
    const file = await window.scpdf.pickFile();
    if (!file) return;
    const r = await call('open', file);
    pageCount = r.pageCount;
    page = 0;
    editable = !!r.editable;
    redactMode = false;
    await refreshState();
    await render();
    setStatus(`已打开（${r.engine}${editable ? '，可编辑' : '，只读'}），共 ${pageCount} 页`);
  });
}

function undo() {
  return run(async () => {
    const r = await call('undo');
    pageCount = r.pageCount;
    if (page >= pageCount) page = Math.max(0, pageCount - 1);
    await refreshState();
    await render();
    setStatus('已撤销');
  });
}

function redo() {
  return run(async () => {
    const r = await call('redo');
    pageCount = r.pageCount;
    if (page >= pageCount) page = Math.max(0, pageCount - 1);
    await refreshState();
    await render();
    setStatus('已重做');
  });
}

function toggleRedact() {
  redactMode = !redactMode;
  if (!redactMode) {
    redactRect = null;
    dragStart = null;
    paintOverlay();
  }
  refreshButtons();
  setStatus(redactMode ? '脱敏框选：在页面上拖拽选区，松手即执行脱敏（可撤销）' : '已退出脱敏框选');
}

function saveAs() {
  return run(async () => {
    const out = await window.scpdf.saveFile(`scpdf-e2e-${Date.now()}.pdf`);
    if (!out) return;
    const r = await call('save', out);
    await refreshState();
    setStatus(`已保存：${r.saved}`);
  });
}

function eventPt(e) {
  const r = overlay.getBoundingClientRect();
  const px = (e.clientX - r.left) * overlay.width / Math.max(1, r.width);
  const py = (e.clientY - r.top) * overlay.height / Math.max(1, r.height);
  return {
    px,
    py,
    ptX: pageInfo ? px / overlay.width * pageInfo.widthPt : 0,
    ptY: pageInfo ? py / overlay.height * pageInfo.heightPt : 0,
  };
}

overlay.addEventListener('mousedown', (e) => {
  if (e.button !== 0 || !redactMode || !pageInfo || busy) return;
  const p = eventPt(e);
  dragStart = p;
  redactRect = { x: p.ptX, y: p.ptY, w: 0, h: 0 };
  e.preventDefault();
});

window.addEventListener('mousemove', (e) => {
  if (!dragStart || !redactMode) return;
  const p = eventPt(e);
  redactRect = {
    x: Math.min(dragStart.ptX, p.ptX),
    y: Math.min(dragStart.ptY, p.ptY),
    w: Math.abs(p.ptX - dragStart.ptX),
    h: Math.abs(p.ptY - dragStart.ptY),
  };
  paintOverlay();
});

window.addEventListener('mouseup', () => {
  if (!dragStart || !redactMode) return;
  const rect = redactRect;
  dragStart = null;
  if (!rect || rect.w < 1 || rect.h < 1) {
    redactRect = null;
    paintOverlay();
    return;
  }
  redactRect = null;
  paintOverlay();
  run(async () => {
    await call('redactRect', page, rect, { fillRgb: 0x000000, fill: true });
    await refreshState();
    await render();
    setStatus(`已脱敏（页 ${page + 1}），可撤销`);
  });
});

$('btnOpen').addEventListener('click', openFile);
$('btnUndo').addEventListener('click', undo);
$('btnRedo').addEventListener('click', redo);
$('btnRedact').addEventListener('click', toggleRedact);
$('btnSave').addEventListener('click', saveAs);

refreshButtons();
