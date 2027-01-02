#include "MuPdfDocument.h"
#include "MuPdfContext.h"
#include "MuPdfErrorMap.h"
#include "MuPdfPage.h"
#include "MuPdfPixmap.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <QByteArray>
#include <QHash>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>

namespace scpdf {

namespace {

constexpr int kMaxRenderSide = 8192;	// 交互预览上限  超了说明调用方没做 clamp
constexpr int kMaxHitsTotal = 4096;

struct SearchHitSink {
	QVector<PdfSearchHit> *hits = nullptr;
	int page = 0;
};

int searchHitCallback(fz_context *ctx, void *opaque, int numQuads, fz_quad *quads, int chapter, int page)
{
	(void)ctx;
	(void)chapter;
	(void)page;
	auto *sink = static_cast<SearchHitSink *>(opaque);
	if (!sink || !sink->hits || !quads) return 1;
	for (int i = 0; i < numQuads; ++i) {
		if (sink->hits->size() >= kMaxHitsTotal) return 1;
		const fz_quad &q = quads[i];
		const float x0 = std::min(std::min(q.ul.x, q.ur.x), std::min(q.ll.x, q.lr.x));
		const float y0 = std::min(std::min(q.ul.y, q.ur.y), std::min(q.ll.y, q.lr.y));
		const float x1 = std::max(std::max(q.ul.x, q.ur.x), std::max(q.ll.x, q.lr.x));
		const float y1 = std::max(std::max(q.ul.y, q.ur.y), std::max(q.ll.y, q.lr.y));

		PdfSearchHit hit;
		hit.page = sink->page;
		hit.rectsPt.append(QRectF(QPointF(x0, y0), QPointF(x1, y1)));
		sink->hits->append(hit);
	}
	return sink->hits->size() >= kMaxHitsTotal ? 1 : 0;
}

QString lookupMeta(fz_context *ctx, fz_document *doc, const char* key)
{
	// 字节调控
	char buf[512] = {0};
	int len = 0, failed = 0;
	fz_try(ctx) {
		len = fz_lookup_metadata(ctx, doc, key, buf, static_cast<int>(sizeof(buf)));
	} fz_catch(ctx) {
		failed = 1;
	}

	if (failed || len <= 0) return QString();
	return QString::fromUtf8(buf);
}

void appendUnicode(QString& out, int cp) {
	if (cp <= 0) return;
	if (cp <= 0xFFFF) {
		out.append(QChar(static_cast<ushort>(cp)));
		return;
	}

	const unsigned int v = static_cast<unsigned int>(cp) - 0x10000u;
	out.append(QChar(static_cast<ushort>(0xD800 + (v >> 10))));
	out.append(QChar(static_cast<ushort>(0xDC00 + (v & 0x3FF))));
}

// 页面坐标（pt，显示方向）→ 带内像素坐标
fz_matrix pageToBand(const QRectF& bounds, int targetW, int targetH, int bandTop) {
	const double bw = bounds.width();
	const double bh = bounds.height();
	const double sx = (bw > 0.0) ? (static_cast<double>(targetW) / bw) : 1.0;
	const double sy = (bh > 0.0) ? (static_cast<double>(targetH) / bh) : 1.0;

	fz_matrix m;
	m.a = static_cast<float>(sx);
	m.b = 0.0f;
	m.c = 0.0f;
	m.d = static_cast<float>(sy);
	m.e = static_cast<float>(-bounds.x() * sx);
	m.f = static_cast<float>(-bounds.y() * sy - bandTop);
	return m;
}

// ============================================================================
// 修复：MSVC 宿主不能直接引用 MinGW libmupdf.dll 导出的 FZ_DATA 常量（fz_identity 等）。
// MinGW 数据导出与 MSVC dllimport 读取不兼容，实测读到垃圾浮点（build/_abi_test 判别测试），
// 导致 fz_run_page 用垃圾矩阵渲染"成功"但内容全白。用宿主本地常量替代，语义相同。
// ============================================================================
constexpr fz_matrix kUnitMatrix = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };

} // namespace

struct MuPdfDocument::Impl {
	// 字段
	MuPdfContext ctx;
	QByteArray memData;          // M6：内存打开时 fz_open_memory 引用的字节缓冲（先于 doc 生命周期）
	fz_document* doc = nullptr;

	int pageCount = 0;
	PdfDocumentInfo info;
	mutable QHash<int, QSizeF> sizeCache;
	std::atomic<bool> cancel{false};
	QThread *ownerThread = nullptr;		// 文档单独线程

	~Impl()	{
		if (doc && ctx.valid()) 	fz_drop_document(ctx.get(), doc);
		doc = nullptr;
	}

	MuPdfPage loadPage(int page, PdfError &err) const
	{
		if (!doc) 	{
			err = muPdfError(PdfErrorCode::NotOpen, QStringLiteral("文档未打开"));
			return MuPdfPage();
		}

		if (page < 0 || page >= pageCount) 	{
			err = muPdfError(PdfErrorCode::InvalidArgument, QStringLiteral("page 越界: %1").arg(page));
			return MuPdfPage();
		}

		fz_context *c = ctx.get();
		fz_page *raw = nullptr;
		fz_var(raw);

		int failed = 0;
		fz_try(c) {
			raw = fz_load_page(c, doc, page);
		} fz_catch(c) {
			failed = 1;
			err = caughtMuPdfError(c, PdfErrorCode::RenderFailed, "load-page");
		}

		if (failed || !raw) {
			if (!failed)  err = muPdfError(PdfErrorCode::RenderFailed, QStringLiteral("加载页面失败"));
			return MuPdfPage();
		}
		return MuPdfPage(ctx.get(), raw);
	}
};

MuPdfDocument::MuPdfDocument() : d(std::make_unique<Impl>())
{
	d->ownerThread = QThread::currentThread();
}

MuPdfDocument::~MuPdfDocument() = default;

std::unique_ptr<IPdfDocument> MuPdfDocument::open(const QString &path, const PdfOpenOptions &options, PdfError &err)
{
	return openInternal(path, nullptr, options, err);
}

std::unique_ptr<IPdfDocument> MuPdfDocument::openFromMemory(const QByteArray &data, const PdfOpenOptions &options, PdfError &err)
{
	return openInternal(QString(), &data, options, err);
}

std::unique_ptr<IPdfDocument> MuPdfDocument::openInternal(const QString &path, const QByteArray *memData,
														  const PdfOpenOptions &options, PdfError &err)
{
	err = PdfError();
	auto self = std::unique_ptr<MuPdfDocument>(new MuPdfDocument());
	Impl *d = self->d.get();

	if (!d->ctx.valid()) {
		err = muPdfError(PdfErrorCode::OpenFailed, QStringLiteral("fz_new_context 失败"));
		return nullptr;
	}

	fz_context *ctx = d->ctx.get();

	fz_stream *stream = nullptr;
	fz_var(stream);
	int failed = 0;

	if (memData) {
		if (memData->isEmpty()) {
			err = muPdfError(PdfErrorCode::OpenFailed, QStringLiteral("内存数据为空"));
			return nullptr;
		}
		d->memData = *memData;   // 深拷贝，调用方释放/复写原缓冲不受影响
		const unsigned char *bytes = reinterpret_cast<const unsigned char *>(d->memData.constData());
		const size_t size = static_cast<size_t>(d->memData.size());
		fz_try(ctx) {
			stream = fz_open_memory(ctx, bytes, size);
		}
		fz_catch(ctx) {
			failed = 1;
			err = caughtMuPdfError(ctx, PdfErrorCode::OpenFailed, "open-memory");
		}
	} else {
		// Window 走宽字符 中文稳定
#ifdef Q_OS_WIN
		const std::wstring widePath = path.toStdWString();
		const wchar_t *nativePath = widePath.c_str();
#else
		const QByteArray narrowPath = path.toLocal8Bit();
		const char *nativePath = narrowPath.constData();
#endif
		fz_try(ctx) {
#ifdef Q_OS_WIN
			stream = fz_open_file_w(ctx, nativePath);
#else
			stream = fz_open_file(ctx, nativePath);
#endif
		}
		fz_catch(ctx) {
			failed = 1;
			err = caughtMuPdfError(ctx, PdfErrorCode::OpenFailed, "open-file");
		}
	}

	if (failed || !stream) {
		if (!failed)  err = muPdfError(PdfErrorCode::OpenFailed, QStringLiteral("打开文件失败"));
		return nullptr;
	}

	// fz_open_document_with_stream 只保留自己的引用，调用方必须释放本地 stream 引用；
	// 成功/失败都在 fz_always 中 drop，避免泄漏 fz_stream 及文件路径下的文件句柄
	fz_document* doc = nullptr;
	fz_var(doc);
	failed = 0;

	fz_try(ctx) {
		doc = fz_open_document_with_stream(ctx, "application/pdf", stream);
	}
	fz_always(ctx) {
		if (stream) {
			fz_drop_stream(ctx, stream);
			stream = nullptr;
		}
	}
	fz_catch(ctx) {
		failed = 1;
		err = caughtMuPdfError(ctx, PdfErrorCode::OpenFailed, "open-document");
	}

	if (failed || !doc) {
		if (!failed)  err = muPdfError(PdfErrorCode::OpenFailed, QStringLiteral("不是有效的PDF文件"));
		return nullptr;
	}

	// password
	int needsPassword = 0;
	failed = 0;
	fz_try(ctx) {
		needsPassword = fz_needs_password(ctx, doc);
	} fz_catch(ctx) {
		failed = 1;
		err = caughtMuPdfError(ctx, PdfErrorCode::OpenFailed, "needs-password");
	}
	if (failed) {
		fz_drop_document(ctx, doc);
		return nullptr;
	}

	if (needsPassword) {
		if (options.password.isEmpty()) {
			err = muPdfError(PdfErrorCode::PasswordRequired, QStringLiteral("文档需要密码"));
			fz_drop_document(ctx, doc);
			return nullptr;
		}

		const auto pwd = options.password.toUtf8();
		int accepted = 0;
		failed = 0;
		fz_try(ctx) {
			accepted = fz_authenticate_password(ctx, doc, pwd.constData());
		} fz_catch(ctx) {
			failed = 1;
			err = caughtMuPdfError(ctx, PdfErrorCode::BadPassword, "authenticate-password");
		}
		if (failed || !accepted) {
			if (!failed)  err = muPdfError(PdfErrorCode::BadPassword, QStringLiteral("密码错误"));
			fz_drop_document(ctx, doc);
			return nullptr;
		}
	}

	// 页数 pages
	int pages = 0;
	failed = 0;
	fz_try(ctx) {
		pages = fz_count_pages(ctx, doc);
	} fz_catch(ctx) {
		failed = 1;
		err = caughtMuPdfError(ctx, PdfErrorCode::Corrupt, "count-pages");
	}
	if (failed || pages <= 0) {
		if (!failed)  err = muPdfError(PdfErrorCode::Corrupt, QStringLiteral("文档页数错误"));
		fz_drop_document(ctx, doc);
		return nullptr;
	}

	// moc 元信息
	d->doc = doc;
	d->pageCount = pages;
	d->info.pageCount = pages;
	d->info.engine = PdfEngineId::MuPDF;
	d->info.engineName = QStringLiteral("MuPDF %1").arg(QString::fromLatin1(FZ_VERSION));
	d->info.encrypted = (needsPassword != 0);
	d->info.title = lookupMeta(ctx, doc, FZ_META_INFO_TITLE);
	d->info.author = lookupMeta(ctx, doc, FZ_META_INFO_AUTHOR);
	d->info.subject = lookupMeta(ctx, doc, FZ_META_INFO_SUBJECT);
	d->info.producer = lookupMeta(ctx, doc, FZ_META_INFO_PRODUCER);

	return self;
}

const PdfDocumentInfo &MuPdfDocument::info() const
{
	return d->info;
}

PdfCapabilities MuPdfDocument::capabilities() const
{
	PdfCapabilities c;
	c.text = true;
	c.search = true;
	c.caseSensitiveSearch = false;   // fz_search 默认忽略大小写
	c.annotations = true;            // render 默认走 fz_run_page，会带注释
	c.progress = true;
	c.cancellable = true;            // 粒度是"带"，不是任意字节
	return c;
}
int MuPdfDocument::pageCount() const
{
	return d->pageCount;
}
bool MuPdfDocument::pageSize(int page, QSizeF &sizePt, PdfError &err) const
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif
	sizePt = QSizeF();
	if (!d->doc) {
		err = muPdfError(PdfErrorCode::NotOpen, QStringLiteral("文档未打开"));
		return false;
	}

	const auto it = d->sizeCache.constFind(page);
	if (it != d->sizeCache.constEnd()) {
		sizePt = it.value();
		return true;
	}

	MuPdfPage p = d->loadPage(page, err);
	if (!p.valid())
		return false;

	QRectF bounds;
	if (!p.boundsPt(bounds, err))
		return false;
	if (bounds.width() <= 0.0 || bounds.height() <= 0.0) {
		err = muPdfError(PdfErrorCode::Corrupt, QStringLiteral("页面尺寸为 0"));
		return false;
	}

	sizePt = QSizeF(bounds.width(), bounds.height());
	d->sizeCache.insert(page, sizePt);
	return true;
}

bool MuPdfDocument::render(const PdfRenderSpec &spec, PdfRenderResult &out, PdfError &err)
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif

	out = PdfRenderResult{};
	err = PdfError{};

	if (!d->doc) {
		err = muPdfError(PdfErrorCode::NotOpen, QStringLiteral("文档未打开"));
		return false;
	}
	const QSize ts = spec.targetSize;
	if (ts.width() <= 0 || ts.height() <= 0) {
		err = muPdfError(PdfErrorCode::InvalidArgument, QStringLiteral("targetSize 非法"));
		return false;
	}
	if (ts.width() > kMaxRenderSide || ts.height() > kMaxRenderSide) {
		err = muPdfError(PdfErrorCode::InvalidArgument, QStringLiteral("targetSize 超过 %1 像素上限").arg(kMaxRenderSide));
		return false;
	}
	MuPdfPage page = d->loadPage(spec.page, err);
	if (!page.valid()) return false;

	QRectF bounds;
	if (!page.boundsPt(bounds, err))
		return false;
	if (bounds.width() <= 0.0 || bounds.height() <= 0.0) {
		err = muPdfError(PdfErrorCode::Corrupt, QStringLiteral("页面尺寸为 0"));
		return false;
	}
	// 注解外观刷新：外部工具/本模块写入的注解可能没有 AP 外观流，fz_run_page 会直接跳过，
	// 表现为"文档里有批注但预览看不到"。这里生成/刷新一次 AP（失败只告警，不阻断渲染）。
	if (spec.annotations) {
		fz_context *actx = d->ctx.get();
		fz_try(actx) {
			pdf_update_page(actx, reinterpret_cast<pdf_page *>(page.get()));
		} fz_catch(actx) {
			(void)fz_caught_message(actx);
		}
	}
	QImage image(ts, QImage::Format_RGB32);
	if (image.isNull()) {
		err = muPdfError(PdfErrorCode::OutOfMemory, QStringLiteral("QImage 分配失败"));
		return false;
	}
	image.fill(Qt::white);

	fz_context *ctx = d->ctx.get();
	fz_set_aa_level(ctx, spec.antialias ? 8 : 0);

	const int w = ts.width();
	const int h = ts.height();
	const int bandH = (spec.bandHeightPx > 0) ? std::min(spec.bandHeightPx, h) : h;
	const int totalBands = (h + bandH - 1) / bandH;

	for (int top = 0; top < h; top += bandH) {
		if (d->cancel.load(std::memory_order_acquire)) {
			out.cancelled = true;
			err = muPdfError(PdfErrorCode::Cancelled, QStringLiteral("已取消"));
			return false;
		}

		const int bh = std::min(bandH, h - top);

		fz_pixmap *pix = nullptr;
		fz_device *dev = nullptr;
		fz_var(pix);
		fz_var(dev);

		int failed = 0;
		fz_try(ctx) {
			fz_irect bbox = {0, 0, w, bh};
			// BGR + alpha：4 分量，和 QImage::Format_RGB32 的内存布局逐字节一致
			pix = fz_new_pixmap_with_bbox(ctx, fz_device_bgr(ctx), bbox, nullptr, 1);
			fz_clear_pixmap_with_value(ctx, pix, 255);
			const fz_matrix ctm = pageToBand(bounds, w, h, top);
			dev = fz_new_draw_device(ctx, ctm, pix);

			if (spec.annotations)  	fz_run_page(ctx, page.get(), dev, kUnitMatrix, nullptr);
			else                 	fz_run_page_contents(ctx, page.get(), dev, kUnitMatrix, nullptr);
			fz_close_device(ctx, dev);
		}
		fz_always(ctx) {
			fz_drop_device(ctx, dev);
			dev = nullptr;
		}
		fz_catch(ctx) {
			failed = 1;
			err = caughtMuPdfError(ctx, PdfErrorCode::RenderFailed, "render-band");
		}
		if (failed) {
			if (pix) fz_drop_pixmap(ctx, pix);
			return false;
		}
		if (!pix) {
			err = muPdfError(PdfErrorCode::RenderFailed, QStringLiteral("pixmap 为空"));
			return false;
		}

		QString why;
		MuPdfPixmap bandPix(ctx, pix);
		if (!bandPix.blitTo(image, top, &why)) {
			err = muPdfError(PdfErrorCode::RenderFailed, why);
			return false;
		}

		++out.bandsRendered;
		if (spec.onProgress && !spec.onProgress(out.bandsRendered, totalBands)) {
			out.cancelled = true;
			err = muPdfError(PdfErrorCode::Cancelled, QStringLiteral("已取消"));
			return false;
		}
	}
	out.image = image;
	return true;
}

bool MuPdfDocument::extractText(int page, QString &text, PdfError &err)
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif
	text.clear();
	err = PdfError{};

	MuPdfPage p = d->loadPage(page, err);
	if (!p.valid()) return false;

	fz_context *ctx = d->ctx.get();
	fz_stext_page *stext = nullptr;
	fz_var(stext);

	int failed = 0;
	fz_try(ctx) {
		stext = fz_new_stext_page_from_page(ctx, p.get(), nullptr);
	} fz_catch(ctx) {
		failed = 1;
		err = caughtMuPdfError(ctx, PdfErrorCode::RenderFailed, "stext");
	}

	if (failed || !stext) {
		if (!failed) err = muPdfError(PdfErrorCode::RenderFailed, QStringLiteral("stext 为空"));
		return false;
	}

	QString out;
	for (fz_stext_block *block = stext->first_block; block; block = block->next) {
		if (block->type != FZ_STEXT_BLOCK_TEXT) continue;
		for (fz_stext_line *line = block->u.t.first_line; line; line = line->next) {
			for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) {
				appendUnicode(out, ch->c);
			}
			out.append(QLatin1Char('\n'));
		}
	}

	fz_drop_stext_page(ctx, stext);
	text = out;
	return true;
}

int MuPdfDocument::pageRotation(int page) const
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif
	if (!d->doc || page < 0 || page >= pageCount()) return 0;
	PdfError ignored;
	MuPdfPage p = d->loadPage(page, ignored);
	if (!p.valid()) return 0;
	return p.rotationDeg();
}

bool MuPdfDocument::search(const QString &query, bool caseSensitive, QVector<PdfSearchHit> &hits, PdfError &err)
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif

	hits.clear();
	err = PdfError{};
	const auto needle = query.toUtf8();
	if (needle.isEmpty())	return true;

	// 与 PdfEdit_FindText 一致：走 fz_match_page_cb，支持大小写敏感（FZ_SEARCH_EXACT）
	const fz_search_options opt = caseSensitive ? FZ_SEARCH_EXACT : FZ_SEARCH_IGNORE_CASE;
	fz_context *ctx = d->ctx.get();

	for (int pageIndex = 0; pageIndex < pageCount(); ++pageIndex) {
		if (d->cancel.load(std::memory_order_acquire)) {
			err = muPdfError(PdfErrorCode::Cancelled, QStringLiteral("已取消"));
			return false;
		}
		MuPdfPage page = d->loadPage(pageIndex, err);
		if (!page.valid()) return false;

		SearchHitSink sink;
		sink.hits = &hits;
		sink.page = pageIndex;
		int failed = 0;
		fz_try(ctx) {
			fz_match_page_cb(ctx, page.get(), needle.constData(), searchHitCallback, &sink, opt);
		} fz_catch(ctx) {
			failed = 1;
			err = caughtMuPdfError(ctx, PdfErrorCode::RenderFailed, "search");
		}
		if (failed) return false;

		if (hits.size() >= kMaxHitsTotal) return true;	// 剩下的给UI翻页之后  再去查
	}
	return true;
}

bool MuPdfDocument::textLineQuadsInRects(int page, const QVector<QRectF> &rects, QVector<PdfTextQuad> &out, PdfError &err)
{
#ifdef QT_DEBUG
	Q_ASSERT(d->ownerThread == QThread::currentThread());
#endif

	out.clear();
	err = PdfError{};
	if (!d->doc) {
		err = muPdfError(PdfErrorCode::NotOpen, QStringLiteral("文档未打开"));
		return false;
	}

	std::vector<fz_rect> selectors;
	selectors.reserve(static_cast<std::size_t>(rects.size()));
	for (const QRectF &r : rects) {
		if (!std::isfinite(r.left()) || !std::isfinite(r.top()) ||
			!std::isfinite(r.width()) || !std::isfinite(r.height()) ||
			r.width() <= 0.0 || r.height() <= 0.0) {
			err = muPdfError(PdfErrorCode::InvalidArgument,
							 QStringLiteral("矩形非法（宽高必须大于 0）"));
			return false;
		}
		selectors.push_back(fz_make_rect(static_cast<float>(r.left()), static_cast<float>(r.top()), static_cast<float>(r.right()), static_cast<float>(r.bottom())));
	}

	MuPdfPage p = d->loadPage(page, err);
	if (!p.valid()) return false;

	fz_context *ctx = d->ctx.get();
	fz_stext_page *stext = nullptr;
	int failed = 0;
	fz_var(stext);
	fz_try(ctx) {
		stext = fz_new_stext_page_from_page(ctx, p.get(), nullptr);
		if (!stext) {
			failed = 2;
		} else {
			// 逐文本行聚合命中字符：首字符的 ul/ll + 末字符的 ur/lr 组成定向四边形，
			// 保留旋转文字/旋转页的行方向（不能再退化成轴对齐 bbox）
			out.reserve(64);
			for (fz_stext_block *block = stext->first_block; block; block = block->next) {
				if (block->type != FZ_STEXT_BLOCK_TEXT) continue;
				for (fz_stext_line *line = block->u.t.first_line; line; line = line->next) {
					bool hitAny = false;
					fz_quad first{};
					fz_quad last{};
					for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) {
						const fz_quad &q = ch->quad;
						const float cx0 = std::min(std::min(q.ul.x, q.ur.x), std::min(q.ll.x, q.lr.x));
						const float cy0 = std::min(std::min(q.ul.y, q.ur.y), std::min(q.ll.y, q.lr.y));
						const float cx1 = std::max(std::max(q.ul.x, q.ur.x), std::max(q.ll.x, q.lr.x));
						const float cy1 = std::max(std::max(q.ul.y, q.ur.y), std::max(q.ll.y, q.lr.y));
						if (!selectors.empty()) {
							bool hit = false;
							for (const fz_rect &sel : selectors) {
								if (cx0 < sel.x1 && cx1 > sel.x0 && cy0 < sel.y1 && cy1 > sel.y0) {
									hit = true;
									break;
								}
							}
							if (!hit) continue;
						}
						if (!hitAny) {
							first = q;
							hitAny = true;
						}
						last = q;
					}
					if (hitAny) {
						PdfTextQuad tq;
						tq.ul = QPointF(first.ul.x, first.ul.y);
						tq.ur = QPointF(last.ur.x, last.ur.y);
						tq.ll = QPointF(first.ll.x, first.ll.y);
						tq.lr = QPointF(last.lr.x, last.lr.y);
						out.append(tq);
					}
				}
			}
		}
	}
	fz_always(ctx) {
		if (stext) fz_drop_stext_page(ctx, stext);
	}
	fz_catch(ctx) {
		failed = 1;
		err = caughtMuPdfError(ctx, PdfErrorCode::RenderFailed, "text-line-quads");
	}
	if (failed == 2 && err.ok()) {
		err = muPdfError(PdfErrorCode::RenderFailed, QStringLiteral("stext 为空"));
	}
	return failed == 0;
}

void MuPdfDocument::requestCancel()
{
	d->cancel.store(true, std::memory_order_release);
}

void MuPdfDocument::resetCancel()
{
	d->cancel.store(false, std::memory_order_release);
}

bool MuPdfDocument::isCancelRequested() const
{
	return d->cancel.load(std::memory_order_acquire);
}

} // namespace scpdf