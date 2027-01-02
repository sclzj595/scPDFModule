'use strict';

// M6/M7 参考 overlay：页面仍由 PdfEdit_RenderPage 输出 RGBA 位图；
// 上层透明 canvas 负责表单字段框提示/点击填写与 REDACT_RECT 框选（M7 起松手即执行真实脱敏，可 Undo）。
const { createApp, ref } = Vue;

createApp({
  setup() {
    const canvas = ref(null);
    const overlay = ref(null);
    const pageCount = ref(0);
    const page = ref(0);
    const editable = ref(false);
    const busy = ref(false);
    const canUndo = ref(false);
    const canRedo = ref(false);
    const status = ref('点击「打开 PDF」选择文档');
    const pageInfo = ref(null);
    const showFields = ref(false);
    const redactMode = ref(false);
    const fields = ref([]);

    let redactRect = null;     // overlay 像素坐标 {x,y,w,h}
    let dragStart = null;

    async function call(method, ...args) {
      return window.scpdf.call(method, ...args);
    }

    function updateCursor() {
      const ov = overlay.value;
      if (!ov) return;
      ov.style.cursor = redactMode.value ? 'crosshair' : (showFields.value ? 'pointer' : 'default');
    }

    function paintOverlay() {
      const ov = overlay.value;
      if (!ov) return;
      const ctx = ov.getContext('2d');
      ctx.clearRect(0, 0, ov.width, ov.height);
      const info = pageInfo.value;
      if (!info || !ov.width || !ov.height) return;

      if (showFields.value && fields.value.length) {
        const sx = ov.width / info.widthPt;
        const sy = ov.height / info.heightPt;
        ctx.font = '13px "Microsoft YaHei", sans-serif';
        ctx.lineWidth = 1.5;
        for (const f of fields.value) {
          if (f.page !== page.value && f.page !== -1) continue;
          const x = f.rect.x * sx;
          const y = f.rect.y * sy;
          const w = f.rect.w * sx;
          const h = f.rect.h * sy;
          ctx.fillStyle = 'rgba(79, 70, 229, 0.14)';
          ctx.fillRect(x, y, w, h);
          ctx.strokeStyle = f.readOnly ? '#9ca3af' : '#4f46e5';
          ctx.strokeRect(x, y, w, h);
          ctx.fillStyle = '#1e1b4b';
          ctx.fillText(f.name + (f.readOnly ? ' [只读]' : ''), x + 3, Math.max(14, y - 3));
        }
      }

      if (redactRect && redactRect.w > 0 && redactRect.h > 0) {
        ctx.fillStyle = 'rgba(220, 38, 38, 0.18)';
        ctx.fillRect(redactRect.x, redactRect.y, redactRect.w, redactRect.h);
        ctx.strokeStyle = '#dc2626';
        ctx.setLineDash([6, 4]);
        ctx.strokeRect(redactRect.x, redactRect.y, redactRect.w, redactRect.h);
        ctx.setLineDash([]);
      }
    }

    async function refreshFields() {
      if (!editable.value || !showFields.value) {
        fields.value = [];
        paintOverlay();
        return;
      }
      try {
        fields.value = await call('formFields');
      } catch (e) {
        fields.value = [];
        status.value = `表单字段读取失败: ${e && e.message ? e.message : e}`;
      }
      paintOverlay();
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
      pageInfo.value = info;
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
      const ov = overlay.value;
      if (ov) {
        ov.width = img.width;
        ov.height = img.height;
      }
      redactRect = null;
      dragStart = null;
      await refreshFields();
      updateCursor();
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
        fields.value = [];
        redactRect = null;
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

    function toggleFields() {
      showFields.value = !showFields.value;
      updateCursor();
      return run(async () => {
        await refreshFields();
        if (showFields.value) status.value = `表单字段 ${fields.value.length} 个`;
      });
    }

    function toggleRedact() {
      redactMode.value = !redactMode.value;
      if (!redactMode.value) {
        redactRect = null;
        paintOverlay();
      }
      updateCursor();
      status.value = redactMode.value
        ? '脱敏框选：在页面上拖拽选区，松手即永久删除该区域内容（可 Undo）'
        : '已退出脱敏框选';
    }

    function flattenForm() {
      return run(async () => {
        const r = await call('flattenForm');
        pageCount.value = r.pageCount;
        await refreshState();
        await render();
        status.value = '表单已展平（widgets 烘焙为页面内容）';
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

    function overlayPoint(e) {
      const ov = overlay.value;
      const r = ov.getBoundingClientRect();
      return {
        x: (e.clientX - r.left) * ov.width / Math.max(1, r.width),
        y: (e.clientY - r.top) * ov.height / Math.max(1, r.height),
      };
    }

    function fieldAt(p) {
      const info = pageInfo.value;
      const ov = overlay.value;
      if (!info || !ov || !fields.value.length) return null;
      const xPt = p.x / ov.width * info.widthPt;
      const yPt = p.y / ov.height * info.heightPt;
      for (const f of fields.value) {
        if (f.page !== page.value && f.page !== -1) continue;
        const r = f.rect;
        if (xPt >= r.x && xPt <= r.x + r.w && yPt >= r.y && yPt <= r.y + r.h) {
          return f;
        }
      }
      return null;
    }

    function fillField(f) {
      if (f.readOnly) {
        status.value = `字段 ${f.name} 为只读`;
        return Promise.resolve();
      }
      let value = '';
      if (f.type === 1) {
        value = (f.value === 'Off' || !f.value) ? 'Yes' : 'Off';
      } else {
        const input = window.prompt(`填写字段: ${f.name}`, f.value || '');
        if (input === null) return Promise.resolve();
        value = input;
      }
      return run(async () => {
        await call('setFormFieldValue', f.name, value);
        await refreshState();
        await render();
        status.value = `已设置字段 ${f.name} = ${value}`;
      });
    }

    function onOverlayDown(e) {
      if (e.button !== 0) return;
      if (redactMode.value) {
        const p = overlayPoint(e);
        dragStart = p;
        redactRect = { x: p.x, y: p.y, w: 0, h: 0 };
        e.preventDefault();
        return;
      }
      if (showFields.value) {
        const f = fieldAt(overlayPoint(e));
        if (f) fillField(f);
      }
    }

    function onOverlayMove(e) {
      if (!dragStart || !redactMode.value) return;
      const p = overlayPoint(e);
      redactRect = {
        x: Math.min(dragStart.x, p.x),
        y: Math.min(dragStart.y, p.y),
        w: Math.abs(p.x - dragStart.x),
        h: Math.abs(p.y - dragStart.y),
      };
      paintOverlay();
    }

    function onOverlayUp(e) {
      if (!dragStart || !redactMode.value) return;
      onOverlayMove(e);
      dragStart = null;
      const info = pageInfo.value;
      const ov = overlay.value;
      if (redactRect && info && ov && redactRect.w > 0 && redactRect.h > 0) {
        const sx = info.widthPt / ov.width;
        const sy = info.heightPt / ov.height;
        const rect = {
          x: redactRect.x * sx,
          y: redactRect.y * sy,
          w: redactRect.w * sx,
          h: redactRect.h * sy,
        };
        return run(async () => {
          const st = await call('redactRect', page.value, rect);
          redactRect = null;
          canUndo.value = !!st.canUndo;
          canRedo.value = !!st.canRedo;
          await render();
          await refreshState();
          status.value = `已脱敏 page=${page.value}`;
        });
      }
    }

    return {
      canvas, overlay, pageCount, page, editable, busy, canUndo, canRedo, status,
      showFields, redactMode,
      openFile, prevPage, nextPage, rotate, removePage, insertBlank, undo, redo,
      toggleFields, toggleRedact, flattenForm, saveAs,
      onOverlayDown, onOverlayMove, onOverlayUp,
    };
  },
}).mount('#app');
