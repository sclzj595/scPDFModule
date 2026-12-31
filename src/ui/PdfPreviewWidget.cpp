#include "PdfPreviewWidget.h"
#include "PrivateExport.h"
#include "PdfEngineFactory.h"
#include "PdfEditOverlay.h"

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

constexpr double kMinScale = 0.1;
constexpr double kMaxScale = 8.0;
constexpr double kCanvasPad = 12.0;                    // 连续模式画布四周留白
constexpr double kPageGap = 12.0;                      // 连续模式页间距
constexpr int    kMaxCachedPages = 8;                  // 页面位图缓存上限（页数）
constexpr qint64 kMaxCacheBytes = 96LL * 1024 * 1024;  // 页面位图缓存上限（字节）
constexpr int    kPrerenderDelayMs = 120;              // 滚动停止后预渲染相邻页的防抖
constexpr int    kResizeFitDelayMs = 80;               // viewport 尺寸变化后重算适应缩放的防抖

// 页面卡片视觉（与 Electron 壳 .page-frame 同规格，源 shared/theme/tokens.json）
constexpr double kCardRadius = 12.0;                   // card 圆角
constexpr double kCardBorderW = 1.0;                   // 常规页边框宽
constexpr double kCurrentBorderW = 2.0;                // 当前页描边宽（Electron 1.5px @dpr 取 2）
inline QColor currentPageStroke() { return QColor(0x4F, 0x46, 0xE5); }   // indigo 主色
inline QColor cardBorderColor()   { return QColor(0, 0, 0, 36); }        // 常规页 1px 灰边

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
}

PdfPreviewWidget::~PdfPreviewWidget()
{
	// 预览销毁等同换文档：先通知绑定会话解绑，避免会话残留回调/绑定到已销毁宿主
	detachEditForNewDocument();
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
	return loadDocumentInternal(std::move(doc), false, errorMsg);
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
	return loadDocumentInternal(std::move(doc), false, errorMsg);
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
	return loadDocumentInternal(std::move(doc), true, errorMsg);
}

bool PdfPreviewWidget::loadDocumentInternal(std::unique_ptr<scpdf::IPdfDocument> doc, bool preserveView, QString &errorMsg)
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
	invalidateImageCache();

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
	if (!m_pdfDoc || text.isEmpty()) return false;
	QVector<scpdf::PdfSearchHit> hits;
	scpdf::PdfError err;
	return m_pdfDoc->search(text, false, hits, err) && !hits.isEmpty();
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
	invalidateImageCache();
	if (m_canvas) m_canvas->update();
	schedulePrerender();
}

void PdfPreviewWidget::clearEditPageRenderer()
{
	if (!m_editPageRenderer) return;
	m_editPageRenderer = nullptr;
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
	for (int p : pages) invalidatePageCache(p);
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

QImage PdfPreviewWidget::pageImage(int page)
{
	if (!m_pdfDoc || page < 0 || page >= static_cast<int>(m_pageSizesPt.size())) return QImage();

	const QSizeF pt = m_pageSizesPt.at(page);
	const double dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;
	const double logicalW = qMax(1e-6, pt.width() * m_scale);
	const double logicalH = qMax(1e-6, pt.height() * m_scale);
	const QSize requested(qMax(1, qRound(logicalW * dpr)),
						  qMax(1, qRound(logicalH * dpr)));

	// 与 PdfEdit_RenderPage 同口径限幅：单边 8192px、总像素 64M；超出时等比缩小，DPR 按实际像素反算
	constexpr int kMaxTargetSide = 8192;
	constexpr long long kMaxTargetPixels = 64LL * 1024 * 1024;
	QSize target = requested;
	if (target.width() > kMaxTargetSide || target.height() > kMaxTargetSide ||
		static_cast<long long>(target.width()) * static_cast<long long>(target.height()) > kMaxTargetPixels) {
		double f = 1.0;
		if (target.width() > kMaxTargetSide) f = std::min(f, static_cast<double>(kMaxTargetSide) / target.width());
		if (target.height() > kMaxTargetSide) f = std::min(f, static_cast<double>(kMaxTargetSide) / target.height());
		const double pixels = static_cast<double>(target.width()) * static_cast<double>(target.height());
		if (pixels > static_cast<double>(kMaxTargetPixels)) {
			f = std::min(f, std::sqrt(static_cast<double>(kMaxTargetPixels) / pixels));
		}
		target = QSize(qMax(1, static_cast<int>(std::floor(target.width() * f))),
					   qMax(1, static_cast<int>(std::floor(target.height() * f))));
	}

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

	QImage img;
	if (m_editPageRenderer) {
		QString renderErr;
		img = m_editPageRenderer(page, target.width(), target.height(), renderErr);
		if (img.isNull()) {
			// 编辑态渲染失败时直接返回空图：不回退旧预览文档、不写缓存
			return QImage();
		}
		if (img.size() != target) {
			img = img.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		}
		if (img.isNull()) return QImage();
	} else {
		scpdf::PdfRenderSpec spec;
		spec.page = page;
		spec.targetSize = target;
		spec.annotations = true;
		spec.antialias = true;

		scpdf::PdfRenderResult result;
		scpdf::PdfError err;
		if (!m_pdfDoc->render(spec, result, err) || result.image.isNull()) return QImage();
		img = result.image;
		if (img.size() != target) {
			img = img.scaled(target, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
			if (img.isNull()) return QImage();
		}
	}
	// 未限幅时保持原始 DPR；高倍缩放/限幅后按实际像素宽度反算 DPR，保证逻辑尺寸仍等于 pt * m_scale
	const qreal effDpr = (target == requested)
							 ? dpr
							 : static_cast<qreal>(std::max(0.01, std::min(16.0, img.width() / logicalW)));
	img.setDevicePixelRatio(effDpr);

	CachedImage entry;
	entry.image = img;
	entry.bytes = static_cast<qint64>(img.bytesPerLine()) * img.height();
	entry.target = target;
	m_imgCache.insert(page, entry);
	touchLru(page);
	m_lruBytes += entry.bytes;
	evictCacheIfNeeded(page);
	return img;
}
