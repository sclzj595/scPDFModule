#ifndef PDFPREVIEWWIDGET_H
#define PDFPREVIEWWIDGET_H

#include <QByteArray>
#include <QColor>
#include <QHash>
#include <QImage>
#include <QList>
#include <QRectF>
#include <QSet>
#include <QSize>
#include <QSizeF>
#include <QVector>
#include <QWidget>
#include <QtGlobal>

#include <functional>
#include <memory>
#include <utility>

// 双版本  Qt5 需要 poppler-qt5 库  Qt6  CMake 自动链接
// 基类 给接口就行
#include "IPdfDocument.h"

namespace scpdf { class PdfRenderService; }

class QScrollArea;
class QTimer;
class QPainter;

class PdfPageCanvas;
class PdfEditOverlay;

class PdfPreviewWidget : public QWidget
{
	Q_OBJECT
public:
	explicit PdfPreviewWidget(QWidget *parent = nullptr);
	~PdfPreviewWidget() override;

	// Func
	bool loadPdf(const QString &pdfPath, QString &errorMsg);
	void zoomIn();
	void zoomOut();
	void prevPage();
	void nextPage();
	void setPage(int idx);
	int pageCount() const;
	int currentPage() const;
	bool searchText(const QString &text);

	// 引擎选择：Auto = 跟随 exe 同目录 scChatPdf.ini 的 [Engine] type（未配置时优先 MuPDF）；
	// Poppler / MuPDF = 强制指定，但未编入或不可用时由 PdfEngineFactory 自动回退到可用引擎
	// 只影响下一次 loadPdf()
	void setEngine(scpdf::PdfEngineId engine);
	// 当前文档实际使用的引擎名（如 "Poppler 24.03.0" / "MuPDF 1.28.2"），未加载时为空
	QString engineName() const;

	// ========================================================================
	/// version 2.0.0  author: lzj  2026-12-26
	// [公共接口 - v2.0.0 冻结] 与 scChatPdfApi.h v2 接口一一对应，后续只允许追加，不得改签名/语义
	// ========================================================================

	// 视图模式（数值与 C API PdfModule_Preview_SetViewMode 对应）
	enum ViewMode { ViewSinglePage = 0, ViewContinuous = 1 };
	// 适应模式（数值与 C API PdfModule_Preview_SetFitMode 对应）
	enum FitMode { FitNone = 0, FitWidth = 1, FitPage = 2 };

	void setViewMode(int mode);                 // ViewSinglePage / ViewContinuous
	int  viewMode() const { return static_cast<int>(m_viewMode); }
	void setZoomPercent(int percent);           // 100 = 100%，限制在 10 ~ 800
	int  zoomPercent() const { return qRound(m_scale * 100.0); }
	void setFitMode(int mode);                  // FitNone / FitWidth / FitPage
	int  fitMode() const { return static_cast<int>(m_fitMode); }
	void scrollToPage(int idx);                 // 连续模式滚到页顶；单页模式等同 setPage
	void setCanvasColor(unsigned int rgb);      // 0xRRGGBB；0xFFFFFFFF 恢复默认白色
	// 当前页变化 backtrack 回调（用户滚动/翻页换页时触发）
	void setPageChangedCallback(std::function<void(int)> cb);

	// ======== [公共接口 - v2.0.0 冻结 结束] ========

	// ---- M6 追加（位于 v2 冻结区之后，不改 v2 签名/语义）----
	// 从内存字节加载/重载预览；reload 版本保留当前页/缩放/视图模式/滚动锚点
	bool loadFromMemory(const QByteArray &data, QString &errorMsg);
	bool reloadFromMemory(const QByteArray &data, QString &errorMsg);
	// 安装/移除编辑 overlay（由 DLL 桥接层在 BindPreview 时调用；overlay 由控件接管生命周期）
	void installEditOverlay(PdfEditOverlay *overlay);
	void removeEditOverlay();
	PdfEditOverlay *editOverlay() const { return m_editOverlay; }
	// 供 overlay 做页面坐标换算：页在画布中的逻辑矩形（页外返回空）与 pt→逻辑像素缩放
	QRectF pageRectInCanvas(int page) const;
	double viewScale() const { return m_scale; }
	QWidget *canvasWidget() const;

	// M6 复审：编辑会话工作副本渲染器（绑定预览时由 C API 注入）与脏页局部刷新。
	// 内容级修改只失效并重绘脏页，不清空其它页缓存、不整篇序列化/重载。
	using EditPageRenderFn = std::function<QImage(int page, int widthPx, int heightPx, QString &err)>;
	void setEditPageRenderer(EditPageRenderFn fn);
	void clearEditPageRenderer();
	bool hasEditPageRenderer() const { return static_cast<bool>(m_editPageRenderer); }
	bool refreshDirtyPages(const QVector<int> &pages);
	// 异步渲染诊断（M7 后续）：后台线程文档是否就绪 / 是否无在途或排队请求
	bool isAsyncRenderActive() const;
	bool isAsyncRenderIdle() const;

	// 搜索高亮/定位（v3.0 之后追加）：搜索全部页并高亮命中、定位滚动到第 1 个命中；
	// 返回命中总数（0 表示无命中并已清空高亮）；SearchText 也复用同一命中缓存与高亮
	int searchTextHighlight(const QString &text);
	int searchHitCount() const { return m_searchHits.size(); }
	int currentSearchHit() const { return m_searchIndex; }
	int gotoNextSearchHit();          // 循环到下一个命中，返回新序号；无命中返回 -1
	int gotoPrevSearchHit();          // 循环到上一个命中，返回新序号；无命中返回 -1
	void clearSearchHighlight();      // 清空命中缓存与高亮并重绘
	// 宿主加载新文档（loadPdf/loadFromMemory）替换成功后回调：通知编辑会话解除绑定
	void setEditDetachHook(std::function<void()> fn) { m_editDetachHook = std::move(fn); }

protected:
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	friend class PdfPageCanvas;
	friend class PdfEditOverlay;

	// ---------------- v2.0.0 私有实现区（外部不得引用，可随实现调整） ----------------

	struct ViewAnchor {
		int page = 0;
		double fx = 0.5;
		double fy = 0.5;
	};
	struct CachedImage {
		QImage image;
		qint64 bytes = 0;
		QSize target;               // 请求的像素尺寸（HiDPI/高倍缩放限幅后）
	};
	struct SearchHit {
		int page = 0;
		QVector<QRectF> rects;      // 页面显示坐标 pt（Poppler 已换算 /Rotate 与 CropBox）
	};
	void resetSearchState();
	void goToSearchHit(int index);
	void drawPageSearchHighlights(QPainter &painter, int page, const QRectF &pageRect) const;

	void relayout();
	void applyScale(double newScale);
	void applyScrollInternal(int h, int v);
	ViewAnchor captureAnchor() const;
	void restoreAnchor(const ViewAnchor &a);
	double computeFitScale(FitMode mode) const;
	void updateCurrentPageFromScroll();
	void visiblePageRange(int &first, int &last) const;
	void schedulePrerender();
	void prerenderAroundViewport();
	void notifyPageChanged();
	bool canPan() const;

	QImage pageImage(int page);
	void touchLru(int page);
	void evictCacheIfNeeded(int keepPage);
	void invalidateImageCache();
	void invalidatePageCache(int page);
	bool loadDocumentInternal(std::unique_ptr<scpdf::IPdfDocument> doc, bool preserveView,
							  const QString &sourcePath, const QByteArray &sourceData,
							  QString &errorMsg);
	void refreshEditOverlay();
	void detachEditForNewDocument();

	// ---- 异步渲染（后台线程渲染 + 主线程贴图）----
	enum class AsyncState { Off, Opening, Ready, Failed };
	bool computePageTarget(int page, QSize &requested, QSize &target, qreal &dpr) const;
	QImage renderPageSynchronously(int page, const QSize &target);
	void storeRenderedImage(int page, QImage img, const QSize &requested,
							const QSize &target, qreal dpr);
	void restartAsyncRenderer(const QString &sourcePath, const QByteArray &sourceData);
	void cancelPendingPageRequests();
	void scheduleAsyncPage(int page);
	void pumpAsyncRender();
	void onRenderDocumentOpened(int pageCount, const QString &engineName);
	void onRenderOpenFailed(int code, const QString &message);
	void onRenderPageReady(int page, const QImage &image);
	void onRenderPageFailed(int page, int code, const QString &message);
	void updateCanvasPage(int page);

	// poppler-qt5 返回裸指针，poppler-qt6 返回 unique_ptr；统一用 unique_ptr 持有
	std::unique_ptr<scpdf::IPdfDocument> m_pdfDoc;
	int m_currentPage = 0;
	double m_scale = 1.0;
	QVector<QSizeF> m_pageSizesPt;   // 每页尺寸（pt 按 1.0 倍 = px 用，和旧版一致）
	QVector<QRectF> m_pageRects;     // 当前缩放/模式下的逻辑矩形（画布坐标系）

	ViewMode m_viewMode = ViewSinglePage;
	FitMode  m_fitMode  = FitNone;
	QColor   m_canvasColor = QColor(Qt::white);

	QScrollArea   *m_scrollArea = nullptr;
	PdfPageCanvas *m_canvas = nullptr;
	QTimer        *m_prerenderTimer = nullptr;   // 滚动停止后预渲染相邻页
	QTimer        *m_fitTimer = nullptr;         // viewport 变化后重算适应缩放

	QHash<int, CachedImage> m_imgCache;
	QList<int> m_lruOrder;           // 末尾最新
	qint64 m_lruBytes = 0;

	bool m_internalScroll = false;   // 程序内设置滚动条时抑制“按视口重算当前页”

	std::function<void(int)> m_pageChangedCb;   // 当前页变化 backtrack

	PdfEditOverlay *m_editOverlay = nullptr;    // M6：编辑工具 overlay（非拥有指针语义：由 remove 删除）
	EditPageRenderFn m_editPageRenderer;        // M6 复审：编辑会话页渲染器（可为空）
	std::function<void()> m_editDetachHook;     // M6 复审：换文档时通知会话解除绑定

	// 异步渲染服务（后台线程独立打开同一来源文档；编辑工作副本渲染器仍在主线程）
	std::unique_ptr<scpdf::PdfRenderService> m_renderService;
	AsyncState m_asyncState = AsyncState::Off;
	QVector<int> m_renderQueue;                 // 待请求页（去重）
	int m_renderActivePage = -1;                // 服务当前在途页
	QSize m_renderActiveTarget;
	bool m_renderPumping = false;
	QSet<int> m_renderFailedPages;              // 异步渲染失败页：退回主线程同步渲染

	// 搜索高亮/定位状态（命中框为页面显示坐标 pt，缩放/视图切换后仍有效）
	QString m_searchQuery;
	QVector<SearchHit> m_searchHits;
	int m_searchIndex = -1;

	// ---------------- v2.0.0 私有实现区 结束 ----------------

	scpdf::PdfEngineId m_engine = scpdf::PdfEngineId::Auto;
	QString m_engineName;
};

#endif // PDFPREVIEWWIDGET_H