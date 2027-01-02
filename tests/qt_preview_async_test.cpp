// Qt 预览控件（PdfPreviewWidget）异步渲染回归测试
// 构建：cmake -DSC_PDF_BUILD_TESTS=ON ...；运行需 QT_QPA_PLATFORM=offscreen 且 PATH 含 Qt/第三方运行时
// 覆盖：路径/内存异步打开、首帧占位 -> pageReady 贴图、翻页/缩放取消过期请求、连续模式多页队列、
//       编辑工作副本同步渲染与 refreshDirtyPages 脏页刷新、PdfRenderLimits 上限、在途析构安全

#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QRgb>
#include <QScrollBar>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>
#include <QWidget>

#include <cstdio>
#include <functional>

#include "PdfPreviewWidget.h"
#include "PdfRenderLimits.h"

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool cond, const char *name)
{
	if (cond) {
		++gPassed;
		std::printf("PASS %s\n", name);
	} else {
		++gFailed;
		std::printf("FAIL %s\n", name);
	}
}

void pump(int ms = 10)
{
	QCoreApplication::processEvents(QEventLoop::AllEvents, ms);
}

bool waitUntil(const std::function<bool()> &pred, int timeoutMs = 10000)
{
	QElapsedTimer t;
	t.start();
	while (t.elapsed() < timeoutMs) {
		if (pred()) return true;
		pump(15);
		QThread::msleep(3);
	}
	return pred();
}

// 生成最小多页 PDF：每页 612x792，含大色块（0=蓝 1=红 2=绿）+ 文字 + 左下黑块
QByteArray buildPdf(int pages)
{
	QVector<QByteArray> objs;
	objs.resize(3);   // 1 catalog, 2 pages, 3 font（占位，稍后回填）
	QVector<int> kids;
	for (int i = 0; i < pages; ++i) {
		const int pageObj = objs.size() + 1;
		const int contentObj = objs.size() + 2;
		kids.append(pageObj);
		const int ci = i % 3;
		const char *rgb = (ci == 0) ? "0 0 1" : (ci == 1 ? "1 0 0" : "0 1 0");
		const QByteArray cs = QByteArray("q ") + rgb + " rg 80 120 360 240 re f Q\n"
			+ "BT /F1 28 Tf 0 0 0 rg 72 700 Td (Async page " + QByteArray::number(i + 1)
			+ ") Tj ET\n"
			+ "q 0 0 0 rg 72 100 100 100 re f Q\n";
		objs.append(QByteArray());
		objs.append(QByteArray());
		objs[pageObj - 1] = QStringLiteral(
			"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
			"/Resources << /Font << /F1 3 0 R >> >> /Contents %1 0 R >>")
			.arg(contentObj).toLatin1();
		objs[contentObj - 1] = "<< /Length " + QByteArray::number(cs.size()) + " >>\nstream\n"
			+ cs + "endstream";
	}
	QByteArray kidsStr;
	for (int k : kids) kidsStr += QByteArray::number(k) + " 0 R ";
	objs[0] = "<< /Type /Catalog /Pages 2 0 R >>";
	objs[1] = "<< /Type /Pages /Kids [ " + kidsStr + "] /Count " + QByteArray::number(pages) + " >>";
	objs[2] = "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>";

	QByteArray pdf = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
	QVector<long long> offsets;
	for (int i = 0; i < objs.size(); ++i) {
		offsets.append(pdf.size());
		pdf += QByteArray::number(i + 1) + " 0 obj\n" + objs.at(i) + "\nendobj\n";
	}
	const long long xrefPos = pdf.size();
	pdf += "xref\n0 " + QByteArray::number(objs.size() + 1) + "\n";
	pdf += "0000000000 65535 f \n";
	for (long long off : offsets) {
		pdf += QByteArray::number(off).rightJustified(10, '0') + " 00000 n \n";
	}
	pdf += "trailer\n<< /Size " + QByteArray::number(objs.size() + 1) + " /Root 1 0 R >>\nstartxref\n"
		+ QByteArray::number(xrefPos) + "\n%%EOF\n";
	return pdf;
}

struct ColorCounts {
	long long red = 0;
	long long green = 0;
	long long blue = 0;
	long long yellow = 0;
	long long highlight = 0;
	long long dark = 0;
};

ColorCounts countColors(const QImage &src)
{
	ColorCounts c;
	if (src.isNull()) return c;
	const QImage img = src.convertToFormat(QImage::Format_RGB32);
	for (int y = 0; y < img.height(); y += 2) {
		const QRgb *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
		for (int x = 0; x < img.width(); x += 2) {
			const QRgb p = line[x];
			const int r = qRed(p), g = qGreen(p), b = qBlue(p);
			if (r > 180 && g < 90 && b < 90) ++c.red;
			else if (g > 170 && r < 90 && b < 90) ++c.green;
			else if (b > 200 && r < 40 && g < 40) ++c.blue;
			else if (r > 180 && g > 180 && b < 90) ++c.yellow;
			else if (r > 230 && g > 200 && b < 205 && (r - b) > 35) ++c.highlight;
			if (r < 80 && g < 80 && b < 80) ++c.dark;
		}
	}
	return c;
}

QImage grabImage(QWidget &w)
{
	return w.grab().toImage().convertToFormat(QImage::Format_RGB32);
}

} // namespace

int main(int argc, char **argv)
{
	// 无桌面环境默认离屏（调用方也可显式指定 QT_QPA_PLATFORM）
	if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
		qputenv("QT_QPA_PLATFORM", "offscreen");
	}
	QApplication app(argc, argv);

	QTemporaryDir tempDir;
	if (!tempDir.isValid()) {
		std::printf("FAIL temporary dir\n");
		return 1;
	}
	const QString pdfPath = tempDir.filePath(QStringLiteral("async_preview.pdf"));
	{
		QFile f(pdfPath);
		if (!f.open(QIODevice::WriteOnly)) {
			std::printf("FAIL write test pdf\n");
			return 1;
		}
		f.write(buildPdf(3));
	}

	// ------------------------------------------------------------------
	// 1) 路径打开：异步打开 -> 首帧占位 -> pageReady 贴图
	// ------------------------------------------------------------------
	PdfPreviewWidget w;
	w.resize(760, 920);
	w.show();
	pump(20);

	QString err;
	const bool okPath = w.loadPdf(pdfPath, err);
	check(okPath, "loadPdf succeeds");
	check(err.isEmpty(), "loadPdf error message empty");
	check(w.pageCount() == 3, "pageCount == 3");
	// loadPdf 返回时后台文档还未在事件循环中回报打开完成
	check(!w.isAsyncRenderActive(), "loadPdf returns while background open is still pending");
	check(waitUntil([&] { return w.isAsyncRenderActive(); }),
		  "background render service reports document opened asynchronously");

	// 首帧：同步光栅化不在 UI 线程做，立即返回占位（尚未有蓝色色块）
	const ColorCounts first = countColors(grabImage(w));
	check(!w.isAsyncRenderIdle(), "first paint schedules background render and returns without waiting");
	check(first.blue < 300, "first paint is a placeholder (page content not rasterized yet)");

	const bool rendered0 = waitUntil([&] {
		const ColorCounts c = countColors(grabImage(w));
		return c.blue > 12000 && c.dark > 200;
	});
	check(rendered0, "page 0 text/blue block painted after async pageReady arrives");
	check(waitUntil([&] { return w.isAsyncRenderIdle(); }), "async render idle after page 0 ready");

	// ------------------------------------------------------------------
	// 2) 翻页 / 快速切换：取消过期请求，只显示最终页
	// ------------------------------------------------------------------
	w.setPage(1);
	const ColorCounts page1First = countColors(grabImage(w));
	check(page1First.red < 300, "page switch first paint is placeholder until async ready");
	check(waitUntil([&] {
		const ColorCounts c = countColors(grabImage(w));
		return c.red > 12000 && c.blue < 300;
	}), "page 1 (red) rendered, page 0 (blue) not shown");

	// 连续快速切页：中间请求应被取消/丢弃，最终停留在第 2 页（绿色）
	w.setPage(0);
	w.setPage(1);
	w.setPage(2);
	check(w.currentPage() == 2, "rapid page switching ends on page 2");
	check(waitUntil([&] {
		const ColorCounts c = countColors(grabImage(w));
		return c.green > 12000 && c.red < 300 && c.blue < 300;
	}), "rapid switching cancels stale requests and shows only final page (green)");
	check(waitUntil([&] { return w.isAsyncRenderIdle(); }), "async idle after rapid switching");

	// ------------------------------------------------------------------
	// 3) 缩放 + 连续模式：多页队列（可见页 + 预渲染）按序出图
	// ------------------------------------------------------------------
	w.setViewMode(PdfPreviewWidget::ViewContinuous);
	w.setZoomPercent(35);
	w.scrollToPage(0);
	pump(20);
	const bool continuousOk = waitUntil([&] {
		const ColorCounts c = countColors(grabImage(w));
		return c.blue > 500 && c.red > 500 && c.green > 500;
	}, 12000);
	check(continuousOk, "continuous mode renders multiple visible pages via async queue");
	check(waitUntil([&] { return w.isAsyncRenderIdle(); }), "async queue drains in continuous mode");

	// 恢复单页 100% 供后续编辑通道测试使用
	w.setViewMode(PdfPreviewWidget::ViewSinglePage);
	w.setZoomPercent(100);
	w.setPage(0);
	check(waitUntil([&] {
		const ColorCounts c = countColors(grabImage(w));
		return c.blue > 12000 && c.red < 300;
	}), "back to page 0 single-page 100% renders blue again");

	// ------------------------------------------------------------------
	// 4) 内存加载（loadFromMemory / reloadFromMemory）
	// ------------------------------------------------------------------
	PdfPreviewWidget wm;
	wm.resize(760, 920);
	wm.show();
	pump(20);
	const QByteArray memPdf = buildPdf(2);
	QString merr;
	const bool okMem = wm.loadFromMemory(memPdf, merr);
	check(okMem, "loadFromMemory succeeds");
	check(!wm.isAsyncRenderActive(), "loadFromMemory returns while background open pending");
	check(waitUntil([&] { return wm.isAsyncRenderActive(); }), "memory document opened asynchronously");
	check(waitUntil([&] {
		const ColorCounts c = countColors(grabImage(wm));
		return c.blue > 12000 && c.dark > 200;
	}), "memory-loaded page 0 rendered asynchronously");

	// 非法内存重载：失败但不破坏当前文档/已渲染缓存
	const bool badReload = wm.reloadFromMemory(QByteArray("not a pdf"), merr);
	check(!badReload, "reloadFromMemory rejects invalid data");
	const ColorCounts afterBad = countColors(grabImage(wm));
	check(afterBad.blue > 12000, "failed reload keeps previous content intact");

	const bool reloadOk = wm.reloadFromMemory(memPdf, merr);
	check(reloadOk, "reloadFromMemory succeeds with valid data");
	check(waitUntil([&] { return wm.isAsyncRenderActive() && wm.isAsyncRenderIdle(); }),
		  "reload restarts async renderer and becomes ready/idle");
	check(waitUntil([&] {
		const ColorCounts c = countColors(grabImage(wm));
		return c.blue > 12000;
	}), "reloaded memory document renders again");
	check(wm.searchTextHighlight(QStringLiteral("Async")) == 2 && wm.currentPage() == 0,
		  "memory-loaded document search finds 2 hits and jumps to page 0");
	check(countColors(grabImage(wm)).highlight > 100, "memory document search draws highlight");
	check(wm.gotoNextSearchHit() == 1 && wm.currentPage() == 1,
		  "memory document SearchNext moves to page 1");
	wm.clearSearchHighlight();

	// ------------------------------------------------------------------
	// 5) 编辑工作副本通道：主线程同步渲染 + refreshDirtyPages 脏页刷新
	// ------------------------------------------------------------------
	int editCalls = 0;
	int lastW = 0, lastH = 0;
	bool useGreen = false;
	w.setEditPageRenderer([&](int page, int widthPx, int heightPx, QString &e) -> QImage {
		Q_UNUSED(page);
		e.clear();
		++editCalls;
		lastW = widthPx;
		lastH = heightPx;
		QImage img(widthPx, heightPx, QImage::Format_RGB32);
		img.fill(useGreen ? qRgb(0, 200, 0) : qRgb(220, 220, 0));
		return img;
	});
	const ColorCounts editYellow = countColors(grabImage(w));
	check(editYellow.yellow > 12000 && editYellow.blue < 300,
		  "edit renderer takes precedence (yellow work copy shown, PDF blue not shown)");
	check(editCalls >= 1, "edit renderer invoked for dirty page");
	check(lastW > 300 && lastH > 400, "edit renderer receives positive pixel target size");
	check(w.isAsyncRenderIdle(), "edit-mode rendering does not schedule background page requests");

	useGreen = true;
	check(w.refreshDirtyPages(QVector<int>{0}), "refreshDirtyPages accepts valid dirty page");
	const ColorCounts editGreen = countColors(grabImage(w));
	check(editGreen.green > 12000 && editGreen.yellow < 300,
		  "refreshDirtyPages invalidates cache and re-renders edited page (green)");
	check(!w.refreshDirtyPages(QVector<int>{99}), "refreshDirtyPages rejects out-of-range page");

	// 退出编辑态：回到后台异步渲染，旧编辑缓存不残留
	w.clearEditPageRenderer();
	const ColorCounts afterClearFirst = countColors(grabImage(w));
	check(afterClearFirst.green < 300, "clearing edit renderer drops edited bitmap (placeholder first)");
	check(waitUntil([&] {
		const ColorCounts c = countColors(grabImage(w));
		return c.blue > 12000 && c.green < 300;
	}), "after edit mode cleared, async rendering restores original PDF page");
	check(waitUntil([&] { return w.isAsyncRenderIdle(); }), "async idle after leaving edit mode");

	// ------------------------------------------------------------------
	// 6) 搜索高亮/定位（v2 SearchText 增强 + 新增导航/清除）
	// ------------------------------------------------------------------
	const int hitCount = w.searchTextHighlight(QStringLiteral("async"));   // 忽略大小写，3 页各 1 处
	check(hitCount == 3 && w.searchHitCount() == 3,
		  "searchTextHighlight finds 3 hits case-insensitively");
	check(w.currentSearchHit() == 0 && w.currentPage() == 0,
		  "search jumps to first hit (page 0, index 0)");
	check(countColors(grabImage(w)).highlight > 100, "search highlight is drawn over matched text");

	int idx = w.gotoNextSearchHit();
	check(idx == 1 && w.currentSearchHit() == 1 && w.currentPage() == 1,
		  "SearchNext moves to hit 1 on page 1");
	check(waitUntil([&] {
		const ColorCounts c = countColors(grabImage(w));
		return c.highlight > 100;
	}), "highlight follows current hit after page switch");
	idx = w.gotoNextSearchHit();
	check(idx == 2 && w.currentPage() == 2, "SearchNext moves to hit 2 on page 2");
	idx = w.gotoNextSearchHit();
	check(idx == 0 && w.currentPage() == 0, "SearchNext wraps to hit 0 on page 0");
	idx = w.gotoPrevSearchHit();
	check(idx == 2 && w.currentPage() == 2, "SearchPrev wraps to last hit on page 2");
	idx = w.gotoPrevSearchHit();
	check(idx == 1 && w.currentPage() == 1, "SearchPrev moves back to hit 1 on page 1");

	const bool found = w.searchText(QStringLiteral("page 2"));
	check(found && w.searchHitCount() >= 1 && w.currentSearchHit() == 0 && w.currentPage() == 1,
		  "v2 searchText highlights and jumps to first hit");
	check(countColors(grabImage(w)).highlight > 100, "v2 searchText draws highlight");
	const bool notFound = w.searchText(QStringLiteral("definitely-not-present-xyz"));
	check(!notFound && w.searchHitCount() == 0 && w.currentSearchHit() == -1,
		  "searchText miss clears hit cache and current index");
	check(countColors(grabImage(w)).highlight < 5, "search miss removes highlight pixels");
	check(w.gotoNextSearchHit() == -1 && w.gotoPrevSearchHit() == -1,
		  "navigation with no hits returns -1");
	check(w.searchTextHighlight(QString()) == 0, "empty query clears highlight");

	check(w.searchTextHighlight(QStringLiteral("Async")) == 3, "re-search returns 3 hits");
	check(countColors(grabImage(w)).highlight > 100, "re-search draws highlight again");
	w.clearSearchHighlight();
	check(w.searchHitCount() == 0 && w.currentSearchHit() == -1, "clearSearchHighlight resets state");
	check(countColors(grabImage(w)).highlight < 5, "clearSearchHighlight removes highlight pixels");

	// 连续模式 + 150%：命中第 3 页时切当前页并把视口滚动到命中处
	w.setViewMode(PdfPreviewWidget::ViewContinuous);
	w.setZoomPercent(150);
	w.setPage(0);
	pump(20);
	check(w.searchTextHighlight(QStringLiteral("Async page 3")) == 1 && w.currentSearchHit() == 0,
		  "continuous search finds single hit on page 2");
	check(w.currentPage() == 2, "continuous search switches current page to hit page");
	int vMax = 0;
	int vVal = 0;
	for (QScrollBar *sb : w.findChildren<QScrollBar *>()) {
		if (sb->maximum() > 0) {
			vMax = qMax(vMax, sb->maximum());
			vVal = qMax(vVal, sb->value());
		}
	}
	check(vMax > 0 && vVal > 0, "continuous search scrolls viewport to the hit");
	w.clearSearchHighlight();
	w.setViewMode(PdfPreviewWidget::ViewSinglePage);
	w.setPage(0);
	w.setZoomPercent(100);
	check(waitUntil([&] { return w.isAsyncRenderIdle(); }), "async idle after search navigation checks");

	// ------------------------------------------------------------------
	// 7) PdfRenderLimits 接入与缩放边界
	// ------------------------------------------------------------------
	check(qAbs(scpdf::clampPdfRenderScale(0.001) - 0.1) < 1e-9, "clampPdfRenderScale lower bound 0.1");
	check(qAbs(scpdf::clampPdfRenderScale(99.0) - 8.0) < 1e-9, "clampPdfRenderScale upper bound 8.0");
	const QSize normal = scpdf::clampPdfRenderSize(QSizeF(612, 792), 1.0);
	check(normal == QSize(612, 792), "clampPdfRenderSize keeps normal page size");
	const QSize huge = scpdf::clampPdfRenderSize(QSizeF(100000, 100000), 1.0);
	check(huge.width() <= scpdf::kPdfRenderMaxSide && huge.height() <= scpdf::kPdfRenderMaxSide,
		  "clampPdfRenderSize caps side to 8192");
	check(static_cast<qint64>(huge.width()) * huge.height() <= scpdf::kPdfRenderMaxPixels,
		  "clampPdfRenderSize caps total pixels to 64M");
	w.setZoomPercent(1000);
	check(w.zoomPercent() == 800, "preview zoom clamps at 800% (kPdfRenderMaxScale)");
	w.setZoomPercent(1);
	check(w.zoomPercent() == 10, "preview zoom clamps at 10% (kPdfRenderMinScale)");
	w.setZoomPercent(100);

	// ------------------------------------------------------------------
	// 8) 在途析构安全：请求已发出但未完成时销毁控件
	// ------------------------------------------------------------------
	bool destructedOk = false;
	{
		PdfPreviewWidget *tmp = new PdfPreviewWidget();
		tmp->resize(760, 920);
		tmp->show();
		pump(10);
		QString terr;
		if (tmp->loadPdf(pdfPath, terr) && waitUntil([&] { return tmp->isAsyncRenderActive(); })) {
			tmp->setZoomPercent(200);
			QImage placeholder = grabImage(*tmp);   // 触发后台整页渲染请求
			Q_UNUSED(placeholder);
			QElapsedTimer dt;
			dt.start();
			delete tmp;
			destructedOk = (dt.elapsed() < 15000);
			pump(20);
		} else {
			delete tmp;
		}
	}
	check(destructedOk, "destroying widget with in-flight render completes safely without hang/crash");

	std::printf("\n%d passed, %d failed\n", gPassed, gFailed);
	if (gFailed == 0) std::printf("ALL OK\n");
	return gFailed == 0 ? 0 : 1;
}
