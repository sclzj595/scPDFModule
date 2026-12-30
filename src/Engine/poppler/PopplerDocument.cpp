#include "PopplerDocument.h"
#include "PopplerErrorMap.h"

#include <poppler/Poppler.h>

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QThread>

#include <atomic>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

namespace scpdf {

namespace {
	// 交互预览上限
constexpr int kMaxRenderSide = 8192;	// 交互预览上限，超了说明调用方没 clamp
constexpr int kMaxHitsTotal = 4096;
constexpr qint64 kMaxFallbackBytes = 128LL * 1024 * 1024;

// poppler-qt5 / poppler-qt6 的 unlock() 密码参数都是 QByteArray
	using PopplerPassword = QByteArray;
	inline PopplerPassword toPopplerPassword(const QString &password) { return password.toUtf8(); }

// poppler-qt6 的 load()/page() 返回 unique_ptr，poppler-qt5 返回裸指针；统一收成 unique_ptr 管理
#if QT_VERSION_MAJOR >= 6
inline std::unique_ptr<Poppler::Document> adoptPopplerDocument(std::unique_ptr<Poppler::Document> doc) { return doc; }
inline std::unique_ptr<Poppler::Page> adoptPopplerPage(std::unique_ptr<Poppler::Page> page) { return page; }
#else
inline std::unique_ptr<Poppler::Document> adoptPopplerDocument(Poppler::Document *doc) { return std::unique_ptr<Poppler::Document>(doc); }
inline std::unique_ptr<Poppler::Page> adoptPopplerPage(Poppler::Page *page) { return std::unique_ptr<Poppler::Page>(page); }
#endif

// poppler ≥ 24 的 Page::search 返回 Poppler::SearchResult（带 .rects 成员），
// 更早的版本直接返回 QList<QRectF>；这里按成员探测兼容两边，不写死版本号
template <typename T, typename = void>
struct SearchResult {
	static QList<QRectF> get(const T &value) { return value; }
};

template <typename T>
struct SearchResult<T, std::void_t<decltype(std::declval<T>().rects)>> {
	static QList<QRectF> get(const T &value) { return value.rects; }
};

// poppler 出的是 ARGB32（XBGR 内存布局，alpha 基本恒为 255），统一压成白底不透明 RGB32
bool toOpaqueRgb32(const QImage& src, QImage& dst, QString& why)
{
	if (src.isNull()) {
		why = QStringLiteral("渲染返回空图");
		return false;
	}
	dst = (src.format() == QImage::Format_ARGB32) ? src : src.convertToFormat(QImage::Format_ARGB32);
	if (dst.isNull()) {
		why = QStringLiteral("转换为 ARGB32 失败");
		return false;
	}
	return true;
}

} // namespace 

struct PopplerDocument::Impl {
	std::unique_ptr<Poppler::Document> doc;
	int pageCount = 0;
	PdfDocumentInfo info;
	mutable QHash<int, QSizeF> sizeCache;
	std::atomic<bool> cancel{false};
	QThread *ownerThread = nullptr;	// open的线程里面用
};


PopplerDocument::PopplerDocument() : d(std::make_unique<Impl>())
{
	d->ownerThread = QThread::currentThread();
}

PopplerDocument::~PopplerDocument() = default;

std::unique_ptr<PopplerDocument> PopplerDocument::open(const QString &pdfPath, const PdfOpenOptions &options, PdfError &error)
{
	error = PdfError();
	auto self = std::unique_ptr<PopplerDocument>(new PopplerDocument());
	Impl *d = self->d.get();
	if (!QFileInfo::exists(pdfPath)) {
		error = popplerError(PdfErrorCode::InvalidArgument, QStringLiteral("文件不存在: %1").arg(pdfPath));
		return nullptr;
	}

	std::unique_ptr<Poppler::Document> doc;
	// normal 
	popplerGuard("load", PdfErrorCode::OpenFailed, error, [&] {	doc = adoptPopplerDocument(Poppler::Document::load(pdfPath));  });
	// 中文字符 走宽字符 wchar
	// poppler-qt 内部走 QFile::encodeName（本地 8 位编码），
	//    非 ANSI 代码页的路径会直接打不开。只在失败时读进内存，正常路径不多一份拷贝。
	if (!doc) {
		QFile file(pdfPath);
		if (file.open(QIODevice::ReadOnly) && file.size() <= kMaxFallbackBytes) {
			const auto data = file.readAll();
			file.close();
			PdfError ignored;
			popplerGuard("load", PdfErrorCode::OpenFailed, ignored, [&] {	doc = adoptPopplerDocument(Poppler::Document::loadFromData(data));  });
		}
	}

	if (!doc) {
		if (error.ok())  error = popplerError(PdfErrorCode::OpenFailed, QStringLiteral("不是有效的PDF: %1").arg(pdfPath));
		return nullptr;
	}

	// 所有权先留在局部 unique_ptr，全部校验通过后再交给 Impl
	bool locked = true;
	if (!popplerGuard("is-locked", PdfErrorCode::OpenFailed, error, [&] { locked = doc->isLocked(); }))
		return nullptr;

	if (locked) {
		if (options.password.isEmpty()) {
			error = popplerError(PdfErrorCode::PasswordRequired, QStringLiteral("文档已加密"));
			return nullptr;
		}
		bool accepted = false;
		const PopplerPassword pwd = toPopplerPassword(options.password);
		if (!popplerGuard("unlock", PdfErrorCode::BadPassword, error,
		                  [&] { accepted = doc->unlock(pwd, pwd); }))
			return nullptr;
		if (!accepted) {
			error = popplerError(PdfErrorCode::BadPassword, QStringLiteral("密码不正确"));
			return nullptr;
		}
	}

	// 4) 页数
	int pages = 0;
	if (!popplerGuard("count-pages", PdfErrorCode::Corrupt, error, [&] { pages = doc->numPages(); }))
		return nullptr;
	if (pages <= 0) {
		error = popplerError(PdfErrorCode::Corrupt, QStringLiteral("页数异常"));
		return nullptr;
	}
	d->pageCount = pages;

	// 5) 文档级渲染开关（每次 render 还会按 spec 再改）
	PdfError hintErr;
	popplerGuard("render-hints", PdfErrorCode::Internal, hintErr, [&] {
		doc->setRenderHint(Poppler::Document::Antialiasing, true);
		doc->setRenderHint(Poppler::Document::TextAntialiasing, true);
	});

	// 6) 元信息
	d->info.pageCount = pages;
	d->info.engine = PdfEngineId::Poppler;
	d->info.encrypted = locked;
#if defined(POPPLER_QT6_VERSION)
	d->info.engineName = QStringLiteral("Poppler %1").arg(QString::fromLatin1(POPPLER_QT6_VERSION));
#elif defined(POPPLER_QT5_VERSION)
	d->info.engineName = QStringLiteral("Poppler %1").arg(QString::fromLatin1(POPPLER_QT5_VERSION));
#else
	d->info.engineName = QStringLiteral("Poppler");
#endif
	popplerGuard("meta", PdfErrorCode::Internal, hintErr, [&] {
		d->info.title = doc->info(QStringLiteral("Title"));
		d->info.author = doc->info(QStringLiteral("Author"));
		d->info.subject = doc->info(QStringLiteral("Subject"));
		d->info.producer = doc->info(QStringLiteral("Producer"));
	});
	
	d->doc = std::move(doc);
	return self;
}

const PdfDocumentInfo &PopplerDocument::info() const
{
	return d->info;
}

PdfCapabilities PopplerDocument::capabilities() const
{
	PdfCapabilities c;
	c.text = true;
	c.search = true;
	c.caseSensitiveSearch = true;	// 统一忽略大小写
	c.annotations = true;			// poppler-qt  没有开关  有注释  画进去
	c.progress = true;
	c.cancellable = true;
	return c;
}

int PopplerDocument::pageCount() const
{
	return d->pageCount;
}

bool PopplerDocument::pageSize(int page, QSizeF &sizePt, PdfError &err) const
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif

	sizePt = QSizeF();
	err = PdfError();

	if (!d->doc) {
		err = popplerError(PdfErrorCode::NotOpen, QStringLiteral("文档未打开"));
		return false;
	}
	if (page < 0 || page >= d->pageCount) {
		err = popplerError(PdfErrorCode::InvalidArgument, QStringLiteral("page 越界: %1").arg(page));
		return false;
	}

	const auto it = d->sizeCache.constFind(page);
	if (it != d->sizeCache.constEnd()) {
		sizePt = it.value();
		return true;
	}

	std::unique_ptr<Poppler::Page> p;
	if (!popplerGuard("page-size", PdfErrorCode::Corrupt, err, [&] { p = adoptPopplerPage(d->doc->page(page)); })) {
		return false;
	}

	if (!p) {
		err = popplerError(PdfErrorCode::RenderFailed, QStringLiteral("page 为空"));
		return false;
	}

	QSizeF size;
	if (!popplerGuard("page-size", PdfErrorCode::RenderFailed, err, [&] { size = p->pageSizeF(); })) {
		return false;
	}
	if (size.width() <= 0 || size.height() <= 0) {
		err = popplerError(PdfErrorCode::Corrupt, QStringLiteral("页面尺寸为 0"));
		return false;
	}
	
	sizePt = size;
	d->sizeCache.insert(page, sizePt);
	return true;
}

int PopplerDocument::pageRotation(int page) const
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif
	if (!d->doc || page < 0 || page >= d->pageCount)  return 0;
	PdfError ignored;
	std::unique_ptr<Poppler::Page> p;
	if (!popplerGuard("page-rotation", PdfErrorCode::Corrupt, ignored, [&] { p = adoptPopplerPage(d->doc->page(page)); }))
		return 0;
	if (!p)  return 0;
	int deg = 0;
	popplerGuard("page-rotation", PdfErrorCode::Internal, ignored, [&] {
		switch (p->orientation()) {
		case Poppler::Page::Landscape:   deg = 90;  break;
		case Poppler::Page::UpsideDown:  deg = 180; break;
		case Poppler::Page::Seascape:    deg = 270; break;
		default:                         deg = 0;   break;
		}
	});
	return deg;
}

bool PopplerDocument::render(const PdfRenderSpec &spec, PdfRenderResult &out, PdfError &err)
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif

	out = PdfRenderResult();
	err = PdfError();

	if (!d->doc) {
		err = popplerError(PdfErrorCode::NotOpen, QStringLiteral("文档未打开"));
		return false;
	}
	const QSize ts = spec.targetSize;
	if (ts.width() <= 0 || ts.height() <= 0) {
		err = popplerError(PdfErrorCode::InvalidArgument, QStringLiteral("targetSize 非法"));
		return false;
	}
	if (ts.width() > kMaxRenderSide || ts.height() > kMaxRenderSide) {
		err = popplerError(PdfErrorCode::InvalidArgument, QStringLiteral("targetSize 超过 %1 像素上限").arg(kMaxRenderSide));
		return false;
	}
	if (spec.page < 0 || spec.page >= d->pageCount) {
		err = popplerError(PdfErrorCode::InvalidArgument, QStringLiteral("page 越界: %1").arg(spec.page));
		return false;
	}
	if (d->cancel.load(std::memory_order_acquire)) {
		err = popplerError(PdfErrorCode::Cancelled, QStringLiteral("已取消"));
		return false;
	}

	std::unique_ptr<Poppler::Page> page;
	if (!popplerGuard("page", PdfErrorCode::RenderFailed, err, [&] { page = adoptPopplerPage(d->doc->page(spec.page)); })) {
		return false;
	}
	if (!page) {
		err = popplerError(PdfErrorCode::RenderFailed, QStringLiteral("page 为空"));
		return false;
	}
	// pageSize 已经按 /Rotate  换长度  和 renderImage 方向一致
	QSizeF pagePt = d->sizeCache.value(spec.page);
	if (pagePt.isEmpty()) {
		if (!popplerGuard("page-size", PdfErrorCode::RenderFailed, err, [&] { pagePt = page->pageSizeF(); })) {
			return false;
		}
		if (pagePt.width() <= 0.0 || pagePt.height() <= 0.0) {
			err = popplerError(PdfErrorCode::Corrupt, QStringLiteral("页面尺寸为 0"));
			return false;
		}
		d->sizeCache.insert(spec.page, pagePt);
	}
	// 抗锯齿  文档级 只对cur页面有效
	PdfError hintErr;
	popplerGuard("render-hints", PdfErrorCode::Internal, hintErr, [&] {
		d->doc->setRenderHint(Poppler::Document::Antialiasing, spec.antialias);
		d->doc->setRenderHint(Poppler::Document::TextAntialiasing, spec.antialias);
	});

	const double xres = static_cast<double>(ts.width()) * 72.0 / pagePt.width();
	const double yres = static_cast<double>(ts.height()) * 72.0 / pagePt.height();

	// 旋转页 poppler-qt 的 clip 参数语义不稳（裁出来会偏），带模式只对无旋转页开放
	const bool rotated = (page->orientation() != Poppler::Page::Rotate0);
	const bool bandMode = (spec.bandHeightPx > 0) && !rotated;

	if (!bandMode) {
		QImage raw;
		if (!popplerGuard("render", PdfErrorCode::RenderFailed, err, [&] { raw = page->renderToImage(xres, yres); })) {
			return false;
		}
		QImage rgba;
		QString why;
		if (!toOpaqueRgb32(raw, rgba, why)) {
			err = popplerError(PdfErrorCode::RenderFailed, why);
			return false;
		}
		// poppler 内部的 ceil 算像素数  差1px  区别都很大
		if (rgba.size() != ts)
			rgba = rgba.scaled(ts, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		if (rgba.size() != ts) {
			err = popplerError(PdfErrorCode::RenderFailed, QStringLiteral("缩放后尺寸仍不匹配"));
			return false;
		}

		out.image = rgba;
		out.bandsRendered = 1;
		return true;
	}

	// 分带：poppler 每带都要把整页 display list 走一遍，省的是峰值内存和取消粒度，不是渲染时间
	QImage canvas(ts, QImage::Format_RGB32);
	if (canvas.isNull()) {
		err = popplerError(PdfErrorCode::OutOfMemory, QStringLiteral("QImage 分配失败"));
		return false;
	}
	canvas.fill(Qt::white);
	const int w = ts.width();
	const int h = ts.height();
	const int bandH = std::min(spec.bandHeightPx, h);
	const int totalBands = (h + bandH - 1) / bandH;

	for (int top = 0; top < h; top += bandH) {
		if (d->cancel.load(std::memory_order_acquire)) {
			out.cancelled = true;
			err = popplerError(PdfErrorCode::Cancelled, QStringLiteral("已取消"));
			return false;
		}
		const int bh = std::min(bandH, h - top);
		QImage raw;
		// 显式给 w/h，poppler 就不再自己 ceil，出来的图尺寸是准的
		if (!popplerGuard("render-band", PdfErrorCode::RenderFailed, err, [&] { raw = page->renderToImage(xres, yres, 0, top, w, bh); }))
			return false;

		QImage rgba;
		QString why;
		if (!toOpaqueRgb32(raw, rgba, why)) {
			err = popplerError(PdfErrorCode::RenderFailed, why);
			return false;
		}
		// 带模式下只允许横向差几个像素，整带拉伸会引入带间错位，所以缩到 w×bh 而不是 ts
		if (rgba.width() != w || rgba.height() != bh)rgba = rgba.scaled(w, bh, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		for (int y = 0; y < bh; ++y)  std::memcpy(canvas.scanLine(top + y), rgba.constScanLine(y), static_cast<std::size_t>(w) * 4u);

		++out.bandsRendered;
		if (spec.onProgress && !spec.onProgress(out.bandsRendered, totalBands)) {
			out.cancelled = true;
			err = popplerError(PdfErrorCode::Cancelled, QStringLiteral("已取消"));
			return false;
		}
	}

	out.image = canvas;
	return true;
}

bool PopplerDocument::extractText(int page, QString &text, PdfError &err)
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif
	text.clear();
	err = PdfError();

	if (!d->doc) {
		err = popplerError(PdfErrorCode::NotOpen, QStringLiteral("文件未打开"));
		return false;
	}
	if (page < 0 || page >= d->pageCount) {
		err = popplerError(PdfErrorCode::InvalidArgument, QStringLiteral("page 越界: %1").arg(page));
		return false;
	}
	std::unique_ptr<Poppler::Page> p;
	if (!popplerGuard("page", PdfErrorCode::RenderFailed, err, [&] { p = adoptPopplerPage(d->doc->page(page)); })) {
		return false;
	}
	if (!p) {
		err = popplerError(PdfErrorCode::RenderFailed, QStringLiteral("页面为空"));
		return false;
	}
	// 默认 PhysicalLayout 按版面顺序出  接近MuPDF的stext遍历顺序
	QString raw;
	if (!popplerGuard("text", PdfErrorCode::RenderFailed, err, [&] { raw = p->text(QRectF()); })) {
		return false;
	}
	text = raw;
	return true;
}

bool PopplerDocument::search(const QString &query, bool caseSensitive, QVector<PdfSearchHit> &hits, PdfError &err)
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif
	hits.clear();
	err = PdfError();

	if (!d->doc) {
		err = popplerError(PdfErrorCode::NotOpen, QStringLiteral("文档未打开"));
		return false;
	}
	if (query.isEmpty())
		return true;

	// 两个引擎统一"忽略大小写"：需要精确大小写时由上层拿 extractText 的结果自己过滤
	if (caseSensitive) {
		err = popplerError(PdfErrorCode::Unsupported,
		                   QStringLiteral("本引擎按忽略大小写返回，大小写敏感请在上层过滤"));
		return false;
	}

	for (int i = 0; i < d->pageCount; ++i) {
		if (d->cancel.load(std::memory_order_acquire)) {
			err = popplerError(PdfErrorCode::Cancelled, QStringLiteral("已取消"));
			return false;
		}

		std::unique_ptr<Poppler::Page> p;
		if (!popplerGuard("page", PdfErrorCode::RenderFailed, err, [&] { p = adoptPopplerPage(d->doc->page(i)); }))
			return false;
		if (!p)
			continue;

		QList<QRectF> rects;
		if (!popplerGuard("search", PdfErrorCode::RenderFailed, err, [&] {
			    const auto raw = p->search(query, Poppler::Page::IgnoreCase);
			    rects = SearchResult<std::decay_t<decltype(raw)>>::get(raw);
		    }))
			return false;

		for (const QRectF &r : rects) {
			PdfSearchHit hit;
			hit.page = i;
			hit.rectsPt.append(r);
			hits.append(hit);

			if (hits.size() >= kMaxHitsTotal)
				return true;	// 够用了，剩下交给上层翻页再查
		}
	}
	return true;
}

void PopplerDocument::requestCancel()
{
	d->cancel.store(true, std::memory_order_release);
}

void PopplerDocument::resetCancel()
{
	d->cancel.store(false, std::memory_order_release);
}

bool PopplerDocument::isCancelRequested() const
{
	return d->cancel.load(std::memory_order_acquire);
}


} // namespace scpdf