'use strict';

const { contextBridge, ipcRenderer } = require('electron');

contextBridge.exposeInMainWorld('scpdf', {
  call: (method, ...args) => ipcRenderer.invoke('scpdf:call', method, args),
  pickFile: () => ipcRenderer.invoke('scpdf:pickFile'),
  saveFile: (suggested) => ipcRenderer.invoke('scpdf:saveFile', suggested),
});
