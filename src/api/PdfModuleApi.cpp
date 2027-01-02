#include "scChatPdfApi.h"
#include "PdfModuleCore.h"

#include <QByteArray>
#include <QString>
#include <cstring>

PdfHandle PdfModule_Create()
{
	return new PdfModuleCore();
}

void PdfModule_Destroy(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	delete core;
}

namespace {

void writeExportErr(char* errMsg, int errBufLen, const char* text)
{
	if (!errMsg || errBufLen <= 0) return;
	const QByteArray ba = QByteArray::fromRawData(text ? text : "", text ? static_cast<int>(std::strlen(text)) : 0);
	int cut = qMin(ba.size(), errBufLen - 1);
	memcpy(errMsg, ba.constData(), static_cast<size_t>(cut));
	errMsg[cut] = 0;
}

} // namespace

int PdfModule_ExportHtmlToPdf(
	PdfHandle h,
	const char* html,
	const char* outPath,
	const PdfExportConf* cfg,
	char* errMsg,
	int errBufLen
)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	if (!core) { writeExportErr(errMsg, errBufLen, "句柄为空"); return -1; }
	if (!html) { writeExportErr(errMsg, errBufLen, "html 为空"); return -1; }
	if (!outPath) { writeExportErr(errMsg, errBufLen, "outPath 为空"); return -1; }
	return core->exportHtmlToPdf(QString::fromUtf8(html), QString::fromUtf8(outPath), cfg, errMsg, errBufLen);
}

int PdfModule_ExportHtmlToPdfEx(
	PdfHandle h,
	const char* html,
	const char* outPath,
	const PdfExportConf* cfg,
	const PdfExportOptions* opt,
	char* errMsg,
	int errBufLen
)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	if (!core) { writeExportErr(errMsg, errBufLen, "句柄为空"); return -1; }
	if (!html) { writeExportErr(errMsg, errBufLen, "html 为空"); return -1; }
	if (!outPath) { writeExportErr(errMsg, errBufLen, "outPath 为空"); return -1; }
	return core->exportHtmlToPdfEx(QString::fromUtf8(html), QString::fromUtf8(outPath), cfg, opt, errMsg, errBufLen);
}

int PdfModule_Preview_Attach(PdfHandle h, PdfWinformId hostWid)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	return core->attachPreview(hostWid);
}

int PdfModule_Preview_Load(PdfHandle h, const char* pdfPath, char* errMsg, int errBufLen)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	return core->loadPdf(QString::fromUtf8(pdfPath), errMsg, errBufLen);
}

void PdfModule_Preview_Detach(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	core->detachPreview();
}

void PdfModule_Preview_ZoomIn(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	if(w) w->zoomIn();
}
void PdfModule_Preview_ZoomOut(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	if(w) w->zoomOut();
}
void PdfModule_Preview_PrevPage(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	if(w) w->prevPage();
}
void PdfModule_Preview_NextPage(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	if(w) w->nextPage();
}
int PdfModule_Preview_GetPageCount(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	return w ? w->pageCount() : 0;
}
int PdfModule_Preview_GetCurrentPage(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	return w ? w->currentPage() : 0;
}
void PdfModule_Preview_SetPage(PdfHandle h, int pageIdx)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	if(w) w->setPage(pageIdx);
}
bool PdfModule_Preview_SearchText(PdfHandle h, const char* text)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core->previewWidget();
	if(!w) return false;
	return w->searchText(QString::fromUtf8(text));
}

void PdfModule_Preview_SetEngine(PdfHandle h, int engine)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	if (!core) return;

	scpdf::PdfEngineId id = scpdf::PdfEngineId::Auto;
	switch (engine) {
		case 0: id = scpdf::PdfEngineId::Auto;    break;
		case 1: id = scpdf::PdfEngineId::Poppler; break;
		case 2: id = scpdf::PdfEngineId::MuPDF;   break;
		default: return;   // 非法值忽略，保持当前设置
	}
	core->setEngine(id);
}

int PdfModule_Preview_GetEngineName(PdfHandle h, char* buf, int bufLen)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	if (!core || !buf || bufLen <= 0) return 0;

	const QByteArray ba = core->engineName().toUtf8();
	const int n = qMin(static_cast<int>(ba.size()), bufLen - 1);
	if (n > 0) std::memcpy(buf, ba.constData(), static_cast<size_t>(n));
	buf[n] = '\0';
	return n;
}

// ============================================================================
/// version 2.0.0  author: lzj  2026-12-26
// [公共接口 - v2.0.0 冻结] C API 实现区，与 include/scChatPdfApi.h 冻结块一一对应，勿随意改动
// ============================================================================

void PdfModule_Preview_SetViewMode(PdfHandle h, int mode)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	if (w) w->setViewMode(mode);
}

int PdfModule_Preview_GetViewMode(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	return w ? w->viewMode() : 0;
}

void PdfModule_Preview_SetZoomPercent(PdfHandle h, int percent)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	if (w) w->setZoomPercent(percent);
}

int PdfModule_Preview_GetZoomPercent(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	return w ? w->zoomPercent() : 100;
}

void PdfModule_Preview_SetFitMode(PdfHandle h, int mode)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	if (w) w->setFitMode(mode);
}

void PdfModule_Preview_ScrollToPage(PdfHandle h, int pageIdx)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	if (w) w->scrollToPage(pageIdx);
}

void PdfModule_Preview_SetPageChangedCallback(PdfHandle h, PdfPageChangedCallback cb, void* userData)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	if (core) core->setPageChangedCallback(cb, userData);
}

void PdfModule_Preview_SetCanvasColor(PdfHandle h, unsigned int rgb)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	if (w) w->setCanvasColor(rgb);
}

// ======== [公共接口 - v2.0.0 冻结 结束] ========

// ============================================================================
// v3.0 之后追加：预览搜索高亮/定位（实现于 PdfPreviewWidget，与 v2 SearchText 共用命中缓存）
// ============================================================================
int PdfModule_Preview_SearchHighlight(PdfHandle h, const char* query)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	if (!w || !query) return 0;
	return w->searchTextHighlight(QString::fromUtf8(query));
}

int PdfModule_Preview_SearchGetHitCount(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	return w ? w->searchHitCount() : 0;
}

int PdfModule_Preview_SearchGetCurrentHit(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	return w ? w->currentSearchHit() : -1;
}

int PdfModule_Preview_SearchPrev(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	return w ? w->gotoPrevSearchHit() : -1;
}

int PdfModule_Preview_SearchNext(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	return w ? w->gotoNextSearchHit() : -1;
}

int PdfModule_Preview_SearchClear(PdfHandle h)
{
	auto core = reinterpret_cast<PdfModuleCore*>(h);
	auto w = core ? core->previewWidget() : nullptr;
	if (w) w->clearSearchHighlight();
	return 0;
}
