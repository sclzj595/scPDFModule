#include "PdfPreviewWidget.h"
#include "PrivateExport.h"
#include "PdfEngineFactory.h"
#include "PdfEditOverlay.h"
#include "PdfRenderLimits.h"
#include "PdfRenderService.h"

#include <QEvent>
#include <QFrame>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <utility>

// ============================================================================
/// version 2.0.0  author: lzj  2026-12-26
// [v2.0.0 实现区] 对外语义由 scChatPdfApi.h 冻结，内部实现可调但不得改变公共语义
// ============================================================================

namespace {

constexpr double kMinScale = scpdf::kPdfRenderMinScale;
constexpr double kMaxScale = scpdf::kPdfRenderMaxScale;
constexpr double kCanvasPad = 12.0;                    // 连续模式画布四周留白
constexpr double kPageGap = 12.0;                      // 连续模式页间距
constexpr int    kMaxCachedPages = 8;                  // 页面位图缓存上限（页数）
constexpr qint64 kMaxCacheBytes = 96LL * 1024 * 1024;  // 页面位图缓存上限（字节）
constexpr qint64 kServiceCacheBytes = 48LL * 1024 * 1024; // 后台渲染服务内部缓存上限（避免与控件 LRU 双份膨胀）
constexpr int    kPrerenderDelayMs = 120;              // 滚动停止后预渲染相邻页的防抖
constexpr int    kResizeFitDelayMs = 80;               // viewport 尺寸变化后重算适应缩放的防抖

// 页面卡片视觉（与 Electron 壳 .page-frame 同规格，源 shared/theme/tokens.json）
constexpr double kCardRadius = 12.0;                   // card 圆角
constexpr double kCardBorderW = 1.0;                   // 常规页边框宽
constexpr double kCurrentBorderW = 2.0;                // 当前页描边宽（Electron 1.5px @dpr 取 2）
inline QColor currentPageStroke() { return QColor(0x4F, 0x46, 0xE5); }   // indigo 主色
inline QColor cardBorderColor()   { return QColor(0, 0, 0, 36); }        // 常规页 1px 灰边

// Poppler 搜索返回未旋转页坐标；换算成页面显示坐标（与 PdfViewSession 同口径）
QRectF unrotatedSearchRectToDisplay(const QRectF &r, int rot, double dispW, double dispH)
{
	rot = ((rot % 360) + 360) % 360;
	if (rot == 0) return r;
	const bool swap = (rot == 90 || rot == 270);
	const double wu = swap ? dispH : dispW;   // 未旋转页宽
	const double hu = swap ? dispW : dispH;   // 未旋转页高
	switch (rot) {
	case 90:  return QRectF(hu - r.y() - r.height(), r.x(), r.height(), r.width());
	case 180: return QRectF(wu - r.x() - r.width(), hu - r.y() - r.height(), r.width(), r.height());
	case 270: return QRectF(r.y(), wu - r.x() - r.width(), r.height(), r.width());
	}
	return r;
}

inline QPoint mouseGlobalPos(const QMouseEvent *e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	return e->globalPosition().toPoint();
#else
	return e->globalPos();
#endif
}

} // namespace

// ============================================================================
// 画布：铺在 QScrollArea 里，负责把页面位图画出来；内容大于视口时支持按住左键拖拽平移
// ============================================================================
class PdfPageCanvas : public QWidget
{
public:
	explicit PdfPageCanvas(PdfPreviewWidget *owner)
		: QWidget(nullptr), m_owner(owner)
	{
		setAttribute(Qt::WA_OpaquePaintEvent, true);
	}

	void cancelDrag()
	{
		m_dragging = false;
		unsetCursor();
	}

protected:
	void paintEvent(QPaintEvent *event) override
	{
		const QRect clip = event->rect();
		const bool single = (m_owner->m_viewMode == PdfPreviewWidget::ViewSinglePage);

		// 先同步渲染（命中缓存直接取）本帧可见页，再开 QPainter 绘制
		QVector<int> pages;
		if (m_owner->m_pdfDoc && !m_owner->m_pageRects.isEmpty()) {
			if (single) {
				pages.append(m_owner->m_currentPage);
			} else {
				const QRectF clipF(clip);
				for (int i = 0; i < static_cast<int>(m_owner->m_pageRects.size()); ++i) {
					if (m_owner->m_pageRects.at(i).intersects(clipF)) pages.append(i);
				}
			}
		}
		QHash<int, QImage> images;
		for (int p : pages) images.insert(p, m_owner->pageImage(p));

		QPainter painter(this);
		painter.fillRect(clip, m_owner->m_canvasColor);
		painter.setRenderHint(QPainter::Antialiasing, true);
		painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

		// 页面卡片：圆角裁剪位图 + 边框；当前页 indigo 描边（与 Electron 壳同视觉）
		const auto drawCard = [&](int pageIndex, const QRectF &pr) {
			const QImage img = images.value(pageIndex);
			const bool current = (pageIndex == m_owner->m_currentPage);

			QPainterPath card;
			card.addRoundedRect(pr, kCardRadius, kCardRadius);
			painter.save();
			painter.setClipPath(card);
			if (!img.isNull()) painter.drawImage(pr, img);
			else painter.fillRect(pr, Qt::white);
			m_owner->drawPageSearchHighlights(painter, pageIndex, pr);
			painter.restore();

			// 边框路径向内收半个笔宽，避免描边溢出页面矩形
			const double inset = (current ? kCurrentBorderW : kCardBorderW) / 2.0 + 0.5;
			QPainterPath stroke;
			stroke.addRoundedRect(pr.adjusted(inset, inset, -inset, -inset), kCardRadius, kCardRadius);
			QPen pen(current ? currentPageStroke() : cardBorderColor());
			pen.setWidthF(current ? kCurrentBorderW : kCardBorderW);
			pen.setCosmetic(false);
			painter.setPen(pen);
			painter.setBrush(Qt::NoBrush);
			painter.drawPath(stroke);
		};

		if (single) {
			if (!m_owner->m_pageRects.isEmpty()) {
				drawCard(m_owner->m_currentPage, m_owner->m_pageRects.at(0));
			}
			return;
		}

		for (int i : pages) {
			drawCard(i, m_owner->m_pageRects.at(i));
		}
	}

	void mousePressEvent(QMouseEvent *event) override
	{
		if (event->button() == Qt::LeftButton && m_owner->canPan()) {
			m_dragging = true;
			m_lastGlobal = mouseGlobalPos(event);
			setCursor(Qt::ClosedHandCursor);
			event->accept();
			return;
		}
		// 页面未溢出（不能平移）时不接管：事件向上冒泡，上层宿主可继续做点击翻页区
		QWidget::mousePressEvent(event);
	}

	void mouseMoveEvent(QMouseEvent *event) override
	{
		if (m_dragging) {
			const QPoint g = mouseGlobalPos(event);
			const QPoint d = g - m_lastGlobal;
			m_lastGlobal = g;
			QScrollBar *hs = m_owner->m_scrollArea->horizontalScrollBar();
			QScrollBar *vs = m_owner->m_scrollArea->verticalScrollBar();
			hs->setValue(hs->value() - d.x());
			vs->setValue(vs->value() - d.y());
			event->accept();
			return;
		}
		QWidget::mouseMoveEvent(event);
	}

	void mouseReleaseEvent(QMouseEvent *event) override
	{
		if (m_dragging && event->button() == Qt::LeftButton) {
			m_dragging = false;
			unsetCursor();
			event->accept();
			return;
		}
		QWidget::mouseReleaseEvent(event);
	}

private:
	PdfPreviewWidget *m_owner = nullptr;
	bool m_dragging = false;
	QPoint m_lastGlobal;
};

// ============================================================================
// PdfPreviewWidget：构造 / 文档加载 / 引擎 / 翻页 / 基础控制
// ============================================================================
PdfPreviewWidget::PdfPreviewWidget(QWidget *parent) : QWidget(parent)
{
	m_scrollArea = new QScrollArea(this);
	m_scrollArea->setObjectName(QStringLiteral("pdfPreviewScrollArea"));
	m_scrollArea->setFrameShape(QFrame::NoFrame);
	m_scrollArea->setWidgetResizable(false);
	m_scrollArea->setAlignment(Qt::AlignCenter);
	m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	m_scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

	m_canvas = new PdfPageCanvas(this);
	m_scrollArea->setWidget(m_canvas);
	m_scrollArea->viewport()->installEventFilter(this);

	QVBoxLayout *layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);
	layout->addWidget(m_scrollArea);

	// 画布底色：默认白，和旧版一致；scChat 可 SetCanvasColor 跟随主题
	setCanvasColor(0xFFFFFFFFu);

	connect(m_scrollArea->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) {
		if (!m_internalScroll && m_viewMode == ViewContinuous) updateCurrentPageFromScroll();
		schedulePrerender();
	});

	m_prerenderTimer = new QTimer(this);
	m_prerenderTimer->setSingleShot(true);
	connect(m_prerenderTimer, &QTimer::timeout, this, [this]() { prerenderAroundViewport(); });

	m_fitTimer = new QTimer(this);
	m_fitTimer->setSingleShot(true);
	connect(m_fitTimer, &QTimer::timeout, this, [this]() {
		if (m_pdfDoc && m_fitMode != FitNone) applyScale(computeFitScale(m_fitMode));
	});

	// 异步渲染服务：工作线程独立打开同一来源文档；UI 线程只贴图，不阻塞在整页光栅化上
	m_renderService.reset(new scpdf::PdfRenderService());
	m_renderService->setCacheBytes(kServiceCacheBytes);
	connect(m_renderService.get(), &scpdf::PdfRenderService::documentOpened,
			this, &PdfPreviewWidget::onRenderDocumentOpened);
	connect(m_renderService.get(), &scpdf::PdfRenderService::openFailed,
			this, &PdfPreviewWidget::onRenderOpenFailed);
	connect(m_renderService.get(), &scpdf::PdfRenderService::pageReady,
			this, &PdfPreviewWidget::onRenderPageReady);
	connect(m_renderService.get(), &scpdf::PdfRenderService::pageFailed,
			this, &PdfPreviewWidget::onRenderPageFailed);
}

PdfPreviewWidget::~PdfPreviewWidget()
{
	// 预览销毁等同换文档：先通知绑定会话解绑，避免会话残留回调/绑定到已销毁宿主
	detachEditForNewDocument();
	// 等待工作线程退出（cancel 会让排队中的请求直接跳过，不会新起整页渲染）
	if (m_renderService) {
		m_renderService->cancel();
		m_renderService.reset();
	}
}

bool PdfPreviewWidget::eventFilter(QObject *watched, QEvent *event)
{
	// 滚动条出现/消失或宿主 resize 都会改变 viewport 尺寸，处于适应模式时重算缩放
	if (m_scrollArea && watched == m_scrollArea->viewport() && event->type() == QEvent::Resize) {
		if (m_pdfDoc && m_fitMode != FitNone && m_fitTimer) {
			m_fitTimer->start(kResizeFitDelayMs);
		}
	}
	return QWidget::eventFilter(watched, event);
}

bool PdfPreviewWidget::loadPdf(const QString &pdfPath, QString &errorMsg)
{
	scpdf::PdfOpenOptions opt;
	opt.engine = m_engine;   // Auto 时由 PdfEngineFactory 读取 scChatPdf.ini 并自动回退

	scpdf::PdfError err;
	auto doc = scpdf::PdfEngineFactory::open(pdfPath, opt, err);
	if (!doc) {
		// 打开失败保留当前文档与编辑绑定，不破坏用户正在看的页面
		errorMsg = err.message.isEmpty() ? QStringLiteral("load pdf failed") : err.message;
		return false;
	}
	return loadDocumentInternal(std::move(doc), false, pdfPath, QByteArray(), errorMsg);
}

bool PdfPreviewWidget::loadFromMemory(const QByteArray &data, QString &errorMsg)
{
	scpdf::PdfOpenOptions opt;
	opt.engine = m_engine;
	scpdf::PdfError err;
	auto doc = scpdf::PdfEngineFactory::openFromMemory(data, opt, err);
	if (!doc) {
		errorMsg = err.message.isEmpty() ? QStringLiteral("load pdf from memory failed") : err.message;
		return false;
	}
	return loadDocumentInternal(std::move(doc), false, QString(), data, errorMsg);
}

bool PdfPreviewWidget::reloadFromMemory(const QByteArray &data, QString &errorMsg)
{
	scpdf::PdfOpenOptions opt;
	opt.engine = m_engine;
	scpdf::PdfError err;
	auto doc = scpdf::PdfEngineFactory::openFromMemory(data, opt, err);
	if (!doc) {
		// 重载失败保留当前预览文档，不破坏用户正在看的页面
		errorMsg = err.message.isEmpty() ? QStringLiteral("reload pdf from memory failed") : err.message;
		return false;
	}
	return loadDocumentInternal(std::move(doc), true, QString(), data, errorMsg);
}

bool PdfPreviewWidget::loadDocumentInternal(std::unique_ptr<scpdf::IPdfDocument> doc, bool preserveView,
											const QString &sourcePath, const QByteArray &sourceData,
											QString &errorMsg)
{
	if (!doc) {
		errorMsg = QStringLiteral("load pdf failed");
		return false;
	}

	const bool hadDoc = (m_pdfDoc != nullptr);
	const int oldPage = m_currentPage;
	const double oldScale = m_scale;
	const ViewAnchor anchor = hadDoc ? captureAnchor() : ViewAnchor();

	m_pdfDoc = std::move(doc);
	m_engineName = m_pdfDoc->info().engineName;
	if (m_engineName.isEmpty()) {
		m_engineName = QString::fromLatin1(scpdf::PdfEngineFactory::engineName(m_pdfDoc->info().engine));
	}

	// 预取所有页尺寸（连续模式布局用）；个别页取不到尺寸时用前一页/默认 A4 兜底
	m_pageSizesPt.clear();
	const int n = m_pdfDoc->pageCount();
	m_pageSizesPt.reserve(n);
	QSizeF lastValid(595.0, 842.0);
	for (int i = 0; i < n; ++i) {
		QSizeF sz;
		scpdf::PdfError perr;
		if (!m_pdfDoc->pageSize(i, sz, perr) || sz.width() <= 0.0 || sz.height() <= 0.0) {
			sz = lastValid;
		} else {
			lastValid = sz;
		}
		m_pageSizesPt.append(sz);
	}

	if (m_canvas) m_canvas->cancelDrag();
	resetSearchState();   // 换文档/重载：旧命中框失效
	invalidateImageCache();
	// 新文档/重载：后台线程按同一来源重新打开并清理旧代次请求
	restartAsyncRenderer(sourcePath, sourceData);

	if (preserveView && hadDoc) {
		m_currentPage = qBound(0, oldPage, qMax(0, n - 1));
		if (m_fitMode != FitNone) {
			m_scale = computeFitScale(m_fitMode);
		} else {
			m_scale = qBound(kMinScale, oldScale, kMaxScale);
		}
		invalidateImageCache();
		relayout();
		restoreAnchor(anchor);
		m_canvas->update();
		schedulePrerender();
		if (m_currentPage != oldPage) notifyPageChanged();
	} else {
		m_currentPage = 0;
		m_scale = 1.0;
		relayout();
		// 若设置了适应模式（FitWidth/FitPage），新文档加载后按当前视口自动适配
		if (m_fitMode != FitNone && !m_pageSizesPt.isEmpty()) {
			m_scale = computeFitScale(m_fitMode);
			invalidateImageCache();
			relayout();
		}
		applyScrollInternal(0, 0);
		m_canvas->update();
	}
	// 非“重载同一编辑文档”的整篇换文档：旧编辑会话绑定已失效，先解绑并清理 overlay/渲染器
	if (!preserveView) detachEditForNewDocument();
	refreshEditOverlay();
	errorMsg.clear();
	return true;
}

void PdfPreviewWidget::installEditOverlay(PdfEditOverlay *overlay)
{
	removeEditOverlay();
	m_editOverlay = overlay;
	if (!overlay || !m_canvas) return;
	overlay->setParent(m_canvas);
	overlay->setGeometry(m_canvas->rect());
	overlay->show();
	overlay->raise();
}

void PdfPreviewWidget::removeEditOverlay()
{
	if (m_editOverlay) {
		m_editOverlay->hide();
		delete m_editOverlay;
		m_editOverlay = nullptr;
	}
}

void PdfPreviewWidget::detachEditForNewDocument()
{
	// 先取走 hook 再调用，避免 cleanup 重入 setEditDetachHook/removeEditOverlay
	std::function<void()> hook = std::move(m_editDetachHook);
	m_editDetachHook = nullptr;
	if (hook) hook();
	m_editPageRenderer = nullptr;
	removeEditOverlay();
}

void PdfPreviewWidget::refreshEditOverlay()
{
	if (!m_editOverlay || !m_canvas) return;
	m_editOverlay->setGeometry(m_canvas->rect());
	m_editOverlay->refreshFromPreview();
}

QWidget *PdfPreviewWidget::canvasWidget() const
{
	return m_canvas;
}

QRectF PdfPreviewWidget::pageRectInCanvas(int page) const
{
	if (!m_pdfDoc || page < 0) return QRectF();
	if (m_viewMode == ViewSinglePage) {
		if (page != m_currentPage || m_pageRects.isEmpty()) return QRectF();
		return m_pageRects.at(0);
	}
	if (page >= static_cast<int>(m_pageRects.size())) return QRectF();
	return m_pageRects.at(page);
}

void PdfPreviewWidget::setEngine(scpdf::PdfEngineId engine)
{
	m_engine = engine;
}

QString PdfPreviewWidget::engineName() const
{
	return m_engineName;
}

void PdfPreviewWidget::zoomIn()
{
	if (!m_pdfDoc) return;
	m_fitMode = FitNone;      // 手动缩放后不再自动适应
	applyScale(m_scale * 1.2);
}

void PdfPreviewWidget::zoomOut()
{
	if (!m_pdfDoc) return;
	m_fitMode = FitNone;
	applyScale(m_scale * 0.8);
}

void PdfPreviewWidget::setZoomPercent(int percent)
{
	if (percent <= 0) return;
	m_fitMode = FitNone;
	applyScale(percent / 100.0);
}

// ============================================================================
// v2.0.0：适应模式 / 视图模式 / 跳页 / 画布色 / 当前页 backtrack
// ============================================================================
void PdfPreviewWidget::setFitMode(int mode)
{
	if (mode < FitNone || mode > FitPage) return;
	m_fitMode = static_cast<FitMode>(mode);
	if (m_pdfDoc && m_fitMode != FitNone) {
		applyScale(computeFitScale(m_fitMode));
	}
}

void PdfPreviewWidget::setViewMode(int mode)
{
	if (mode != ViewSinglePage && mode != ViewContinuous) return;
	if (m_viewMode == static_cast<ViewMode>(mode)) return;

	const int page = m_pageSizesPt.isEmpty()
						 ? 0
						 : qBound(0, m_currentPage, static_cast<int>(m_pageSizesPt.size()) - 1);
	m_viewMode = static_cast<ViewMode>(mode);

	if (m_pdfDoc) {
		if (m_fitMode != FitNone) {
			const double fit = computeFitScale(m_fitMode);
			if (qAbs(fit - m_scale) > 1e-6) {
				m_scale = fit;
				invalidateImageCache();
			}
		}
		relayout();
		if (m_viewMode == ViewContinuous) {
			scrollToPage(page);
		} else {
			applyScrollInternal(0, 0);
			if (m_currentPage != page) {
				m_currentPage = page;
				notifyPageChanged();
			}
			m_canvas->update();
		}
	}
}

void PdfPreviewWidget::prevPage()
{
	if (!m_pdfDoc) return;
	if (m_viewMode == ViewContinuous) {
		if (m_currentPage > 0) scrollToPage(m_currentPage - 1);
		return;
	}
	if (m_currentPage <= 0) return;
	setPage(m_currentPage - 1);
}

void PdfPreviewWidget::nextPage()
{
	if (!m_pdfDoc) return;
	const int n = static_cast<int>(m_pageSizesPt.size());
	if (m_viewMode == ViewContinuous) {
		if (m_currentPage + 1 < n) scrollToPage(m_currentPage + 1);
		return;
	}
	if (m_currentPage + 1 >= n) return;
	setPage(m_currentPage + 1);
}

void PdfPreviewWidget::setPage(int idx)
{
	if (!m_pdfDoc) return;
	const int n = static_cast<int>(m_pageSizesPt.size());
	if (idx < 0 || idx >= n) return;
	if (m_viewMode == ViewContinuous) {
		scrollToPage(idx);
		return;
	}

	const bool changed = (idx != m_currentPage);
	m_currentPage = idx;
	if (m_fitMode != FitNone) {
		const double fit = computeFitScale(m_fitMode);
		if (qAbs(fit - m_scale) > 1e-6) {
			m_scale = fit;
			invalidateImageCache();
		}
	}
	relayout();
	applyScrollInternal(0, 0);
	m_canvas->update();
	if (changed) notifyPageChanged();
}

void PdfPreviewWidget::scrollToPage(int idx)
{
	if (!m_pdfDoc) return;
	const int n = static_cast<int>(m_pageSizesPt.size());
	if (idx < 0 || idx >= n) return;
	if (m_viewMode != ViewContinuous) {
		setPage(idx);
		return;
	}

	if (idx < static_cast<int>(m_pageRects.size())) {
		const int y = qMax(0, qRound(m_pageRects.at(idx).top() - kCanvasPad));
		applyScrollInternal(m_scrollArea->horizontalScrollBar()->value(), y);
	}
	if (m_currentPage != idx) {
		m_currentPage = idx;
		notifyPageChanged();
	}
	m_canvas->update();
	schedulePrerender();
}

int PdfPreviewWidget::pageCount() const
{
	return m_pdfDoc ? m_pdfDoc->pageCount() : 0;
}

int PdfPreviewWidget::currentPage() const
{
	return m_currentPage;
}

bool PdfPreviewWidget::searchText(const QString &text)
{
	// v2 语义保持不变（返回是否命中），同时建立命中缓存、高亮并定位到第一个命中
	return searchTextHighlight(text) > 0;
}

void PdfPreviewWidget::resetSearchState()
{
	m_searchQuery.clear();
	m_searchHits.clear();
	m_searchIndex = -1;
}

int PdfPreviewWidget::searchTextHighlight(const QString &text)
{
	resetSearchState();
	if (!m_pdfDoc || text.isEmpty()) {
		if (m_canvas) m_canvas->update();
		return 0;
	}
	QVector<scpdf::PdfSearchHit> found;
	scpdf::PdfError err;
	if (!m_pdfDoc->search(text, false, found, err) || found.isEmpty()) {
		if (m_canvas) m_canvas->update();
		return 0;
	}

	// MuPDF 已返回显示坐标（含 /Rotate/CropBox）；Poppler 返回未旋转坐标需换算
	const bool alreadyDisplay = (m_pdfDoc->info().engine == scpdf::PdfEngineId::MuPDF);
	QVector<SearchHit> hits;
	hits.reserve(found.size());
	for (const scpdf::PdfSearchHit &fh : found) {
		if (fh.page < 0 || fh.page >= static_cast<int>(m_pageSizesPt.size())) continue;
		const QSizeF sz = m_pageSizesPt.at(fh.page);
		if (sz.width() <= 0.0 || sz.height() <= 0.0) continue;
		const int rot = m_pdfDoc->pageRotation(fh.page);
		SearchHit hit;
		hit.page = fh.page;
		const QRectF pageBounds(0.0, 0.0, sz.width(), sz.height());
		for (const QRectF &raw : fh.rectsPt) {
			QRectF r = alreadyDisplay ? raw
									  : unrotatedSearchRectToDisplay(raw, rot, sz.width(), sz.height());
			r = r.normalized().intersected(pageBounds);
			if (r.width() > 0.01 && r.height() > 0.01) hit.rects.append(r);
		}
		if (!hit.rects.isEmpty()) hits.append(hit);
	}
	if (hits.isEmpty()) {
		if (m_canvas) m_canvas->update();
		return 0;
	}

	m_searchQuery = text;
	m_searchHits = hits;
	m_searchIndex = 0;
	goToSearchHit(0);
	return m_searchHits.size();
}

int PdfPreviewWidget::gotoNextSearchHit()
{
	if (m_searchHits.isEmpty()) return -1;
	const int n = m_searchHits.size();
	const int idx = (m_searchIndex < 0) ? 0 : (m_searchIndex + 1) % n;
	goToSearchHit(idx);
	return m_searchIndex;
}

int PdfPreviewWidget::gotoPrevSearchHit()
{
	if (m_searchHits.isEmpty()) return -1;
	const int n = m_searchHits.size();
	const int idx = (m_searchIndex < 0) ? n - 1 : (m_searchIndex - 1 + n) % n;
	goToSearchHit(idx);
	return m_searchIndex;
}

void PdfPreviewWidget::clearSearchHighlight()
{
	if (m_searchHits.isEmpty() && m_searchQuery.isEmpty() && m_searchIndex < 0) return;
	resetSearchState();
	if (m_canvas) m_canvas->update();
}

void PdfPreviewWidget::goToSearchHit(int index)
{
	if (index < 0 || index >= m_searchHits.size()) return;
	m_searchIndex = index;
	const SearchHit &hit = m_searchHits.at(index);
	const int page = qBound(0, hit.page, qMax(0, static_cast<int>(m_pageSizesPt.size()) - 1));

	if (m_viewMode == ViewSinglePage) {
		if (page != m_currentPage) setPage(page);
	} else {
		const bool changed = (page != m_currentPage);
		m_currentPage = page;
		if (changed) notifyPageChanged();
	}

	// 把命中框滚动到视口中心（页小于视口时滚动条最大值为 0，保持居中不动）
	const QRectF pr = pageRectInCanvas(page);
	if (pr.isValid() && !pr.isEmpty() && m_scrollArea && m_canvas) {
		const QSizeF sz = m_pageSizesPt.at(page);
		const double sx = (sz.width() > 0.0) ? pr.width() / sz.width() : m_scale;
		const double sy = (sz.height() > 0.0) ? pr.height() / sz.height() : m_scale;
		const QRectF r = hit.rects.first();
		const double cx = pr.x() + r.center().x() * sx;
		const double cy = pr.y() + r.center().y() * sy;
		const QSize vp = m_scrollArea->viewport()->size();
		QScrollBar *hs = m_scrollArea->horizontalScrollBar();
		QScrollBar *vs = m_scrollArea->verticalScrollBar();
		int targetH = hs->value();
		int targetV = vs->value();
		if (m_canvas->width() > vp.width()) targetH = qRound(cx - vp.width() / 2.0);
		if (m_canvas->height() > vp.height()) targetV = qRound(cy - vp.height() / 2.0);
		targetH = qBound(hs->minimum(), targetH, hs->maximum());
		targetV = qBound(vs->minimum(), targetV, vs->maximum());
		if (targetH != hs->value() || targetV != vs->value()) {
			applyScrollInternal(targetH, targetV);
		}
	}
	if (m_canvas) m_canvas->update();
	schedulePrerender();
}

void PdfPreviewWidget::drawPageSearchHighlights(QPainter &painter, int page, const QRectF &pageRect) const
{
	if (m_searchHits.isEmpty() || page < 0 || page >= static_cast<int>(m_pageSizesPt.size())) return;
	const QSizeF sz = m_pageSizesPt.at(page);
	if (sz.width() <= 0.0 || sz.height() <= 0.0 || pageRect.isEmpty()) return;
	const double sx = pageRect.width() / sz.width();
	const double sy = pageRect.height() / sz.height();

	painter.save();
	painter.setRenderHint(QPainter::Antialiasing, true);
	for (int i = 0; i < m_searchHits.size(); ++i) {
		const SearchHit &hit = m_searchHits.at(i);
		if (hit.page != page) continue;
		const bool current = (i == m_searchIndex);
		for (const QRectF &r : hit.rects) {
			const QRectF cr(pageRect.x() + r.x() * sx, pageRect.y() + r.y() * sy,
							r.width() * sx, r.height() * sy);
			if (current) {
				painter.setPen(QPen(QColor(255, 120, 0, 230), 1.5));
				painter.setBrush(QColor(255, 196, 0, 135));
			} else {
				painter.setPen(Qt::NoPen);
				painter.setBrush(QColor(255, 235, 59, 105));
			}
			painter.drawRect(cr);
		}
	}
	painter.restore();
}

void PdfPreviewWidget::setCanvasColor(unsigned int rgb)
{
	if (rgb == 0xFFFFFFFFu) {
		m_canvasColor = QColor(Qt::white);
	} else {
		m_canvasColor = QColor(static_cast<int>((rgb >> 16) & 0xFFu),
							   static_cast<int>((rgb >> 8) & 0xFFu),
							   static_cast<int>(rgb & 0xFFu));
	}
	if (m_scrollArea) {
		m_scrollArea->viewport()->setAutoFillBackground(true);
		QPalette pal = m_scrollArea->viewport()->palette();
		pal.setColor(QPalette::Window, m_canvasColor);
		m_scrollArea->viewport()->setPalette(pal);
	}
	if (m_canvas) m_canvas->update();
}

void PdfPreviewWidget::setPageChangedCallback(std::function<void(int)> cb)
{
	m_pageChangedCb = std::move(cb);
}

void PdfPreviewWidget::notifyPageChanged()
{
	if (m_pageChangedCb) m_pageChangedCb(m_currentPage);
}

// ---------------------------------------------------------------------------
// 布局 / 缩放
// ---------------------------------------------------------------------------
void PdfPreviewWidget::relayout()
{
	if (!m_canvas) return;
	m_pageRects.clear();

	if (!m_pdfDoc || m_pageSizesPt.isEmpty()) {
		m_canvas->resize(0, 0);
		m_canvas->update();
		refreshEditOverlay();
		return;
	}

	if (m_viewMode == ViewSinglePage) {
		const int page = qBound(0, m_currentPage, static_cast<int>(m_pageSizesPt.size()) - 1);
		const QSizeF s = m_pageSizesPt.at(page);
		const QRectF r(0.0, 0.0, s.width() * m_scale, s.height() * m_scale);
		m_pageRects.append(r);
		m_canvas->resize(QSize(qMax(1, qCeil(r.width())), qMax(1, qCeil(r.height()))));
		m_canvas->update();
		refreshEditOverlay();
		return;
	}

	// 连续模式：所有页按同一缩放纵向堆叠，页间留 gap，画布四周留 pad
	double maxW = 0.0;
	for (const QSizeF &s : m_pageSizesPt) maxW = qMax(maxW, s.width() * m_scale);
	const double canvasW = maxW + 2.0 * kCanvasPad;
	double y = kCanvasPad;
	for (int i = 0; i < static_cast<int>(m_pageSizesPt.size()); ++i) {
		const double w = m_pageSizesPt.at(i).width() * m_scale;
		const double h = m_pageSizesPt.at(i).height() * m_scale;
		const double x = (canvasW - w) / 2.0;
		m_pageRects.append(QRectF(x, y, w, h));
		y += h + kPageGap;
	}
	const double canvasH = y - kPageGap + kCanvasPad;
	m_canvas->resize(QSize(qMax(1, qCeil(canvasW)), qMax(1, qCeil(canvasH))));
	m_canvas->update();
	refreshEditOverlay();
}

double PdfPreviewWidget::computeFitScale(FitMode mode) const
{
	if (!m_pdfDoc || m_pageSizesPt.isEmpty() || !m_scrollArea) return m_scale;
	const QSize vp = m_scrollArea->viewport()->size();
	if (vp.width() < 40 || vp.height() < 40) return m_scale;   // 还没布局出真实尺寸

	if (m_viewMode == ViewContinuous) {
		double wPt = 0.0;
		for (const QSizeF &s : m_pageSizesPt) wPt = qMax(wPt, s.width());
		if (wPt <= 0.0) return m_scale;
		// 留出左右 pad，再减 2px 防止 qCeil 后比 viewport 宽 1px 引出水平滚动条
		const double avail = qMax(40.0, vp.width() - 2.0 * kCanvasPad - 2.0);
		return qBound(kMinScale, avail / wPt, kMaxScale);
	}

	const int cur = qBound(0, m_currentPage, static_cast<int>(m_pageSizesPt.size()) - 1);
	const QSizeF s = m_pageSizesPt.at(cur);
	if (s.width() <= 0.0 || s.height() <= 0.0) return m_scale;
	if (mode == FitWidth) return qBound(kMinScale, vp.width() / s.width(), kMaxScale);
	return qBound(kMinScale, qMin(vp.width() / s.width(), vp.height() / s.height()), kMaxScale);
}

void PdfPreviewWidget::applyScale(double newScale)
{
	newScale = qBound(kMinScale, newScale, kMaxScale);
	if (!m_pdfDoc || m_pageSizesPt.isEmpty()) {
		m_scale = newScale;
		return;
	}
	if (qAbs(newScale - m_scale) < 1e-6) return;

	const ViewAnchor anchor = captureAnchor();
	m_scale = newScale;
	invalidateImageCache();
	relayout();
	restoreAnchor(anchor);
	m_canvas->update();
	schedulePrerender();
}

void PdfPreviewWidget::applyScrollInternal(int h, int v)
{
	m_internalScroll = true;
	m_scrollArea->horizontalScrollBar()->setValue(h);
	m_scrollArea->verticalScrollBar()->setValue(v);
	m_internalScroll = false;
}

PdfPreviewWidget::ViewAnchor PdfPreviewWidget::captureAnchor() const
{
	ViewAnchor a;
	a.page = m_currentPage;
	if (!m_scrollArea || !m_canvas) return a;

	const QSize vp = m_scrollArea->viewport()->size();
	const double vw = qMax(1, vp.width());
	const double vh = qMax(1, vp.height());
	const double cw = qMax(1, m_canvas->width());
	const double ch = qMax(1, m_canvas->height());

	// 视口中心在画布坐标系里的位置；画布比视口小时 QScrollArea 是居中摆放的，不能直接用滚动条值
	const double centerX = (cw > vw) ? (m_scrollArea->horizontalScrollBar()->value() + vw / 2.0) : cw / 2.0;
	const double centerY = (ch > vh) ? (m_scrollArea->verticalScrollBar()->value() + vh / 2.0) : ch / 2.0;

	if (m_viewMode == ViewContinuous) {
		if (a.page >= 0 && a.page < static_cast<int>(m_pageRects.size())) {
			const QRectF r = m_pageRects.at(a.page);
			if (r.height() > 0.0) {
				a.fy = qBound(0.0, (centerY - r.top()) / r.height(), 1.0);
			}
		}
		return a;
	}
	a.fx = qBound(0.0, centerX / cw, 1.0);
	a.fy = qBound(0.0, centerY / ch, 1.0);
	return a;
}

void PdfPreviewWidget::restoreAnchor(const ViewAnchor &a)
{
	if (!m_scrollArea || !m_canvas) return;
	const QSize vp = m_scrollArea->viewport()->size();
	const double vw = qMax(1, vp.width());
	const double vh = qMax(1, vp.height());

	if (m_viewMode == ViewContinuous) {
		if (!m_pageRects.isEmpty()) {
			const int page = qBound(0, a.page, static_cast<int>(m_pageRects.size()) - 1);
			const QRectF r = m_pageRects.at(page);
			const double targetCenterY = r.top() + a.fy * r.height();
			applyScrollInternal(m_scrollArea->horizontalScrollBar()->value(),
								qRound(targetCenterY - vh / 2.0));
		}
		return;
	}
	const double cw = qMax(1, m_canvas->width());
	const double ch = qMax(1, m_canvas->height());
	applyScrollInternal(qRound(a.fx * cw - vw / 2.0),
						qRound(a.fy * ch - vh / 2.0));
}

// ---------------------------------------------------------------------------
// 连续模式：滚动 -> 当前页
// ---------------------------------------------------------------------------
void PdfPreviewWidget::updateCurrentPageFromScroll()
{
	if (!m_pdfDoc || m_viewMode != ViewContinuous || m_pageRects.isEmpty()) return;

	const int vh = m_scrollArea->viewport()->height();
	const double viewTop = m_scrollArea->verticalScrollBar()->value();
	const double viewBottom = viewTop + vh;

	int best = m_currentPage;
	double bestOverlap = -1.0;
	for (int i = 0; i < static_cast<int>(m_pageRects.size()); ++i) {
		const QRectF r = m_pageRects.at(i);
		const double overlap = qMin(viewBottom, r.bottom()) - qMax(viewTop, r.top());
		if (overlap > bestOverlap) {
			bestOverlap = overlap;
			best = i;
		}
	}
	if (best != m_currentPage) {
		m_currentPage = best;
		notifyPageChanged();
		if (m_canvas) m_canvas->update();   // 当前页描边随滚动移动
	}
}

void PdfPreviewWidget::visiblePageRange(int &first, int &last) const
{
	first = 0;
	last = qMax(0, static_cast<int>(m_pageRects.size()) - 1);
	if (m_pageRects.isEmpty()) return;

	const int vh = m_scrollArea->viewport()->height();
	const double viewTop = m_scrollArea->verticalScrollBar()->value();
	const double viewBottom = viewTop + vh;

	int f = -1, l = -1;
	for (int i = 0; i < static_cast<int>(m_pageRects.size()); ++i) {
		const QRectF r = m_pageRects.at(i);
		if (r.bottom() >= viewTop && r.top() <= viewBottom) {
			if (f < 0) f = i;
			l = i;
		}
	}
	if (f < 0) {
		first = last = qBound(0, m_currentPage, static_cast<int>(m_pageRects.size()) - 1);
		return;
	}
	first = f;
	last = l;
}

void PdfPreviewWidget::schedulePrerender()
{
	if (!m_prerenderTimer) return;
	if (m_viewMode == ViewContinuous && m_pdfDoc) m_prerenderTimer->start(kPrerenderDelayMs);
}

void PdfPreviewWidget::prerenderAroundViewport()
{
	if (!m_pdfDoc || m_viewMode != ViewContinuous || m_pageRects.isEmpty()) return;
	int first = 0, last = 0;
	visiblePageRange(first, last);
	const int from = qMax(0, first - 1);
	const int to = qMin(static_cast<int>(m_pageRects.size()) - 1, last + 1);
	for (int i = from; i <= to; ++i) {
		pageImage(i);
	}
}

bool PdfPreviewWidget::canPan() const
{
	if (!m_scrollArea) return false;
	return m_scrollArea->horizontalScrollBar()->maximum() > 0 ||
		   m_scrollArea->verticalScrollBar()->maximum() > 0;
}

// ---------------------------------------------------------------------------
// 页面位图缓存（LRU）
// ---------------------------------------------------------------------------
void PdfPreviewWidget::invalidateImageCache()
{
	m_imgCache.clear();
	m_lruOrder.clear();
	m_lruBytes = 0;
	// 缩放/换页尺寸变化后，在途请求的结果已过期，一并取消
	cancelPendingPageRequests();
}

void PdfPreviewWidget::invalidatePageCache(int page)
{
	auto it = m_imgCache.find(page);
	if (it != m_imgCache.end()) {
		m_lruBytes -= it.value().bytes;
		m_imgCache.erase(it);
	}
	m_lruOrder.removeOne(page);
}

void PdfPreviewWidget::setEditPageRenderer(EditPageRenderFn fn)
{
	m_editPageRenderer = std::move(fn);
	// 进入/退出编辑态：搜索命中几何可能失效，取消后台在途请求并清空位图缓存
	resetSearchState();
	invalidateImageCache();
	if (m_canvas) m_canvas->update();
	schedulePrerender();
}

void PdfPreviewWidget::clearEditPageRenderer()
{
	if (!m_editPageRenderer) return;
	m_editPageRenderer = nullptr;
	resetSearchState();
	invalidateImageCache();
	if (m_canvas) m_canvas->update();
	schedulePrerender();
}

bool PdfPreviewWidget::refreshDirtyPages(const QVector<int> &pages)
{
	if (!m_pdfDoc || !m_editPageRenderer) return false;
	for (int p : pages) {
		if (p < 0 || p >= static_cast<int>(m_pageSizesPt.size())) return false;
	}
	resetSearchState();   // 内容变化后旧命中框几何可能失效
	for (int p : pages) {
		invalidatePageCache(p);
		m_renderFailedPages.remove(p);
		m_renderQueue.removeAll(p);
		// 后台服务若缓存过该页旧位图，一并失效（否则重建渲染器后可能命中旧图）
		if (m_renderService) m_renderService->invalidatePage(p);
	}
	if (m_renderActivePage >= 0 && pages.contains(m_renderActivePage)) {
		m_renderActivePage = -1;
		m_renderActiveTarget = QSize();
	}
	if (m_canvas) m_canvas->update();
	refreshEditOverlay();
	schedulePrerender();
	return true;
}

void PdfPreviewWidget::touchLru(int page)
{
	const int idx = m_lruOrder.indexOf(page);
	if (idx >= 0) m_lruOrder.removeAt(idx);
	m_lruOrder.append(page);
}

bool PdfPreviewWidget::isAsyncRenderActive() const
{
	return m_asyncState == AsyncState::Ready;
}

bool PdfPreviewWidget::isAsyncRenderIdle() const
{
	return m_asyncState != AsyncState::Opening && m_renderQueue.isEmpty() &&
		   m_renderActivePage < 0 && !m_renderPumping;
}

void PdfPreviewWidget::evictCacheIfNeeded(int keepPage)
{
	while (m_lruOrder.size() > 1 &&
		   (static_cast<int>(m_imgCache.size()) > kMaxCachedPages || m_lruBytes > kMaxCacheBytes)) {
		int victim = m_lruOrder.first();
		if (victim == keepPage && m_lruOrder.size() > 1) victim = m_lruOrder.at(1);
		m_lruOrder.removeOne(victim);
		auto it = m_imgCache.find(victim);
		if (it != m_imgCache.end()) {
			m_lruBytes -= it.value().bytes;
			m_imgCache.erase(it);
		}
	}
}

// ---------------------------------------------------------------------------
// 异步渲染：目标尺寸 / 主线程回退 / 后台服务队列
// ---------------------------------------------------------------------------
bool PdfPreviewWidget::computePageTarget(int page, QSize &requested, QSize &target, qreal &dpr) const
{
	if (!m_pdfDoc || page < 0 || page >= static_cast<int>(m_pageSizesPt.size())) return false;
	const QSizeF pt = m_pageSizesPt.at(page);
	dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;
	const double logicalW = qMax(1e-6, pt.width() * m_scale);
	const double logicalH = qMax(1e-6, pt.height() * m_scale);
	requested = QSize(qMax(1, qRound(logicalW * dpr)),
					  qMax(1, qRound(logicalH * dpr)));

	// 与 PdfEdit_RenderPage / 异步渲染层同口径限幅：单边 8192px、总像素 64M；超出时等比缩小
	target = requested;
	if (target.width() > scpdf::kPdfRenderMaxSide || target.height() > scpdf::kPdfRenderMaxSide ||
		static_cast<qint64>(target.width()) * static_cast<qint64>(target.height()) > scpdf::kPdfRenderMaxPixels) {
		double f = 1.0;
		if (target.width() > scpdf::kPdfRenderMaxSide) {
			f = std::min(f, static_cast<double>(scpdf::kPdfRenderMaxSide) / target.width());
		}
		if (target.height() > scpdf::kPdfRenderMaxSide) {
			f = std::min(f, static_cast<double>(scpdf::kPdfRenderMaxSide) / target.height());
		}
		const double pixels = static_cast<double>(target.width()) * static_cast<double>(target.height());
		if (pixels > static_cast<double>(scpdf::kPdfRenderMaxPixels)) {
			f = std::min(f, std::sqrt(static_cast<double>(scpdf::kPdfRenderMaxPixels) / pixels));
		}
		target = QSize(qMax(1, static_cast<int>(std::floor(target.width() * f))),
					   qMax(1, static_cast<int>(std::floor(target.height() * f))));
	}
	return true;
}

QImage PdfPreviewWidget::renderPageSynchronously(int page, const QSize &target)
{
	if (!m_pdfDoc) return QImage();
	scpdf::PdfRenderSpec spec;
	spec.page = page;
	spec.targetSize = target;
	spec.annotations = true;
	spec.antialias = true;

	scpdf::PdfRenderResult result;
	scpdf::PdfError err;
	if (!m_pdfDoc->render(spec, result, err) || result.image.isNull()) return QImage();
	return result.image;
}

void PdfPreviewWidget::storeRenderedImage(int page, QImage img, const QSize &requested,
										  const QSize &target, qreal dpr)
{
	if (img.isNull() || page < 0 || page >= static_cast<int>(m_pageSizesPt.size())) return;
	if (img.size() != target) {
		img = img.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		if (img.isNull()) return;
	}
	const double logicalW = qMax(1e-6, m_pageSizesPt.at(page).width() * m_scale);
	// 未限幅时保持原始 DPR；高倍缩放/限幅后按实际像素宽度反算 DPR，保证逻辑尺寸仍等于 pt * m_scale
	const qreal effDpr = (target == requested)
							 ? dpr
							 : static_cast<qreal>(std::max(0.01, std::min(16.0, img.width() / logicalW)));
	img.setDevicePixelRatio(effDpr);

	auto old = m_imgCache.find(page);
	if (old != m_imgCache.end()) {
		m_lruBytes -= old.value().bytes;
		m_imgCache.erase(old);
		m_lruOrder.removeOne(page);
	}
	CachedImage entry;
	entry.image = img;
	entry.bytes = static_cast<qint64>(img.bytesPerLine()) * img.height();
	entry.target = target;
	m_imgCache.insert(page, entry);
	touchLru(page);
	m_lruBytes += entry.bytes;
	evictCacheIfNeeded(page);
}

void PdfPreviewWidget::restartAsyncRenderer(const QString &sourcePath, const QByteArray &sourceData)
{
	m_renderQueue.clear();
	m_renderActivePage = -1;
	m_renderActiveTarget = QSize();
	m_renderFailedPages.clear();
	m_asyncState = AsyncState::Off;
	if (!m_renderService) return;
	if (sourcePath.isEmpty() && sourceData.isEmpty()) return;   // 无来源（不应发生）：退回同步渲染

	scpdf::PdfOpenOptions opt;
	opt.engine = m_engine;
	m_asyncState = AsyncState::Opening;
	if (!sourcePath.isEmpty()) m_renderService->open(sourcePath, opt);
	else m_renderService->openFromMemory(sourceData, opt);
}

void PdfPreviewWidget::cancelPendingPageRequests()
{
	m_renderQueue.clear();
	m_renderActivePage = -1;
	m_renderActiveTarget = QSize();
	if (m_renderService) m_renderService->cancel();
}

void PdfPreviewWidget::scheduleAsyncPage(int page)
{
	if (!m_renderService || m_editPageRenderer) return;
	if (m_asyncState != AsyncState::Ready && m_asyncState != AsyncState::Opening) return;
	if (m_renderFailedPages.contains(page)) return;
	if (page == m_renderActivePage) return;
	if (m_renderQueue.contains(page)) return;
	m_renderQueue.append(page);
	if (m_asyncState == AsyncState::Ready) pumpAsyncRender();
}

void PdfPreviewWidget::pumpAsyncRender()
{
	if (m_renderPumping) return;
	if (!m_renderService || m_editPageRenderer) return;
	if (m_asyncState != AsyncState::Ready) return;

	m_renderPumping = true;
	// 服务同时只处理一页：一页完成后由 pageReady 再次泵出队列里的下一页（可见页优先，预渲染页随后）
	while (m_renderActivePage < 0 && !m_renderQueue.isEmpty()) {
		const int page = m_renderQueue.takeFirst();
		if (!m_pdfDoc || page < 0 || page >= static_cast<int>(m_pageSizesPt.size())) continue;
		if (m_renderFailedPages.contains(page)) continue;
		QSize requested, target;
		qreal dpr = 1.0;
		if (!computePageTarget(page, requested, target, dpr)) continue;
		auto it = m_imgCache.find(page);
		if (it != m_imgCache.end() && it.value().target == target && it.value().image.size() == target) {
			touchLru(page);
			continue;
		}
		m_renderActivePage = page;
		m_renderActiveTarget = target;
		// 服务内部缓存命中时会同步发出 pageReady（本函数在 m_renderPumping 保护下可重入安全）
		m_renderService->requestPage(page, target, true);
	}
	m_renderPumping = false;
}

void PdfPreviewWidget::updateCanvasPage(int page)
{
	if (!m_canvas) return;
	const QRectF r = pageRectInCanvas(page);
	if (r.isValid() && !r.isEmpty()) {
		m_canvas->update(r.toAlignedRect().adjusted(-2, -2, 2, 2));
	} else {
		m_canvas->update();
	}
}

void PdfPreviewWidget::onRenderDocumentOpened(int pageCount, const QString &engineName)
{
	Q_UNUSED(pageCount);
	Q_UNUSED(engineName);
	if (m_asyncState != AsyncState::Opening) return;
	m_asyncState = AsyncState::Ready;
	pumpAsyncRender();
	// 打开期间被取消/丢弃的可见页：若队列已空但画布仍显示占位，补一次重绘兜底
	if (m_renderQueue.isEmpty() && m_renderActivePage < 0 && m_canvas) m_canvas->update();
}

void PdfPreviewWidget::onRenderOpenFailed(int code, const QString &message)
{
	Q_UNUSED(code);
	Q_UNUSED(message);
	if (m_asyncState != AsyncState::Opening) return;
	// 后台打开失败：保留旧行为，页图退回主线程同步渲染，保证仍有可用预览
	m_asyncState = AsyncState::Failed;
	m_renderQueue.clear();
	m_renderActivePage = -1;
	m_renderActiveTarget = QSize();
	if (m_canvas) m_canvas->update();
}

void PdfPreviewWidget::onRenderPageReady(int page, const QImage &image)
{
	if (m_renderActivePage == page) {
		m_renderActivePage = -1;
		m_renderActiveTarget = QSize();
	}
	if (!m_pdfDoc || m_editPageRenderer || m_asyncState != AsyncState::Ready || image.isNull() ||
		page < 0 || page >= static_cast<int>(m_pageSizesPt.size())) {
		if (!m_renderPumping) pumpAsyncRender();
		return;
	}
	QSize requested, target;
	qreal dpr = 1.0;
	if (computePageTarget(page, requested, target, dpr)) {
		storeRenderedImage(page, image, requested, target, dpr);
		updateCanvasPage(page);
	}
	if (!m_renderPumping) pumpAsyncRender();
}

void PdfPreviewWidget::onRenderPageFailed(int page, int code, const QString &message)
{
	Q_UNUSED(message);
	if (m_renderActivePage == page) {
		m_renderActivePage = -1;
		m_renderActiveTarget = QSize();
	}
	if (code != static_cast<int>(scpdf::PdfErrorCode::Cancelled) && page >= 0 &&
		page < static_cast<int>(m_pageSizesPt.size())) {
		// 单页异步失败：该页退回主线程同步渲染（其它页继续走异步）
		m_renderFailedPages.insert(page);
		updateCanvasPage(page);
	}
	if (!m_renderPumping) pumpAsyncRender();
}

QImage PdfPreviewWidget::pageImage(int page)
{
	if (!m_pdfDoc || page < 0 || page >= static_cast<int>(m_pageSizesPt.size())) return QImage();

	QSize requested, target;
	qreal dpr = 1.0;
	if (!computePageTarget(page, requested, target, dpr)) return QImage();

	auto it = m_imgCache.find(page);
	if (it != m_imgCache.end()) {
		if (it.value().target == target && it.value().image.size() == target) {
			touchLru(page);
			return it.value().image;
		}
		m_lruBytes -= it.value().bytes;
		m_imgCache.erase(it);
		m_lruOrder.removeOne(page);
	}

	if (m_editPageRenderer) {
		// 编辑态工作副本：渲染器直接访问会话（非线程安全，只能主线程调用），保持同步出图
		QString renderErr;
		QImage img = m_editPageRenderer(page, target.width(), target.height(), renderErr);
		if (img.isNull()) {
			// 编辑态渲染失败时直接返回空图：不回退旧预览文档、不写缓存
			return QImage();
		}
		storeRenderedImage(page, img, requested, target, dpr);
		return m_imgCache.value(page).image;
	}

	// 普通预览：后台线程渲染，UI 线程只贴缓存；首次绘制先返回占位并在 pageReady 后重绘
	if (m_asyncState == AsyncState::Ready || m_asyncState == AsyncState::Opening) {
		if (!m_renderFailedPages.contains(page)) {
			scheduleAsyncPage(page);
			// 服务内部缓存命中会同步回调并写入控件缓存，直接返回本次可画
			auto hit = m_imgCache.constFind(page);
			if (hit != m_imgCache.constEnd() && hit.value().target == target &&
				hit.value().image.size() == target) {
				return hit.value().image;
			}
			return QImage();
		}
	}

	// 回退：异步关闭/后台打开失败/单页失败时在主线程同步渲染
	QImage img = renderPageSynchronously(page, target);
	if (img.isNull()) return QImage();
	storeRenderedImage(page, img, requested, target, dpr);
	return m_imgCache.value(page).image;
}
