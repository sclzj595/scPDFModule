'use strict';

// Electron 端到端回归测试应用（tests/electron_e2e）：
// 真实 Electron 主进程 + preload + renderer + utilityProcess worker（N-API 插件）全链路，
// 由 tests/smoke_electron_app.cjs 通过 Playwright _electron 启动并驱动。
const { app, BrowserWindow, dialog, ipcMain, utilityProcess } = require('electron');
const path = require('path');

let win = null;
let worker = null;
let seq = 1;
const pending = new Map();

function startWorker() {
  const sdk = process.env.SCPDF_SDK_DIR;
  if (!sdk) throw new Error('SCPDF_SDK_DIR 未设置');
  worker = utilityProcess.fork(path.join(__dirname, 'worker.cjs'), [], {
    stdio: 'inherit',
    env: process.env,
  });
  worker.on('message', (msg) => {
    const p = pending.get(msg.id);
    if (!p) return;
    pending.delete(msg.id);
    if (msg.error) {
      const err = new Error(msg.error.message || 'scPdf error');
      err.code = msg.error.code;
      p.reject(err);
    } else {
      p.resolve(msg.result);
    }
  });
  worker.on('exit', (code) => {
    worker = null;
    for (const p of pending.values()) p.reject(new Error(`scpdf worker 退出 (code=${code})`));
    pending.clear();
  });
}

function callWorker(method, args) {
  return new Promise((resolve, reject) => {
    if (!worker) return reject(new Error('scpdf worker 未启动'));
    const id = seq++;
    pending.set(id, { resolve, reject });
    worker.postMessage({ id, method, args });
  });
}

function createWindow() {
  win = new BrowserWindow({
    width: 1100,
    height: 900,
    show: true,
    webPreferences: {
      preload: path.join(__dirname, 'preload.cjs'),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: false,
    },
  });
  win.loadFile(path.join(__dirname, 'renderer', 'index.html'));
}

app.whenReady().then(() => {
  startWorker();
  createWindow();
});

app.on('window-all-closed', () => {
  if (process.platform !== 'darwin') app.quit();
});

app.on('before-quit', () => {
  if (worker) {
    try { worker.kill(); } catch (_) { /* ignore */ }
  }
});

ipcMain.handle('scpdf:call', (_event, method, args) => callWorker(method, Array.isArray(args) ? args : []));

ipcMain.handle('scpdf:pickFile', async () => {
  const r = await dialog.showOpenDialog(win, {
    title: '打开 PDF',
    properties: ['openFile'],
    filters: [{ name: 'PDF 文档', extensions: ['pdf'] }],
  });
  return r.canceled || !r.filePaths.length ? null : r.filePaths[0];
});

ipcMain.handle('scpdf:saveFile', async (_event, suggested) => {
  const r = await dialog.showSaveDialog(win, {
    title: '另存为',
    defaultPath: suggested || 'output.pdf',
    filters: [{ name: 'PDF 文档', extensions: ['pdf'] }],
  });
  return r.canceled || !r.filePath ? null : r.filePath;
});
