#include "PdfViewSession.h"
#include "PdfEngineFactory.h"
#include "PdfRenderLimits.h"

#include <QImage>
#include <QSize>

#include <cstdlib>
#include <cstring>

namespace scpdf {

namespace {

// engineErrorCode -> v3 ErrorCode
int mapEngineErr(const PdfError& pe) {
	switch (pe.code) {
		case PdfErrorCode::InvalidArgument:   return PDF_EDIT_ERR_INVALID_ARG;
		case PdfErrorCode::NotOpen:           return PDF_EDIT_ERR_NOT_OPEN;
		case PdfErrorCode::OpenFailed:        return PDF_EDIT_ERR_IO;
		case PdfErrorCode::PasswordRequired:  return PDF_EDIT_ERR_PASSWORD;
		case PdfErrorCode::BadPassword:       return PDF_EDIT_ERR_BAD_PASSWORD;
		case PdfErrorCode::Corrupt:           return PDF_EDIT_ERR_CORRUPT;
		case PdfErrorCode::Unsupported:       return PDF_EDIT_ERR_UNSUPPORTED;
		case PdfErrorCode::Cancelled:         return PDF_EDIT_ERR_CANCELLED;
		case PdfErrorCode::OutOfMemory:       return PDF_EDIT_ERR_OOM;
		case PdfErrorCode::RenderFailed:      return PDF_EDIT_ERR_INTERNAL;
		default:                              return PDF_EDIT_ERR_INTERNAL;
	}
}

int normalizeEngine(int code) {
	return (code >= 0 && code <= 2) ? code : 0;
}

// 未旋转 top-left pt 矩形 -> 显示 pt 矩形（/Rotate 顺时针显示；dispW/H = 包含旋转与裁剪的显示尺寸）
QRectF toDisplayRect(const QRectF &r, int rot, double dispW, double dispH)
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

PdfEditQuad toQuad(const QRectF &r)
{
	PdfEditQuad q{};
	q.ul.x = r.left();  q.ul.y = r.top();
	q.ur.x = r.right(); q.ur.y = r.top();
	q.ll.x = r.left();  q.ll.y = r.bottom();
	q.lr.x = r.right(); q.lr.y = r.bottom();
	return q;
}

PdfEditQuad toEditQuad(const PdfTextQuad &q)
{
	PdfEditQuad out{};
	out.ul.x = q.ul.x(); out.ul.y = q.ul.y();
	out.ur.x = q.ur.x(); out.ur.y = q.ur.y();
	out.ll.x = q.ll.x(); out.ll.y = q.ll.y();
	out.lr.x = q.lr.x(); out.lr.y = q.lr.y();
	return out;
}

} // namespace

PdfViewSession::PdfViewSession() = default;

PdfViewSession::~PdfViewSession()
{
	close();
}

bool PdfViewSession::open(const QString &path, const QString &password, int engine, QString &err)
{
	close();
	return openPath(path, password, normalizeEngine(engine), err);
}

bool PdfViewSession::openFromMemory(const QByteArray &data, const QString &password, int engine, QString &err)
{
	close();
	if (data.isEmpty()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("内存数据为空"), err);
	// QTemporary   ~ autoRemove
	m_tmpFile = std::make_unique<QTemporaryFile>();
	m_tmpFile->setAutoRemove(true);
	if (!m_tmpFile->open()) {
		m_tmpFile.reset();
		return fail(PDF_EDIT_ERR_IO, QStringLiteral("无法创建临时文件"), err);
	}

	const qint64 written = m_tmpFile->write(data);
	// 写完就关   避免share冲突
	m_tmpFile->close();
	if (written != data.size()) {
		m_tmpFile.reset();
		return fail(PDF_EDIT_ERR_IO, QStringLiteral("写入临时文件失败"), err);
	}

	if (!openPath(m_tmpFile->fileName(), password, engine, err)) {
		const int code = m_lastCode;
		const QString msg = m_lastMsg;
		close();
		m_lastCode = code;
		m_lastMsg = msg;
		return false;
	}
	return true;
}

void PdfViewSession::close()
{
	// 先释放文档再释放临时文件（引擎持有文件路径/流）
	if (m_doc) m_doc.reset();
	if (m_tmpFile) {
		m_tmpFile->close();
		m_tmpFile.reset();
	}
	m_path.clear();
	m_password.clear();
	m_engineName.clear();
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
}

bool PdfViewSession::getPageInfo(int page, PdfViewPageInfo &out, QString &err)
{
	if (!m_doc) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("视图未打开"), err);
	if (page < 0 || page >= m_doc->pageCount()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1").arg(page), err);

	out.h.structSize = static_cast<int>(sizeof(PdfViewPageInfo));
	out.h.version = PDF_EDIT_API_VERSION;
	out.rotation = m_doc->pageRotation(page);
	out.widthPt = 0.0;
	out.heightPt = 0.0;
	out.cropX = out.cropY = out.cropWPt = out.cropHPt = 0.0;

	QSizeF sizePt;
	PdfError pe;
	if (!m_doc->pageSize(page, sizePt, pe)) {
		const QString msg = pe.message.isEmpty() ? QStringLiteral("读取页面信息失败") : pe.message;
		return fail(mapEngineErr(pe), msg, err);
	}
	out.widthPt = sizePt.width();      // IPdfDocument::pageSize 已含旋转与裁剪的显示尺寸
	out.heightPt = sizePt.height();
	// crop 系列 P0 口径：原点固定 0、宽高=显示尺寸（暂不暴露原始 CropBox 偏移）
	out.cropWPt = sizePt.width();
	out.cropHPt = sizePt.height();
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

bool PdfViewSession::findText(const QString &query, int page, bool caseSensitive, QVector<TextHit> &hits, QString &err)
{
	hits.clear();
	if (!m_doc) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("视图未打开"), err);
	if (page < -1 || page >= m_doc->pageCount()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1").arg(page), err);

	PdfError pe;
	QVector<PdfSearchHit> found;
	if (!m_doc->search(query, caseSensitive, found, pe)) {
		// 大小写敏感等引擎不支持的能力不算致命失败：按 0 命中返回
		if (pe.code == PdfErrorCode::Unsupported) {
			m_lastCode = PDF_EDIT_OK;
			m_lastMsg.clear();
			return true;
		}
		const QString msg = pe.message.isEmpty() ? QStringLiteral("搜索失败") : pe.message;
		return fail(mapEngineErr(pe), msg, err);
	}

	// MuPDF 的 fz_search_page 返回 fitz 显示坐标（含 /Rotate/CropBox），不能再做一次
	// toDisplayRect；Poppler 的 search 返回未旋转页面坐标，沿用原有显示换算
	const bool alreadyDisplay = (m_doc->info().engine == PdfEngineId::MuPDF);
	for (const PdfSearchHit &hit : found) {
		if (page >= 0 && hit.page != page) continue;
		TextHit th;
		th.page = hit.page;
		const int rot = m_doc->pageRotation(hit.page);
		QSizeF sz;
		PdfError szErr;
		if (!m_doc->pageSize(hit.page, sz, szErr)) sz = QSizeF(0, 0);
		th.quads.reserve(hit.rectsPt.size());
		for (const QRectF &r : hit.rectsPt) {
			if (alreadyDisplay)
				th.quads.push_back(toQuad(r));
			else
				th.quads.push_back(toQuad(toDisplayRect(r, rot, sz.width(), sz.height())));
		}
		hits.push_back(th);
	}
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

bool PdfViewSession::textQuadsInRects(int page, const PdfEditRect *rects, int rectCount, QVector<PdfEditQuad> &outQuads, QString &err)
{
	outQuads.clear();
	if (!m_doc) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("视图未打开"), err);
	if (page < 0 || page >= m_doc->pageCount()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1").arg(page), err);
	if (rectCount < 0 || (rectCount > 0 && !rects)) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rects 参数非法"), err);

	QVector<QRectF> sel;
	sel.reserve(rectCount);
	for (int i = 0; i < rectCount; ++i) {
		const PdfEditRect &r = rects[i];
		if (!(r.w > 0.0) || !(r.h > 0.0))
			return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rect 宽高必须大于 0（index=%1）").arg(i), err);
		sel.append(QRectF(r.x, r.y, r.w, r.h));
	}

	PdfError pe;
	QVector<PdfTextQuad> lines;
	if (!m_doc->textLineQuadsInRects(page, sel, lines, pe)) {
		const QString msg = pe.message.isEmpty() ? QStringLiteral("文本行几何提取失败") : pe.message;
		return fail(mapEngineErr(pe), msg, err);
	}
	// 引擎返回的已是显示坐标（含 /Rotate 与 CropBox）的定向四边形，直接转换
	outQuads.reserve(lines.size());
	for (const PdfTextQuad &q : lines)
		outQuads.push_back(toEditQuad(q));
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

bool PdfViewSession::setEngine(int engine)
{
	if (!m_doc) {
		m_lastCode = PDF_EDIT_ERR_NOT_OPEN;
		m_lastMsg = QStringLiteral("未打开PDF文件");
		return false;
	}
	if (engine < 0 || engine > 2) {
		m_lastCode = PDF_EDIT_ERR_INVALID_ARG;
		m_lastMsg = QStringLiteral("无效的引擎ID");
		return false;
	}
	if (static_cast<PdfEngineId>(engine) == m_doc->info().engine) return true;

	// 热切换
	PdfOpenOptions opt;
	opt.password = m_password;
	opt.engine = static_cast<PdfEngineId>(normalizeEngine(engine));
	PdfError pe;
	std::unique_ptr<IPdfDocument> doc = PdfEngineFactory::open(m_path, opt, pe);
	if (!doc) {
		m_lastCode = mapEngineErr(pe);
		m_lastMsg = pe.message.isEmpty() ? QStringLiteral("切换引擎失败") : pe.message;
		return false;
	}
	m_doc = std::move(doc);
	m_engineName = m_doc->info().engineName;
	if (m_engineName.isEmpty()) m_engineName = QString::fromLatin1(PdfEngineFactory::engineName(m_doc->info().engine));
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

bool PdfViewSession::renderPage(int page, int widthPx, int heightPx, int flags, unsigned char **outData, int *outStride, int *outW, int *outH, QString &err)
{
	if (!outData || !outStride || !outW || !outH) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("输出参数为空"), err);

	*outData = nullptr;
	*outStride = 0;
	*outW = 0;
	*outH = 0;

	if (!m_doc) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("视图未打开"), err);
	if (page < 0 || page >= m_doc->pageCount()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1").arg(page),  err);
	// 上限与引擎层 PdfRenderLimits 对齐（单边 kPdfRenderMaxSide / 总像素 kPdfRenderMaxPixels）
	if (widthPx <= 0 || heightPx <= 0 || widthPx > kPdfRenderMaxSide || heightPx > kPdfRenderMaxSide || static_cast<qint64>(widthPx) * heightPx > kPdfRenderMaxPixels)
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("渲染尺寸非法: %1 × %2 px").arg(widthPx).arg(heightPx), err);

	PdfRenderSpec spec;
	spec.page = page;
	spec.targetSize = QSize(widthPx, heightPx);
	spec.annotations = (flags & 1) != 0;       // bit0=含注释
	spec.antialias = (flags & 2) != 0;         // bit1=抗锯齿

	PdfRenderResult ans;
	PdfError pe;
	if (!m_doc->render(spec, ans, pe) || (ans.image.isNull())) {
		const QString msg = pe.message.isEmpty() ? QStringLiteral("渲染失败") : pe.message;
		return fail(mapEngineErr(pe), msg, err);
	}

	// 转 RGBA8888（与 Canvas ImageData 字节序一致），再深拷出纯缓冲
	const QImage rgba = ans.image.convertToFormat(QImage::Format_RGBA8888);
	if (rgba.isNull()) return fail(PDF_EDIT_ERR_OOM, QStringLiteral("图像格式转换失败"), err);
	const int stride = rgba.bytesPerLine();
	const int bytes = stride * rgba.height();
	unsigned char *buf = static_cast<unsigned char *>(std::malloc(static_cast<size_t>(bytes)));
	if (!buf) return fail(PDF_EDIT_ERR_OOM, QStringLiteral("内存不足"), err);
	std::memcpy(buf, rgba.constBits(), static_cast<size_t>(bytes));
	*outData = buf;
	*outStride = stride;
	*outW = rgba.width();
	*outH = rgba.height();
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

bool PdfViewSession::openPath(const QString &path, const QString &password, int engine, QString &err)
{
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	PdfOpenOptions opts;
	opts.password = password;
	opts.engine = static_cast<PdfEngineId>(normalizeEngine(engine));

	PdfError pe;
	std::unique_ptr<IPdfDocument> doc = PdfEngineFactory::open(path, opts, pe);
	if (!doc) {
		const QString msg = pe.message.isEmpty() ? QStringLiteral("无法打开PDF") : pe.message;
		return fail(mapEngineErr(pe), msg, err);
	}

	m_doc = std::move(doc);
	m_path = path;
	m_password = password;
	m_engineName = m_doc->info().engineName;
	if (m_engineName.isEmpty()) m_engineName = QString::fromLatin1(PdfEngineFactory::engineName(m_doc->info().engine));
	err.clear();
	return true;
}

// private
bool PdfViewSession::fail(int code, const QString &msg, QString &err)
{
	m_lastCode = code;
	m_lastMsg = msg;
	err = msg;
	return false;
}

} // namespace scpdf