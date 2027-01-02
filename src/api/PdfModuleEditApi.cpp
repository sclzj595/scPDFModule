// ============================================================================
// scChatPdf v3 编辑 C API 桥接（include/scChatPdfEditApi.h）
//
// 分层：本文件只做 句柄校验 / 错误回填 / 选项归一化，业务都在 src/Edit/。
//
// 实现状态（docs/EDIT_V3_SCHEDULE.md）：
//   - 已实现（M1）：Open/Close/GetPageCount/GetPageInfo/IsModified/LastError/
//                   Undo/Redo/CanUndo/CanRedo/SetHistoryLimit/SetPageRotation/
//                   RotatePage/SetMetadata/Save/ExportBuffer/FreeBuffer
//   - 已实现（M2）：OpenFromMemory/DeletePages/MovePage/InsertBlankPage/InsertPdf/
//                   ExtractPages/SetCropBox/BeginBatch/EndBatch/CancelBatch；
//                   无窗口视图 PdfView_*（委托 src/View/PdfViewSession）
//   - 已实现（M4）：PdfEdit_FindText/GetTextQuadsInRects/AddTextMarkup/AddTextAnnot/
//                   AddFreeText/AddInk/AddShape/ListAnnotations/DeleteAnnotation；
//                   PdfView_GetTextQuadsInRects
//   - 已实现（M5）：PdfEdit_AddTextBox/AddImage/AddWatermark/FlattenAnnotations(POC)/
//                   ResolveTextFont（字体解析状态返回 + 保存/导出子集化）
//   - 已实现（M6）：ListFormFields/FreeFormFields/SetFormFieldValue/FlattenForm/
//                   PdfEdit_RenderPage / PdfModule_Preview_LoadFromMemory/ReloadFromMemory /
//                   BindPreview/SetAutoPreviewRefresh/RefreshPreview / SetTool/GetTool /
//                   SetChangedCallback/SetProgressCallback + Qt overlay/工具状态
//   - 其余为桩：统一返回 PDF_EDIT_ERR_UNSUPPORTED，随 M7 逐步落地。
// ============================================================================

#include "scChatPdfEditApi.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>

#if SCPDF_HAS_EDIT
#include "PdfEditSession.h"
#include "PdfEditSave.h"
#include "PdfEditOverlayBridge.h"
#include "PdfEditOverlay.h"
#include "PdfModuleCore.h"
#include "PdfViewSession.h"

#include <QImage>
#include <QPointer>
#include <QTimer>
#if defined(SCPDF_ENABLE_LOGGER) && SCPDF_ENABLE_LOGGER
#include "LoggerAdapter.h"
#endif
#endif

namespace {

void setErr(char *err, int errLen, const char *msg)
{
	if (!err || errLen <= 0) return;
	if (!msg) {
		msg = "";
	}
	std::strncpy(err, msg, static_cast<size_t>(errLen - 1));
	err[errLen - 1] = '\0';
}

// M7 起全部 v3 接口均已实现，本函数仅剩 #else（未编入编辑内核）分支引用
[[maybe_unused]] int unsupported(char *err, int errLen)
{
	setErr(err, errLen, "v3 该接口尚未实现（见 docs/EDIT_V3_SCHEDULE.md M2~M7）");
	return PDF_EDIT_ERR_UNSUPPORTED;
}

#if SCPDF_HAS_EDIT

// M7：M4~M7 编辑接口统一日志埋点（未启用 Logger 时为空操作）
void logEditOk(const char *op, const QString &detail)
{
#if defined(SCPDF_ENABLE_LOGGER) && SCPDF_ENABLE_LOGGER
	SCPDF_LOGI("edit", QStringLiteral("%1 ok %2").arg(QLatin1String(op), detail));
#else
	(void)op; (void)detail;
#endif
}

void logEditFail(const char *op, int code, const QString &detail)
{
#if defined(SCPDF_ENABLE_LOGGER) && SCPDF_ENABLE_LOGGER
	SCPDF_LOGW("edit", QStringLiteral("%1 rc=%2 %3").arg(QLatin1String(op)).arg(code).arg(detail));
#else
	(void)op; (void)code; (void)detail;
#endif
}

// M6 复审：C API 句柄包装。回调内调用 PdfEdit_Close 时不能立即 delete 正在外出的调用栈，
// 通过引用计数把销毁推迟到最外层 API 调用返回之后（closeRequested + refs==0）。
struct EditHandleBox {
	scpdf::PdfEditSession *session = nullptr;
	int refs = 1;                 // 句柄自身持有的 1 份引用
	bool closeRequested = false;
};

void destroyEditBox(EditHandleBox *box)
{
	if (!box) return;
	if (box->session) {
		box->session->unbindPreview();
		delete box->session;
		box->session = nullptr;
	}
	delete box;
}

struct EditHandleGuard {
	EditHandleBox *box = nullptr;
	scpdf::PdfEditSession *session = nullptr;

	explicit EditHandleGuard(PdfEditHandle h)
	{
		box = static_cast<EditHandleBox *>(h);
		if (box && box->session && !box->closeRequested) {
			box->refs++;
			session = box->session;
		} else {
			box = nullptr;        // 不参与已关闭句柄的引用计数
		}
	}
	~EditHandleGuard()
	{
		if (!box) return;
		box->refs--;
		if (box->closeRequested && box->refs <= 0) destroyEditBox(box);
	}
	EditHandleGuard(const EditHandleGuard &) = delete;
	EditHandleGuard &operator=(const EditHandleGuard &) = delete;
};

scpdf::PdfViewSession *viewSession(PdfViewHandle h)
{
	return reinterpret_cast<scpdf::PdfViewSession *>(h);
}

PdfEditSaveOptions normalizeOpt(const PdfEditSaveOptions *opt)
{
	PdfEditSaveOptions o = scpdf::pdfEditDefaultSaveOptions();
	if (opt && opt->h.structSize >= static_cast<int>(sizeof(PdfEditSaveOptions))) {
		o = *opt;
	}
	o.h.structSize = static_cast<int>(sizeof(PdfEditSaveOptions));
	o.h.version = PDF_EDIT_API_VERSION;
	return o;
}

// 归一化可选样式参数：NULL → 全零（会话按标注类型取默认值）；非 NULL 但 structSize 太短 → 失败
bool normalizeAnnotStyle(const PdfEditAnnotStyle *in, PdfEditAnnotStyle &out)
{
	out = PdfEditAnnotStyle{};
	out.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	out.h.version = PDF_EDIT_API_VERSION;
	out.fontPath = nullptr;
	out.bold = 0;
	if (!in) return true;
	// M6 追加的 fontPath/bold 为尾部可选字段：兼容旧调用方按旧 sizeof(AnnotStyle) 传入。
	// 仅按完整字段拷贝尾部成员，避免 structSize 落在字段中间时拷出半截指针。
	const size_t baseSize = offsetof(PdfEditAnnotStyle, fontPath);
	if (in->h.structSize < static_cast<int>(baseSize)) return false;
	const size_t inSize = static_cast<size_t>(in->h.structSize);
	const size_t copyBase = inSize < baseSize ? inSize : baseSize;
	std::memcpy(&out, in, copyBase);
	if (inSize >= offsetof(PdfEditAnnotStyle, fontPath) + sizeof(in->fontPath))
		out.fontPath = in->fontPath;
	if (inSize >= offsetof(PdfEditAnnotStyle, bold) + sizeof(in->bold))
		out.bold = in->bold;
	out.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	out.h.version = PDF_EDIT_API_VERSION;
	return true;
}

// M5 文本框样式归一化：NULL → 内置字体默认样式；非 NULL 但 structSize 太短 → 失败
bool normalizeTextStyle(const PdfEditTextStyle *in, PdfEditTextStyle &out)
{
	out = PdfEditTextStyle{};
	out.h.structSize = static_cast<int>(sizeof(PdfEditTextStyle));
	out.h.version = PDF_EDIT_API_VERSION;
	out.fontPath = nullptr;
	out.fontSizePt = 12.0;
	out.color = {0, 0, 0, 0};       // a==0 = 未指定，由会话按默认黑色处理
	out.bold = 0;
	out.alignment = 0;
	out.lineHeight = 1.2;
	out.opacity = 1.0;
	out.autoWrap = 1;
	out.backgroundRgb = -1;
	if (!in) return true;
	if (in->h.structSize < static_cast<int>(sizeof(PdfEditTextStyle))) return false;
	out = *in;
	out.h.structSize = static_cast<int>(sizeof(PdfEditTextStyle));
	out.h.version = PDF_EDIT_API_VERSION;
	return true;
}

// M5 水印样式归一化：style 必填；structSize 不足返回 false
bool normalizeWatermarkStyle(const PdfEditWatermarkStyle *in, PdfEditWatermarkStyle &out)
{
	if (!in) return false;
	if (in->h.structSize < static_cast<int>(sizeof(PdfEditWatermarkStyle))) return false;
	out = *in;
	out.h.structSize = static_cast<int>(sizeof(PdfEditWatermarkStyle));
	out.h.version = PDF_EDIT_API_VERSION;
	return true;
}

PdfEditQuad *allocQuadArray(const QVector<PdfEditQuad> &quads)
{
	const int n = quads.size();
	if (n <= 0) return nullptr;
	PdfEditQuad *arr = static_cast<PdfEditQuad *>(std::calloc(static_cast<size_t>(n), sizeof(PdfEditQuad)));
	if (!arr) return nullptr;
	for (int i = 0; i < n; ++i) {
		arr[i] = quads[i];
	}
	return arr;
}

#endif // SCPDF_HAS_EDIT

} // namespace

// ---------------------------------------------------------------------------
// 生命周期 / 查询
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_Open(const char *pdfPath, const char *password, PdfEditHandle *outHandle, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	if (!pdfPath || !outHandle) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outHandle = nullptr;

	auto *s = new (std::nothrow) scpdf::PdfEditSession();
	auto *box = new (std::nothrow) EditHandleBox();
	if (!s || !box) {
		delete box;
		delete s;
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}

	QString e;
	if (!s->open(QString::fromUtf8(pdfPath),
				 password ? QString::fromUtf8(password) : QString(), e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		const int code = s->lastErrorCode();
		logEditFail("open", code, s->lastErrorMessage());
		delete s;
		delete box;
		return code;
	}
	box->session = s;
	s->setPublicHandle(box);
	*outHandle = box;
	logEditOk("open", QString::fromUtf8(pdfPath));
	return PDF_EDIT_OK;
#else
	(void)pdfPath; (void)password; (void)outHandle;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfEdit_OpenFromMemory(const void *data, int len, const char *password,
								   PdfEditHandle *outHandle, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	if (!data || len <= 0 || !outHandle) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outHandle = nullptr;

	auto *s = new (std::nothrow) scpdf::PdfEditSession();
	auto *box = new (std::nothrow) EditHandleBox();
	if (!s || !box) {
		delete box;
		delete s;
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}

	// 深拷贝进 QByteArray，宿主调用返回后可立即释放/复写原缓冲
	const QByteArray bytes(static_cast<const char *>(data), len);
	QString e;
	if (!s->openFromMemory(bytes,
						   password ? QString::fromUtf8(password) : QString(), e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		const int code = s->lastErrorCode();
		logEditFail("open-memory", code, s->lastErrorMessage());
		delete s;
		delete box;
		return code;
	}
	box->session = s;
	s->setPublicHandle(box);
	*outHandle = box;
	logEditOk("open-memory", QStringLiteral("bytes=%1").arg(len));
	return PDF_EDIT_OK;
#else
	(void)data; (void)len; (void)password; (void)outHandle;
	return unsupported(err, errLen);
#endif
}

PDF_API void PdfEdit_Close(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleBox *box = static_cast<EditHandleBox *>(h);
	if (!box || box->closeRequested) return;
	box->closeRequested = true;
	box->refs--;      // 归还句柄自身引用；若仍在回调/API 调用栈内，由最外层 Guard 析构销毁
	if (box->refs <= 0) {
		if (box->session && box->session->inCallback()) {
			// overlay 交互触发的回调没有 C API Guard 包住事件处理函数：
			// 推迟到当前 Qt 事件返回后再销毁，避免在 Overlay/会话成员函数中途删除自身
			EditHandleBox *deferred = box;
			QTimer::singleShot(0, [deferred]() {
				if (deferred->closeRequested && deferred->refs <= 0) destroyEditBox(deferred);
			});
		} else {
			destroyEditBox(box);
		}
	}
#else
	(void)h;
#endif
}

PDF_API int PdfEdit_GetPageCount(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	const scpdf::PdfEditSession *s = guard.session;
	return s ? s->pageCount() : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_GetPageInfo(PdfEditHandle h, int page, PdfEditPageInfo *out)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s || !out || out->h.structSize < static_cast<int>(sizeof(PdfEditPageInfo))) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->getPageInfo(page, *out, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)out;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_IsModified(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	const scpdf::PdfEditSession *s = guard.session;
	return (s && s->isModified()) ? 1 : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_LastError(PdfEditHandle h, char *buf, int bufLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	const scpdf::PdfEditSession *s = guard.session;
	if (!s || !buf || bufLen <= 0) return 0;
	const QByteArray ba = s->lastErrorMessage().toUtf8();
	if (ba.isEmpty()) return 0;
	const int n = qMin(static_cast<int>(ba.size()), bufLen - 1);
	std::memcpy(buf, ba.constData(), static_cast<size_t>(n));
	buf[n] = '\0';
	return n;
#else
	(void)h; (void)buf; (void)bufLen;
	return 0;
#endif
}

// ---------------------------------------------------------------------------
// 撤销 / 重做
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_Undo(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	const int rc = s->undo() ? PDF_EDIT_OK : s->lastErrorCode();
	if (rc == PDF_EDIT_OK) logEditOk("undo", QStringLiteral("canUndo=%1").arg(s->canUndo() ? 1 : 0));
	else logEditFail("undo", rc, s->lastErrorMessage());
	return rc;
#else
	(void)h;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_Redo(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	const int rc = s->redo() ? PDF_EDIT_OK : s->lastErrorCode();
	if (rc == PDF_EDIT_OK) logEditOk("redo", QStringLiteral("canRedo=%1").arg(s->canRedo() ? 1 : 0));
	else logEditFail("redo", rc, s->lastErrorMessage());
	return rc;
#else
	(void)h;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_CanUndo(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	const scpdf::PdfEditSession *s = guard.session;
	return (s && s->canUndo()) ? 1 : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_CanRedo(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	const scpdf::PdfEditSession *s = guard.session;
	return (s && s->canRedo()) ? 1 : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_SetHistoryLimit(PdfEditHandle h, int maxSteps, int maxSnapshotBytes)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (maxSnapshotBytes < 0) return PDF_EDIT_ERR_INVALID_ARG;
	s->setHistoryLimit(maxSteps, maxSnapshotBytes);
	return PDF_EDIT_OK;
#else
	(void)h; (void)maxSteps; (void)maxSnapshotBytes;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_BeginBatch(PdfEditHandle h, const char *name)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->beginBatch(name, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)name;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_EndBatch(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->endBatch(e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_CancelBatch(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->cancelBatch(e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

// ---------------------------------------------------------------------------
// 保存
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_Save(PdfEditHandle h, const char *outPath,
						 const PdfEditSaveOptions *opt, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) {
		setErr(err, errLen, "编辑会话未打开或已关闭");
		return PDF_EDIT_ERR_NOT_OPEN;
	}
	if (!outPath) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	QString e;
	if (!s->saveToFile(QString::fromUtf8(outPath), normalizeOpt(opt), e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		logEditFail("save", s->lastErrorCode(), s->lastErrorMessage());
		return s->lastErrorCode();
	}
	logEditOk("save", QString::fromUtf8(outPath));
	return PDF_EDIT_OK;
#else
	(void)h; (void)outPath; (void)opt;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfEdit_ExportBuffer(PdfEditHandle h, const PdfEditSaveOptions *opt,
								 void **outData, int *outLen, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) {
		setErr(err, errLen, "编辑会话未打开或已关闭");
		return PDF_EDIT_ERR_NOT_OPEN;
	}
	if (!outData || !outLen) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outData = nullptr;
	*outLen = 0;

	if (s->progressCancelled(0, 2, "export-buffer")) {
		setErr(err, errLen, "已取消");
		return PDF_EDIT_ERR_CANCELLED;
	}
	QByteArray data;
	QString e;
	if (!s->serializeCurrent(normalizeOpt(opt), data, e, /*subsetFonts=*/true)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		logEditFail("export-buffer", s->lastErrorCode(), s->lastErrorMessage());
		return s->lastErrorCode();
	}
	if (s->progressCancelled(1, 2, "export-buffer")) {
		setErr(err, errLen, "已取消");
		logEditFail("export-buffer", PDF_EDIT_ERR_CANCELLED, QStringLiteral("cancelled"));
		return PDF_EDIT_ERR_CANCELLED;
	}
	if (data.isEmpty()) {
		setErr(err, errLen, "序列化结果为空");
		logEditFail("export-buffer", PDF_EDIT_ERR_INTERNAL, QStringLiteral("empty"));
		return PDF_EDIT_ERR_INTERNAL;
	}

	void *buf = std::malloc(static_cast<size_t>(data.size()));
	if (!buf) {
		setErr(err, errLen, "内存不足");
		logEditFail("export-buffer", PDF_EDIT_ERR_OOM, QStringLiteral("oom"));
		return PDF_EDIT_ERR_OOM;
	}
	std::memcpy(buf, data.constData(), static_cast<size_t>(data.size()));
	*outData = buf;
	*outLen = data.size();
	logEditOk("export-buffer", QStringLiteral("bytes=%1").arg(data.size()));
	return PDF_EDIT_OK;
#else
	(void)h; (void)opt; (void)outData; (void)outLen;
	return unsupported(err, errLen);
#endif
}

PDF_API void PdfEdit_FreeBuffer(void *data)
{
	std::free(data);
}

PDF_API int PdfEdit_SetPasswords(PdfEditHandle h, const char *userPassword,
								 const char *ownerPassword, unsigned int permissions)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->setPasswords(userPassword, ownerPassword, permissions, e)) {
		logEditFail("set-passwords", s->lastErrorCode(), e);
		return s->lastErrorCode();
	}
	logEditOk("set-passwords", QStringLiteral("perms=0x%1").arg(permissions, 0, 16));
	return PDF_EDIT_OK;
#else
	(void)h; (void)userPassword; (void)ownerPassword; (void)permissions;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

// ---------------------------------------------------------------------------
// 页面 / 文档操作（M2）
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_DeletePages(PdfEditHandle h, const int *pages, int count)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->deletePages(pages, count, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)pages; (void)count;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_MovePage(PdfEditHandle h, int from, int to)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->movePage(from, to, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)from; (void)to;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_RotatePage(PdfEditHandle h, int page, int degrees)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->setPageRotation(page, degrees, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)degrees;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

// RotatePage 与 SetPageRotation 同义（绝对角度）
PDF_API int PdfEdit_SetPageRotation(PdfEditHandle h, int page, int degrees)
{
	return PdfEdit_RotatePage(h, page, degrees);
}

PDF_API int PdfEdit_InsertBlankPage(PdfEditHandle h, int at, double widthPt, double heightPt)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->insertBlankPage(at, widthPt, heightPt, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)at; (void)widthPt; (void)heightPt;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_InsertPdf(PdfEditHandle h, int at, const char *srcPath,
							  const char *srcPassword, const int *pages, int count,
							  char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) {
		setErr(err, errLen, "编辑会话未打开或已关闭");
		return PDF_EDIT_ERR_NOT_OPEN;
	}
	if (!srcPath) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	QString e;
	if (!s->insertPdf(at, QString::fromUtf8(srcPath),
					  srcPassword ? QString::fromUtf8(srcPassword) : QString(),
					  pages, count, e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		return s->lastErrorCode();
	}
	return PDF_EDIT_OK;
#else
	(void)h; (void)at; (void)srcPath; (void)srcPassword; (void)pages; (void)count;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfEdit_ExtractPages(PdfEditHandle h, const int *pages, int count,
								 const char *outPath, const PdfEditSaveOptions *opt,
								 char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) {
		setErr(err, errLen, "编辑会话未打开或已关闭");
		return PDF_EDIT_ERR_NOT_OPEN;
	}
	if (!outPath) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	QString e;
	if (!s->extractPages(pages, count, QString::fromUtf8(outPath), normalizeOpt(opt), e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		return s->lastErrorCode();
	}
	return PDF_EDIT_OK;
#else
	(void)h; (void)pages; (void)count; (void)outPath; (void)opt;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfEdit_SetCropBox(PdfEditHandle h, int page, const PdfEditRect *rect)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->setCropBox(page, rect, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_SetMetadata(PdfEditHandle h, const char *key, const char *value)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!key) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->setMetadata(QString::fromUtf8(key), value ? QString::fromUtf8(value) : QString(), e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)key; (void)value;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

// ---------------------------------------------------------------------------
// 查找与文本几何（M4）
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_FindText(PdfEditHandle h, const char *query, int page,
							 int caseSensitive, PdfEditTextHit **outHits, int *outCount,
							 char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!query || !outHits || !outCount) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outHits = nullptr;
	*outCount = 0;

	// Edit API 页码 0-based；page < 0（-1）搜全部页
	QVector<scpdf::PdfEditSession::TextHit> found;
	QString e;
	if (!s->findText(QString::fromUtf8(query), page, caseSensitive != 0, found, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return s->lastErrorCode();
	}
	if (found.isEmpty()) return PDF_EDIT_OK;

	const int count = found.size();
	PdfEditTextHit *hits = static_cast<PdfEditTextHit *>(std::calloc(static_cast<size_t>(count), sizeof(PdfEditTextHit)));
	if (!hits) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}
	for (int i = 0; i < count; ++i) {
		const auto &src = found[i];
		hits[i].page = src.page;          // 0-based，与 Edit API 其他页码口径一致
		hits[i].quadCount = src.quads.size();
		PdfEditQuad *quads = nullptr;
		if (hits[i].quadCount > 0) {
			quads = static_cast<PdfEditQuad *>(std::calloc(static_cast<size_t>(hits[i].quadCount), sizeof(PdfEditQuad)));
			if (!quads) {
				for (int k = 0; k < i; ++k) std::free(hits[k].quads);
				std::free(hits);
				setErr(err, errLen, "内存不足");
				return PDF_EDIT_ERR_OOM;
			}
			for (int q = 0; q < hits[i].quadCount; ++q) {
				quads[q] = src.quads[q];
			}
		}
		hits[i].quads = quads;
	}
	*outHits = hits;
	*outCount = count;
	return PDF_EDIT_OK;
#else
	(void)h; (void)query; (void)page; (void)caseSensitive; (void)outHits; (void)outCount;
	return unsupported(err, errLen);
#endif
}

PDF_API void PdfEdit_FreeHits(PdfEditTextHit *hits, int count)
{
	// PdfView_FindText / PdfEdit_FindText 统一用 calloc/free 分配（与 FreeBuffer 一致）
	if (!hits) return;
	for (int i = 0; i < count; ++i) {
		std::free(hits[i].quads);
	}
	std::free(hits);
}

PDF_API int PdfEdit_GetTextQuadsInRects(PdfEditHandle h, int page,
										const PdfEditRect *rects, int rectCount,
										PdfEditQuad **outQuads, int *outCount,
										char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!outQuads || !outCount || rectCount < 0 || (rectCount > 0 && !rects)) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outQuads = nullptr;
	*outCount = 0;

	QVector<PdfEditQuad> quads;
	QString e;
	if (!s->textQuadsInRects(page, rects, rectCount, quads, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return s->lastErrorCode();
	}
	if (quads.isEmpty()) return PDF_EDIT_OK;
	PdfEditQuad *arr = allocQuadArray(quads);
	if (!arr) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}
	*outQuads = arr;
	*outCount = quads.size();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rects; (void)rectCount; (void)outQuads; (void)outCount;
	return unsupported(err, errLen);
#endif
}

PDF_API void PdfEdit_FreeQuads(PdfEditQuad *quads)
{
	std::free(quads);
}

PDF_API int PdfEdit_GetTextInRect(PdfEditHandle h, int page, const PdfEditRect *rect,
								  char *buf, int bufLen, int *outLen,
								  char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!outLen || bufLen < 0 || (bufLen > 0 && !buf)) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outLen = 0;

	QString text;
	QString e;
	if (!s->textInRect(page, rect, text, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return s->lastErrorCode();
	}
	const QByteArray ba = text.toUtf8();
	const int need = static_cast<int>(ba.size());
	if (bufLen <= 0) {
		*outLen = need;                    // 探测模式：只回填所需字节数
		return PDF_EDIT_OK;
	}
	const int n = qMin(need, bufLen - 1);
	std::memcpy(buf, ba.constData(), static_cast<size_t>(n));
	buf[n] = '\0';
	*outLen = n;
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect; (void)buf; (void)bufLen; (void)outLen;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfEdit_GetTextMetricsInRect(PdfEditHandle h, int page, const PdfEditRect *rect,
										 PdfEditTextMetrics *out, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!out || out->h.structSize < static_cast<int>(sizeof(PdfEditTextMetrics))) {
		setErr(err, errLen, "out 参数非法（h.structSize 必须为 sizeof(PdfEditTextMetrics)）");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	scpdf::PdfEditSession::TextMetrics m;
	QString e;
	if (!s->textMetricsInRect(page, rect, m, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return s->lastErrorCode();
	}
	out->fontSizePt = m.fontSizePt;
	out->lineHeightPt = m.lineHeightPt;
	out->lineCount = m.lineCount;
	out->charCount = m.charCount;
	out->colorRgb = m.colorRgb;
	out->h.version = PDF_EDIT_API_VERSION;
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect; (void)out;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfEdit_CommitInlineText(PdfEditHandle h, int page, const PdfEditRect *rect,
									 const char *text, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!rect) {
		setErr(err, errLen, "rect 不能为空");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	QString e;
	if (!s->commitInlineText(page, *rect, QString::fromUtf8(text ? text : ""), e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return s->lastErrorCode();
	}
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect; (void)text;
	return unsupported(err, errLen);
#endif
}

// ---------------------------------------------------------------------------
// 标注 / 水印 / 签名（M4~M5）
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_AddTextMarkup(PdfEditHandle h, int page,
								  const PdfEditQuad *quads, int quadCount,
								  int kind, const PdfEditAnnotStyle *style)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	PdfEditAnnotStyle st;
	if (!normalizeAnnotStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addTextMarkup(page, quads, quadCount, kind, style ? &st : nullptr, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)quads; (void)quadCount; (void)kind; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_AddTextAnnot(PdfEditHandle h, int page, PdfEditPoint at,
								 const char *text, const PdfEditAnnotStyle *style)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!text) return PDF_EDIT_ERR_INVALID_ARG;
	PdfEditAnnotStyle st;
	if (!normalizeAnnotStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addTextAnnot(page, at, QString::fromUtf8(text), style ? &st : nullptr, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)at; (void)text; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_AddFreeText(PdfEditHandle h, int page, PdfEditRect rect,
								const char *text, const PdfEditAnnotStyle *style)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!text) return PDF_EDIT_ERR_INVALID_ARG;
	PdfEditAnnotStyle st;
	if (!normalizeAnnotStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addFreeText(page, rect, QString::fromUtf8(text), style ? &st : nullptr, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect; (void)text; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_AddInk(PdfEditHandle h, int page,
						   const PdfEditPoint *points, int pointCount,
						   const int *strokeStarts, int strokeCount,
						   const PdfEditAnnotStyle *style)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	PdfEditAnnotStyle st;
	if (!normalizeAnnotStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addInk(page, points, pointCount, strokeStarts, strokeCount, style ? &st : nullptr, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)points; (void)pointCount; (void)strokeStarts; (void)strokeCount; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_AddShape(PdfEditHandle h, int page, int shape,
							 PdfEditRect rect, const PdfEditAnnotStyle *style)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	PdfEditAnnotStyle st;
	if (!normalizeAnnotStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addShape(page, shape, rect, style ? &st : nullptr, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)shape; (void)rect; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_AddImage(PdfEditHandle h, int page, PdfEditRect rect,
							 const char *imgPath, double opacity, int keepAspect)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!imgPath || !imgPath[0]) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addImage(page, rect, QString::fromUtf8(imgPath), opacity, keepAspect, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect; (void)imgPath; (void)opacity; (void)keepAspect;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_AddWatermark(PdfEditHandle h, const PdfEditWatermarkStyle *style,
								 const int *pages, int pageCount)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (pageCount < 0 || (pageCount > 0 && !pages)) return PDF_EDIT_ERR_INVALID_ARG;
	PdfEditWatermarkStyle st;
	if (!normalizeWatermarkStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addWatermark(&st, pages, pageCount, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)style; (void)pages; (void)pageCount;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_ListAnnotations(PdfEditHandle h, int page,
									PdfEditAnnotInfo **out, int *count)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!out || !count) return PDF_EDIT_ERR_INVALID_ARG;
	*out = nullptr;
	*count = 0;

	QVector<scpdf::PdfEditSession::AnnotInfo> list;
	QString e;
	if (!s->listAnnotations(page, list, e)) return s->lastErrorCode();
	if (list.isEmpty()) return PDF_EDIT_OK;

	const int n = list.size();
	PdfEditAnnotInfo *arr = static_cast<PdfEditAnnotInfo *>(
		std::calloc(static_cast<size_t>(n), sizeof(PdfEditAnnotInfo)));
	if (!arr) return PDF_EDIT_ERR_OOM;
	for (int i = 0; i < n; ++i) {
		arr[i].h.structSize = static_cast<int>(sizeof(PdfEditAnnotInfo));
		arr[i].h.version = PDF_EDIT_API_VERSION;
		arr[i].page = list[i].page;
		arr[i].annotType = list[i].annotType;
		arr[i].rect = list[i].rect;
		arr[i].content = nullptr;
		if (!list[i].content.isEmpty()) {
			const QByteArray utf8 = list[i].content.toUtf8();
			const size_t len = static_cast<size_t>(utf8.size());
			char *buf = static_cast<char *>(std::malloc(len + 1));
			if (!buf) {
				for (int k = 0; k < i; ++k) std::free(const_cast<char *>(arr[k].content));
				std::free(arr);
				return PDF_EDIT_ERR_OOM;
			}
			std::memcpy(buf, utf8.constData(), len);
			buf[len] = '\0';
			arr[i].content = buf;
		}
	}
	*out = arr;
	*count = n;
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)out; (void)count;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API void PdfEdit_FreeAnnotations(PdfEditAnnotInfo *list, int count)
{
	if (!list) return;
	for (int i = 0; i < count; ++i) {
		std::free(const_cast<char *>(list[i].content));
	}
	std::free(list);
}

PDF_API int PdfEdit_DeleteAnnotation(PdfEditHandle h, int page, int annotIndex)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->deleteAnnotation(page, annotIndex, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)annotIndex;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_FlattenAnnotations(PdfEditHandle h, const int *pages, int pageCount, int flags)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (pageCount < 0 || (pageCount > 0 && !pages)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->flattenAnnotations(pages, pageCount, flags, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)pages; (void)pageCount; (void)flags;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

// ---------------------------------------------------------------------------
// 文本框 / 表单 / 脱敏 / 优化（M5~M7）
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_AddTextBox(PdfEditHandle h, int page, PdfEditRect rect,
							   const char *text, const PdfEditTextStyle *style)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!text) return PDF_EDIT_ERR_INVALID_ARG;
	PdfEditTextStyle st;
	if (!normalizeTextStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->addTextBox(page, rect, QString::fromUtf8(text), &st, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect; (void)text; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_ResolveTextFont(PdfEditHandle h, int page, const PdfEditRect *rect,
									 const char *fontRequest, const char *text,
									 PdfEditFontMatchInfo *out)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!out || out->h.structSize < static_cast<int>(sizeof(PdfEditFontMatchInfo))) {
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	if (!text) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->resolveTextFont(page, rect, fontRequest, QString::fromUtf8(text), *out, e)) {
		return s->lastErrorCode();
	}
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rect; (void)fontRequest; (void)text; (void)out;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_ListFormFields(PdfEditHandle h, PdfEditFormFieldInfo **out, int *count)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!out || !count) return PDF_EDIT_ERR_INVALID_ARG;
	*out = nullptr;
	*count = 0;

	std::vector<scpdf::FormFieldRecord> list;
	QString e;
	if (!s->listFormFields(list, e)) return s->lastErrorCode();
	if (list.empty()) return PDF_EDIT_OK;

	const int n = static_cast<int>(list.size());
	PdfEditFormFieldInfo *arr = static_cast<PdfEditFormFieldInfo *>(
		std::calloc(static_cast<size_t>(n), sizeof(PdfEditFormFieldInfo)));
	if (!arr) return PDF_EDIT_ERR_OOM;
	for (int i = 0; i < n; ++i) {
		const scpdf::FormFieldRecord &src = list[static_cast<size_t>(i)];
		arr[i].h.structSize = static_cast<int>(sizeof(PdfEditFormFieldInfo));
		arr[i].h.version = PDF_EDIT_API_VERSION;
		arr[i].page = src.page;
		arr[i].rect.x = src.x;
		arr[i].rect.y = src.y;
		arr[i].rect.w = src.w;
		arr[i].rect.h = src.h;
		arr[i].type = src.type;
		arr[i].readOnly = src.readOnly ? 1 : 0;
		arr[i].name = nullptr;
		arr[i].value = nullptr;

		const char *namePtr = src.name.c_str();
		const size_t nameLen = src.name.size();
		char *nameBuf = static_cast<char *>(std::malloc(nameLen + 1));
		if (!nameBuf) {
			for (int k = 0; k < i; ++k) {
				std::free(const_cast<char *>(arr[k].name));
				std::free(const_cast<char *>(arr[k].value));
			}
			std::free(arr);
			return PDF_EDIT_ERR_OOM;
		}
		std::memcpy(nameBuf, namePtr, nameLen);
		nameBuf[nameLen] = '\0';
		arr[i].name = nameBuf;

		const char *valPtr = src.value.c_str();
		const size_t valLen = src.value.size();
		char *valBuf = static_cast<char *>(std::malloc(valLen + 1));
		if (!valBuf) {
			std::free(nameBuf);
			for (int k = 0; k < i; ++k) {
				std::free(const_cast<char *>(arr[k].name));
				std::free(const_cast<char *>(arr[k].value));
			}
			std::free(arr);
			return PDF_EDIT_ERR_OOM;
		}
		std::memcpy(valBuf, valPtr, valLen);
		valBuf[valLen] = '\0';
		arr[i].value = valBuf;
	}
	*out = arr;
	*count = n;
	return PDF_EDIT_OK;
#else
	(void)h; (void)out; (void)count;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API void PdfEdit_FreeFormFields(PdfEditFormFieldInfo *fields, int count)
{
	if (!fields) return;
	for (int i = 0; i < count; ++i) {
		std::free(const_cast<char *>(fields[i].name));
		std::free(const_cast<char *>(fields[i].value));
	}
	std::free(fields);
}

PDF_API int PdfEdit_SetFormFieldValue(PdfEditHandle h, const char *fieldName, const char *value)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!fieldName) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->setFormFieldValue(QString::fromUtf8(fieldName),
							  value ? QString::fromUtf8(value) : QString(), e)) {
		return s->lastErrorCode();
	}
	return PDF_EDIT_OK;
#else
	(void)h; (void)fieldName; (void)value;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_FlattenForm(PdfEditHandle h, int flags)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	const int rc = s->flattenForm(flags, e) ? PDF_EDIT_OK : s->lastErrorCode();
	if (rc == PDF_EDIT_OK) logEditOk("flatten-form", QStringLiteral("flags=%1").arg(flags));
	else logEditFail("flatten-form", rc, s->lastErrorMessage());
	return rc;
#else
	(void)h; (void)flags;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_RedactRects(PdfEditHandle h, int page,
								const PdfEditRect *rects, int count,
								const PdfEditRedactOptions *opt)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->redactRects(page, rects, count, opt, e)) {
		logEditFail("redact-rects", s->lastErrorCode(), e);
		return s->lastErrorCode();
	}
	logEditOk("redact-rects", QStringLiteral("page=%1 count=%2").arg(page).arg(count));
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rects; (void)count; (void)opt;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_RedactQuads(PdfEditHandle h, int page,
								const PdfEditQuad *quads, int count,
								const PdfEditRedactOptions *opt)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->redactQuads(page, quads, count, opt, e)) {
		logEditFail("redact-quads", s->lastErrorCode(), e);
		return s->lastErrorCode();
	}
	logEditOk("redact-quads", QStringLiteral("page=%1 count=%2").arg(page).arg(count));
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)quads; (void)count; (void)opt;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_RedactSearchText(PdfEditHandle h, const char *query,
									 int page, const PdfEditRedactOptions *opt)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!query) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->redactSearchText(QString::fromUtf8(query), page, opt, e)) {
		logEditFail("redact-search", s->lastErrorCode(), e);
		return s->lastErrorCode();
	}
	logEditOk("redact-search", QStringLiteral("page=%1 query=%2").arg(page).arg(QString::fromUtf8(query)));
	return PDF_EDIT_OK;
#else
	(void)h; (void)query; (void)page; (void)opt;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_ReplaceText(PdfEditHandle h, const char *oldText, const char *newText,
								int page, const PdfEditTextStyle *style)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!oldText) return PDF_EDIT_ERR_INVALID_ARG;
	PdfEditTextStyle st;
	if (!normalizeTextStyle(style, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->replaceText(QString::fromUtf8(oldText),
						newText ? QString::fromUtf8(newText) : QString(),
						page, &st, e)) {
		logEditFail("replace-text", s->lastErrorCode(), e);
		return s->lastErrorCode();
	}
	logEditOk("replace-text", QStringLiteral("page=%1").arg(page));
	return PDF_EDIT_OK;
#else
	(void)h; (void)oldText; (void)newText; (void)page; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_Optimize(PdfEditHandle h, const PdfEditOptimizeOptions *opt,
							 char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(h);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) {
		setErr(err, errLen, "编辑会话未打开或已关闭");
		return PDF_EDIT_ERR_NOT_OPEN;
	}
	QString e;
	if (!s->optimize(opt, e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		logEditFail("optimize", s->lastErrorCode(), e);
		return s->lastErrorCode();
	}
	logEditOk("optimize", QStringLiteral("ok"));
	return PDF_EDIT_OK;
#else
	(void)h; (void)opt;
	return unsupported(err, errLen);
#endif
}

// ---------------------------------------------------------------------------
// 预览联动 / 编辑工具模式（M6）
// ---------------------------------------------------------------------------

PDF_API int PdfModule_Preview_LoadFromMemory(PdfHandle h, const void *data, int len,
											 char *errMsg, int errBufLen)
{
#if SCPDF_HAS_EDIT
	PdfModuleCore *core = reinterpret_cast<PdfModuleCore *>(h);
	if (!core || !data || len <= 0) {
		setErr(errMsg, errBufLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	if (!core->previewWidget()) {
		setErr(errMsg, errBufLen, "预览未附加（请先 PdfModule_Preview_Attach）");
		return PDF_EDIT_ERR_STATE;
	}
	const QByteArray bytes(static_cast<const char *>(data), len);
	QString e;
	if (!core->previewWidget()->loadFromMemory(bytes, e)) {
		setErr(errMsg, errBufLen, e.toUtf8().constData());
		return PDF_EDIT_ERR_IO;
	}
	return PDF_EDIT_OK;
#else
	(void)h; (void)data; (void)len; (void)errMsg; (void)errBufLen;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfModule_Preview_ReloadFromMemory(PdfHandle h, const void *data, int len,
											   char *errMsg, int errBufLen)
{
#if SCPDF_HAS_EDIT
	PdfModuleCore *core = reinterpret_cast<PdfModuleCore *>(h);
	if (!core || !data || len <= 0) {
		setErr(errMsg, errBufLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	if (!core->previewWidget()) {
		setErr(errMsg, errBufLen, "预览未附加（请先 PdfModule_Preview_Attach）");
		return PDF_EDIT_ERR_STATE;
	}
	const QByteArray bytes(static_cast<const char *>(data), len);
	QString e;
	if (!core->previewWidget()->reloadFromMemory(bytes, e)) {
		setErr(errMsg, errBufLen, e.toUtf8().constData());
		return PDF_EDIT_ERR_IO;
	}
	return PDF_EDIT_OK;
#else
	(void)h; (void)data; (void)len; (void)errMsg; (void)errBufLen;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_BindPreview(PdfEditHandle hEdit, PdfHandle hPreview)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	scpdf::PdfEditSession *s = guard.session;
	PdfModuleCore *core = reinterpret_cast<PdfModuleCore *>(hPreview);
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (!core) return PDF_EDIT_ERR_INVALID_ARG;
	if (!s->valid()) return PDF_EDIT_ERR_NOT_OPEN;
	if (!core->previewWidget()) return PDF_EDIT_ERR_STATE;

	// 重新绑定前先解绑旧预览（移除旧 overlay / 清理旧桥接）
	s->unbindPreview();

	QPointer<PdfModuleCore> corePtr(core);
	QString e;
	const scpdf::PdfEditSession::PreviewReloadFn reload =
		[corePtr](const QByteArray &data, QString &err) -> bool {
			if (!corePtr || !corePtr->previewWidget()) {
				err = QStringLiteral("预览宿主已销毁");
				return false;
			}
			return corePtr->previewWidget()->reloadFromMemory(data, err);
		};
	if (!s->bindPreview(reload, e)) return s->lastErrorCode();

	// 安装 Qt 手势 overlay（后端直接调用会话；overlay 由预览控件持有生命周期）
	scpdf::PdfEditSession *sessionPtr = s;
	PdfPreviewWidget *preview = core->previewWidget();
	auto *backend = new scpdf::PdfEditSessionOverlayBackend(sessionPtr);
	auto *overlay = new PdfEditOverlay(backend, preview);
	core->installEditOverlay(overlay);
	core->applyEditTool(s->tool(), s->toolAnnotStyle());

	// 宿主/用户用 loadPdf/loadFromMemory 加载其它文档时，预览控件通知会话解除绑定
	preview->setEditDetachHook([sessionPtr]() {
		if (sessionPtr) sessionPtr->detachPreviewBinding();
	});

	// M6 复审：内容级编辑通过会话工作副本渲染器只刷新脏页；整篇重载只在页树/结构变化时触发
	preview->setEditPageRenderer([sessionPtr](int page, int widthPx, int heightPx, QString &err) -> QImage {
		err.clear();
		if (!sessionPtr || !sessionPtr->valid()) {
			err = QStringLiteral("会话已关闭");
			return QImage();
		}
		scpdf::EditRenderBuffer buf;
		QString e;
		if (!sessionPtr->renderPage(page, widthPx, heightPx, 3, buf, e)) {
			err = e;
			return QImage();
		}
		QImage img(buf.width, buf.height, QImage::Format_RGBA8888);
		if (img.isNull() || !buf.data) {
			std::free(buf.data);
			err = QStringLiteral("分配预览图像失败");
			return QImage();
		}
		const int rowBytes = buf.width * 4;
		for (int y = 0; y < buf.height; ++y) {
			std::memcpy(img.scanLine(y), buf.data + static_cast<size_t>(y) * static_cast<size_t>(buf.stride),
						static_cast<size_t>(rowBytes));
		}
		std::free(buf.data);
		return img;
	});
	s->setPreviewDirtySink([corePtr](const QVector<int> &pages) -> bool {
		if (!corePtr || !corePtr->previewWidget()) return false;
		return corePtr->previewWidget()->refreshDirtyPages(pages);
	});
	s->setPreviewFlushCheck([corePtr]() -> bool {
		return corePtr && corePtr->previewWidget() && corePtr->previewWidget()->hasEditPageRenderer();
	});

	// M6 复审：overlay 错误与涂黑选区信号接到 Core，避免声明后悬空无人接收
	if (PdfEditOverlay *installed = preview->editOverlay()) {
		QObject::connect(installed, &PdfEditOverlay::errorOccurred,
						 core, &PdfModuleCore::editOverlayError);
		QObject::connect(installed, &PdfEditOverlay::redactionReady,
						 core, &PdfModuleCore::editRedactionReady);
	}

	s->setToolSink([corePtr](int tool, const PdfEditAnnotStyle &style) {
		if (corePtr) corePtr->applyEditTool(tool, style);
	});
	s->setPreviewCleanup([corePtr]() {
		if (!corePtr) return;
		if (corePtr->previewWidget()) {
			corePtr->previewWidget()->setEditDetachHook(nullptr);
			corePtr->previewWidget()->clearEditPageRenderer();
			corePtr->removeEditOverlay();
		} else {
			corePtr->removeEditOverlay();
		}
	});
	return PDF_EDIT_OK;
#else
	(void)hEdit; (void)hPreview;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_SetAutoPreviewRefresh(PdfEditHandle hEdit, int enabled)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	s->setAutoPreviewRefresh(enabled != 0);
	return PDF_EDIT_OK;
#else
	(void)hEdit; (void)enabled;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_RefreshPreview(PdfEditHandle hEdit)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	QString e;
	if (!s->refreshPreview(e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)hEdit;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_SetTool(PdfEditHandle hEdit, int tool, const PdfEditAnnotStyle *annotStyle)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	PdfEditAnnotStyle st;
	if (annotStyle && !normalizeAnnotStyle(annotStyle, st)) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!s->setTool(tool, annotStyle ? &st : nullptr, e)) return s->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)hEdit; (void)tool; (void)annotStyle;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_GetTool(PdfEditHandle hEdit)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	const scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	return s->tool();
#else
	(void)hEdit;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_SetChangedCallback(PdfEditHandle hEdit, PdfEditChangedCallback cb, void *userData)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	s->setChangedCallback(cb, userData);
	return PDF_EDIT_OK;
#else
	(void)hEdit; (void)cb; (void)userData;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_SetProgressCallback(PdfEditHandle hEdit, PdfEditProgressCallback cb, void *userData)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	s->setProgressCallback(cb, userData);
	return PDF_EDIT_OK;
#else
	(void)hEdit; (void)cb; (void)userData;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

// ---------------------------------------------------------------------------
// 无窗口视图（M1 后续 + M4）—— 会话层 src/View/PdfViewSession，复用 Engine 层 IPdfDocument
// 口径：page 一律 1-based（会话/Engine 层 0-based，在此 ±1）
// ---------------------------------------------------------------------------

PDF_API int PdfView_Open(const char *pdfPath, const char *password, int engine,
						 PdfViewHandle *outHandle, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	if (!pdfPath || !outHandle) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outHandle = nullptr;
	if (engine < 0 || engine > 2) {
		setErr(err, errLen, "engine 取值非法（0 Auto / 1 Poppler / 2 MuPDF）");
		return PDF_EDIT_ERR_INVALID_ARG;
	}

	auto *v = new (std::nothrow) scpdf::PdfViewSession();
	if (!v) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}

	QString e;
	if (!v->open(QString::fromUtf8(pdfPath),
				 password ? QString::fromUtf8(password) : QString(), engine, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		const int code = v->lastErrorCode();
		delete v;
		return code;
	}
	*outHandle = reinterpret_cast<PdfViewHandle>(v);
	return PDF_EDIT_OK;
#else
	(void)pdfPath; (void)password; (void)engine; (void)outHandle;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfView_OpenFromMemory(const void *data, int len, const char *password, int engine,
								   PdfViewHandle *outHandle, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	if (!data || len <= 0 || !outHandle) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outHandle = nullptr;
	if (engine < 0 || engine > 2) {
		setErr(err, errLen, "engine 取值非法（0 Auto / 1 Poppler / 2 MuPDF）");
		return PDF_EDIT_ERR_INVALID_ARG;
	}

	auto *v = new (std::nothrow) scpdf::PdfViewSession();
	if (!v) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}

	// 深拷贝进 QByteArray，宿主调用返回后可立即释放/复写原缓冲
	const QByteArray bytes(static_cast<const char *>(data), len);
	QString e;
	if (!v->openFromMemory(bytes, password ? QString::fromUtf8(password) : QString(), engine, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		const int code = v->lastErrorCode();
		delete v;
		return code;
	}
	*outHandle = reinterpret_cast<PdfViewHandle>(v);
	return PDF_EDIT_OK;
#else
	(void)data; (void)len; (void)password; (void)engine; (void)outHandle;
	return unsupported(err, errLen);
#endif
}

PDF_API void PdfView_Close(PdfViewHandle h)
{
#if SCPDF_HAS_EDIT
	delete viewSession(h);
#else
	(void)h;
#endif
}

PDF_API int PdfView_GetPageCount(PdfViewHandle h)
{
#if SCPDF_HAS_EDIT
	const scpdf::PdfViewSession *v = viewSession(h);
	return v ? v->pageCount() : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfView_GetPageInfo(PdfViewHandle h, int page, PdfViewPageInfo *out)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfViewSession *v = viewSession(h);
	if (!v) return PDF_EDIT_ERR_NOT_OPEN;
	if (!out || out->h.structSize < static_cast<int>(sizeof(PdfViewPageInfo))) return PDF_EDIT_ERR_INVALID_ARG;
	QString e;
	if (!v->getPageInfo(page - 1, *out, e)) return v->lastErrorCode();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)out;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API void PdfView_SetEngine(PdfViewHandle h, int engine)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfViewSession *v = viewSession(h);
	if (v) v->setEngine(engine);
#else
	(void)h; (void)engine;
#endif
}

PDF_API int PdfView_GetEngineName(PdfViewHandle h, char *buf, int bufLen)
{
#if SCPDF_HAS_EDIT
	const scpdf::PdfViewSession *v = viewSession(h);
	if (!v || !buf || bufLen <= 0) return 0;
	const QByteArray ba = v->engineName().toUtf8();
	if (ba.isEmpty()) return 0;
	const int n = qMin(static_cast<int>(ba.size()), bufLen - 1);
	std::memcpy(buf, ba.constData(), static_cast<size_t>(n));
	buf[n] = '\0';
	return n;
#else
	(void)h; (void)buf; (void)bufLen;
	return 0;
#endif
}

PDF_API int PdfView_RenderPage(PdfViewHandle h, int page, int widthPx, int heightPx,
							   int flags, PdfImageView *out, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfViewSession *v = viewSession(h);
	if (!v) return PDF_EDIT_ERR_NOT_OPEN;
	if (!out) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*out = PdfImageView{nullptr, 0, 0, 0, 0};

	unsigned char *data = nullptr;
	int stride = 0, w = 0, hpx = 0;
	QString e;
	if (!v->renderPage(page - 1, widthPx, heightPx, flags, &data, &stride, &w, &hpx, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return v->lastErrorCode();
	}
	out->data = data;
	out->width = w;
	out->height = hpx;
	out->stride = stride;
	out->format = 0;      // RGBA8888
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)widthPx; (void)heightPx; (void)flags; (void)out;
	return unsupported(err, errLen);
#endif
}

PDF_API void PdfView_FreeImage(PdfImageView *view)
{
	if (!view) return;
	std::free(const_cast<unsigned char *>(view->data));
	view->data = nullptr;
	view->width = 0;
	view->height = 0;
	view->stride = 0;
	view->format = 0;
}

PDF_API int PdfView_FindText(PdfViewHandle h, const char *query, int page,
							 int caseSensitive, PdfEditTextHit **outHits, int *outCount,
							 char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfViewSession *v = viewSession(h);
	if (!v) return PDF_EDIT_ERR_NOT_OPEN;
	if (!query || !outHits || !outCount) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outHits = nullptr;
	*outCount = 0;

	// C API page 1-based；page < 0（-1）表示全部页
	if (page == 0) return PDF_EDIT_OK;
	const int sessionPage = page < 0 ? -1 : page - 1;

	QVector<scpdf::PdfViewSession::TextHit> found;
	QString e;
	if (!v->findText(QString::fromUtf8(query), sessionPage, caseSensitive != 0, found, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return v->lastErrorCode();
	}
	if (found.isEmpty()) return PDF_EDIT_OK;

	const int count = found.size();
	PdfEditTextHit *hits = static_cast<PdfEditTextHit *>(std::calloc(static_cast<size_t>(count), sizeof(PdfEditTextHit)));
	if (!hits) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}
	for (int i = 0; i < count; ++i) {
		const auto &src = found[i];
		hits[i].page = src.page + 1;      // 0-based -> 1-based
		hits[i].quadCount = src.quads.size();
		PdfEditQuad *quads = nullptr;
		if (hits[i].quadCount > 0) {
			quads = static_cast<PdfEditQuad *>(std::calloc(static_cast<size_t>(hits[i].quadCount), sizeof(PdfEditQuad)));
			if (!quads) {
				for (int k = 0; k < i; ++k) std::free(hits[k].quads);
				std::free(hits);
				setErr(err, errLen, "内存不足");
				return PDF_EDIT_ERR_OOM;
			}
			for (int q = 0; q < hits[i].quadCount; ++q)
				quads[q] = src.quads[q];
		}
		hits[i].quads = quads;
	}
	*outHits = hits;
	*outCount = count;
	return PDF_EDIT_OK;
#else
	(void)h; (void)query; (void)page; (void)caseSensitive; (void)outHits; (void)outCount;
	return unsupported(err, errLen);
#endif
}

// M6：编辑态渲染（工作副本，page 为 0-based；输出缓冲用 PdfView_FreeImage 释放）
PDF_API int PdfEdit_RenderPage(PdfEditHandle hEdit, int page, int widthPx, int heightPx,
							   int flags, PdfImageView *out, char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	EditHandleGuard guard(hEdit);
	scpdf::PdfEditSession *s = guard.session;
	if (!s) {
		setErr(err, errLen, "会话未打开");
		return PDF_EDIT_ERR_NOT_OPEN;
	}
	if (!out) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*out = PdfImageView{nullptr, 0, 0, 0, 0};

	scpdf::EditRenderBuffer buf;
	QString e;
	if (!s->renderPage(page, widthPx, heightPx, flags, buf, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return s->lastErrorCode();
	}
	out->data = buf.data;
	out->width = buf.width;
	out->height = buf.height;
	out->stride = buf.stride;
	out->format = 0;      // RGBA8888
	return PDF_EDIT_OK;
#else
	(void)hEdit; (void)page; (void)widthPx; (void)heightPx; (void)flags; (void)out;
	return unsupported(err, errLen);
#endif
}

PDF_API int PdfView_GetTextQuadsInRects(PdfViewHandle h, int page,
										const PdfEditRect *rects, int rectCount,
										PdfEditQuad **outQuads, int *outCount,
										char *err, int errLen)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfViewSession *v = viewSession(h);
	if (!v) return PDF_EDIT_ERR_NOT_OPEN;
	if (!outQuads || !outCount || rectCount < 0 || (rectCount > 0 && !rects)) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outQuads = nullptr;
	*outCount = 0;
	// C API page 1-based
	if (page < 1) {
		setErr(err, errLen, "page 越界（1-based）");
		return PDF_EDIT_ERR_INVALID_ARG;
	}

	QVector<PdfEditQuad> quads;
	QString e;
	if (!v->textQuadsInRects(page - 1, rects, rectCount, quads, e)) {
		setErr(err, errLen, e.toUtf8().constData());
		return v->lastErrorCode();
	}
	if (quads.isEmpty()) return PDF_EDIT_OK;
	PdfEditQuad *arr = allocQuadArray(quads);
	if (!arr) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}
	*outQuads = arr;
	*outCount = quads.size();
	return PDF_EDIT_OK;
#else
	(void)h; (void)page; (void)rects; (void)rectCount; (void)outQuads; (void)outCount;
	return unsupported(err, errLen);
#endif
}
