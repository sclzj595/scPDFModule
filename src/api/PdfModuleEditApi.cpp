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
//   - 其余为桩：统一返回 PDF_EDIT_ERR_UNSUPPORTED，随 M6~M7 逐步落地。
// ============================================================================

#include "scChatPdfEditApi.h"

#include <cstdlib>
#include <cstring>
#include <new>

#if SCPDF_HAS_EDIT
#include "PdfEditSession.h"
#include "PdfEditSave.h"
#include "PdfViewSession.h"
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

int unsupported(char *err, int errLen)
{
	setErr(err, errLen, "v3 该接口尚未实现（见 docs/EDIT_V3_SCHEDULE.md M2~M7）");
	return PDF_EDIT_ERR_UNSUPPORTED;
}

#if SCPDF_HAS_EDIT

inline void *toSession(PdfEditHandle h) { return reinterpret_cast<void *>(h); }

scpdf::PdfEditSession *session(PdfEditHandle h)
{
	return reinterpret_cast<scpdf::PdfEditSession *>(h);
}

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
	if (!in) return true;
	if (in->h.structSize < static_cast<int>(sizeof(PdfEditAnnotStyle))) return false;
	out = *in;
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
	if (!s) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}

	QString e;
	if (!s->open(QString::fromUtf8(pdfPath),
				 password ? QString::fromUtf8(password) : QString(), e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		const int code = s->lastErrorCode();
		delete s;
		return code;
	}
	*outHandle = toSession(s);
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
	if (!s) {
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
		delete s;
		return code;
	}
	*outHandle = toSession(s);
	return PDF_EDIT_OK;
#else
	(void)data; (void)len; (void)password; (void)outHandle;
	return unsupported(err, errLen);
#endif
}

PDF_API void PdfEdit_Close(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	delete session(h);
#else
	(void)h;
#endif
}

PDF_API int PdfEdit_GetPageCount(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	const scpdf::PdfEditSession *s = session(h);
	return s ? s->pageCount() : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_GetPageInfo(PdfEditHandle h, int page, PdfEditPageInfo *out)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfEditSession *s = session(h);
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
	const scpdf::PdfEditSession *s = session(h);
	return (s && s->isModified()) ? 1 : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_LastError(PdfEditHandle h, char *buf, int bufLen)
{
#if SCPDF_HAS_EDIT
	const scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	return s->undo() ? PDF_EDIT_OK : s->lastErrorCode();
#else
	(void)h;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_Redo(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfEditSession *s = session(h);
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	return s->redo() ? PDF_EDIT_OK : s->lastErrorCode();
#else
	(void)h;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_CanUndo(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	const scpdf::PdfEditSession *s = session(h);
	return (s && s->canUndo()) ? 1 : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_CanRedo(PdfEditHandle h)
{
#if SCPDF_HAS_EDIT
	const scpdf::PdfEditSession *s = session(h);
	return (s && s->canRedo()) ? 1 : 0;
#else
	(void)h;
	return 0;
#endif
}

PDF_API int PdfEdit_SetHistoryLimit(PdfEditHandle h, int maxSteps, int maxSnapshotBytes)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfEditSession *s = session(h);
	if (!s) return PDF_EDIT_ERR_NOT_OPEN;
	if (maxSteps > 0) {
		s->setMaxSteps(maxSteps);
	}
	// maxSnapshotBytes 暂未启用（快照法按步数封顶）；预留参数，M7 调整
	(void)maxSnapshotBytes;
	return PDF_EDIT_OK;
#else
	(void)h; (void)maxSteps; (void)maxSnapshotBytes;
	return PDF_EDIT_ERR_UNSUPPORTED;
#endif
}

PDF_API int PdfEdit_BeginBatch(PdfEditHandle h, const char *name)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
	if (!s || !outPath) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	QString e;
	if (!s->saveToFile(QString::fromUtf8(outPath), normalizeOpt(opt), e)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		return s->lastErrorCode();
	}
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
	scpdf::PdfEditSession *s = session(h);
	if (!s || !outData || !outLen) {
		setErr(err, errLen, "参数非法");
		return PDF_EDIT_ERR_INVALID_ARG;
	}
	*outData = nullptr;
	*outLen = 0;

	QByteArray data;
	QString e;
	if (!s->serializeCurrent(normalizeOpt(opt), data, e, /*subsetFonts=*/true)) {
		setErr(err, errLen, s->lastErrorMessage().toUtf8().constData());
		return s->lastErrorCode();
	}
	if (data.isEmpty()) {
		setErr(err, errLen, "序列化结果为空");
		return PDF_EDIT_ERR_INTERNAL;
	}

	void *buf = std::malloc(static_cast<size_t>(data.size()));
	if (!buf) {
		setErr(err, errLen, "内存不足");
		return PDF_EDIT_ERR_OOM;
	}
	std::memcpy(buf, data.constData(), static_cast<size_t>(data.size()));
	*outData = buf;
	*outLen = data.size();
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
	(void)h; (void)userPassword; (void)ownerPassword; (void)permissions;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

// ---------------------------------------------------------------------------
// 页面 / 文档操作（M2）
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_DeletePages(PdfEditHandle h, const int *pages, int count)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
	if (!s || !srcPath) {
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
	scpdf::PdfEditSession *s = session(h);
	if (!s || !outPath) {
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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

// ---------------------------------------------------------------------------
// 标注 / 水印 / 签名（M4~M5）
// ---------------------------------------------------------------------------

PDF_API int PdfEdit_AddTextMarkup(PdfEditHandle h, int page,
								  const PdfEditQuad *quads, int quadCount,
								  int kind, const PdfEditAnnotStyle *style)
{
#if SCPDF_HAS_EDIT
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	scpdf::PdfEditSession *s = session(h);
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
	(void)h; (void)out; (void)count;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API void PdfEdit_FreeFormFields(PdfEditFormFieldInfo *fields, int count)
{
	(void)fields; (void)count;
}

PDF_API int PdfEdit_SetFormFieldValue(PdfEditHandle h, const char *fieldName, const char *value)
{
	(void)h; (void)fieldName; (void)value;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_FlattenForm(PdfEditHandle h, int flags)
{
	(void)h; (void)flags;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_RedactRects(PdfEditHandle h, int page,
								const PdfEditRect *rects, int count,
								const PdfEditRedactOptions *opt)
{
	(void)h; (void)page; (void)rects; (void)count; (void)opt;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_RedactQuads(PdfEditHandle h, int page,
								const PdfEditQuad *quads, int count,
								const PdfEditRedactOptions *opt)
{
	(void)h; (void)page; (void)quads; (void)count; (void)opt;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_RedactSearchText(PdfEditHandle h, const char *query,
									 int page, const PdfEditRedactOptions *opt)
{
	(void)h; (void)query; (void)page; (void)opt;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_ReplaceText(PdfEditHandle h, const char *oldText, const char *newText,
								int page, const PdfEditTextStyle *style)
{
	(void)h; (void)oldText; (void)newText; (void)page; (void)style;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_Optimize(PdfEditHandle h, const PdfEditOptimizeOptions *opt,
							 char *err, int errLen)
{
	(void)h; (void)opt;
	return unsupported(err, errLen);
}

// ---------------------------------------------------------------------------
// 预览联动 / 编辑工具模式（M6）
// ---------------------------------------------------------------------------

PDF_API int PdfModule_Preview_LoadFromMemory(PdfHandle h, const void *data, int len,
											 char *errMsg, int errBufLen)
{
	(void)h; (void)data; (void)len; (void)errMsg; (void)errBufLen;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfModule_Preview_ReloadFromMemory(PdfHandle h, const void *data, int len,
											   char *errMsg, int errBufLen)
{
	(void)h; (void)data; (void)len; (void)errMsg; (void)errBufLen;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_BindPreview(PdfEditHandle hEdit, PdfHandle hPreview)
{
	(void)hEdit; (void)hPreview;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_SetAutoPreviewRefresh(PdfEditHandle hEdit, int enabled)
{
	(void)hEdit; (void)enabled;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_RefreshPreview(PdfEditHandle hEdit)
{
	(void)hEdit;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_SetTool(PdfEditHandle hEdit, int tool, const PdfEditAnnotStyle *annotStyle)
{
	(void)hEdit; (void)tool; (void)annotStyle;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_GetTool(PdfEditHandle hEdit)
{
	(void)hEdit;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_SetChangedCallback(PdfEditHandle hEdit, PdfEditChangedCallback cb, void *userData)
{
	(void)hEdit; (void)cb; (void)userData;
	return PDF_EDIT_ERR_UNSUPPORTED;
}

PDF_API int PdfEdit_SetProgressCallback(PdfEditHandle hEdit, PdfEditProgressCallback cb, void *userData)
{
	(void)hEdit; (void)cb; (void)userData;
	return PDF_EDIT_ERR_UNSUPPORTED;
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

// 编辑态渲染（工作副本）仍为桩，随 M6 编辑态预览落地
PDF_API int PdfEdit_RenderPage(PdfEditHandle hEdit, int page, int widthPx, int heightPx,
							   int flags, PdfImageView *out, char *err, int errLen)
{
	(void)hEdit; (void)page; (void)widthPx; (void)heightPx; (void)flags; (void)out;
	return unsupported(err, errLen);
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
