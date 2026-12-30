'use strict';

const { createApp, ref } = Vue;

createApp({
  setup() {
    const canvas = ref(null);
    const pageCount = ref(0);
    const page = ref(0);
    const editable = ref(false);
    const busy = ref(false);
    const canUndo = ref(false);
    const canRedo = ref(false);
    const status = ref('点击「打开 PDF」选择文档');

    async function call(method, ...args) {
      return window.scpdf.call(method, ...args);
    }

    async function refreshState() {
      const st = await call('state');
      pageCount.value = st.pageCount;
      canUndo.value = !!st.canUndo;
      canRedo.value = !!st.canRedo;
      if (st.modified !== undefined) status.value = st.modified ? '已修改（未保存）' : '已保存 / 无修改';
    }

    async function render() {
      if (!pageCount.value) return;
      const info = await call('pageInfo', page.value);
      const scale = 2;
      const width = Math.max(1, Math.round(info.widthPt * scale));
      const height = Math.max(1, Math.round(info.heightPt * scale));
      const img = await call('render', page.value, width, height);
      const cv = canvas.value;
      cv.width = img.width;
      cv.height = img.height;
      const bytes = img.data instanceof Uint8Array ? img.data : new Uint8Array(img.data);
      const pixels = new Uint8ClampedArray(bytes.buffer, bytes.byteOffset, bytes.byteLength);
      cv.getContext('2d').putImageData(new ImageData(pixels, img.width, img.height), 0, 0);
    }

    async function run(task) {
      if (busy.value) return;
      busy.value = true;
      try {
        await task();
      } catch (e) {
        status.value = `错误: ${e && e.code ? `[${e.code}] ` : ''}${e && e.message ? e.message : e}`;
      } finally {
        busy.value = false;
      }
    }

    function openFile() {
      return run(async () => {
        const file = await window.scpdf.pickFile();
        if (!file) return;
        const r = await call('open', file);
        pageCount.value = r.pageCount;
        page.value = 0;
        editable.value = r.editable;
        await refreshState();
        status.value = `已打开（${r.engine}${r.editable ? '，可编辑' : '，只读'}），共 ${r.pageCount} 页`;
        await render();
      });
    }

    function prevPage() {
      return run(async () => {
        if (page.value <= 0) return;
        page.value -= 1;
        await render();
      });
    }

    function nextPage() {
      return run(async () => {
        if (page.value >= pageCount.value - 1) return;
        page.value += 1;
        await render();
      });
    }

    function rotate() {
      return run(async () => {
        const r = await call('rotatePage', page.value, 90);
        pageCount.value = r.pageCount;
        await refreshState();
        await render();
      });
    }

    function removePage() {
      return run(async () => {
        const r = await call('deletePage', page.value);
        pageCount.value = r.pageCount;
        if (page.value >= pageCount.value) page.value = Math.max(0, pageCount.value - 1);
        await refreshState();
        await render();
      });
    }

    function insertBlank() {
      return run(async () => {
        const info = await call('pageInfo', page.value);
        const at = page.value + 1;
        const r = await call('insertBlankPage', at, info.widthPt, info.heightPt);
        pageCount.value = r.pageCount;
        page.value = Math.min(at, pageCount.value - 1);
        await refreshState();
        await render();
      });
    }

    function undo() {
      return run(async () => {
        const r = await call('undo');
        pageCount.value = r.pageCount;
        if (page.value >= pageCount.value) page.value = Math.max(0, pageCount.value - 1);
        await refreshState();
        await render();
      });
    }

    function redo() {
      return run(async () => {
        const r = await call('redo');
        pageCount.value = r.pageCount;
        if (page.value >= pageCount.value) page.value = Math.max(0, pageCount.value - 1);
        await refreshState();
        await render();
      });
    }

    function saveAs() {
      return run(async () => {
        const out = await window.scpdf.saveFile(`scpdf-edited-${Date.now()}.pdf`);
        if (!out) return;
        const r = await call('save', out);
        await refreshState();
        status.value = `已保存：${r.saved}`;
      });
    }

    return {
      canvas, pageCount, page, editable, busy, canUndo, canRedo, status,
      openFile, prevPage, nextPage, rotate, removePage, insertBlank, undo, redo, saveAs,
    };
  },
}).mount('#app');
