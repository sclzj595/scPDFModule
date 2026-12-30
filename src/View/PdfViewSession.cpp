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

bool PdfViewSession::getPageInfo(int page, PdfPageInfo &info, QString &err)
{
	return false;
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
	if (!outData || !outStride || !outW || !outH)  return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("输出参数为空"), err);

	*outData = nullptr;
	*outStride = 0;
	*outW = 0;
	*outH = 0;

	if (!m_doc)  return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("视图未打开"), err);
	if (page < 0 || page >= m_doc->pageCount())  return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1").arg(page),  err);
	// 上限与引擎层 PdfRenderLimits 对齐（单边 kPdfRenderMaxSide / 总像素 kPdfRenderMaxPixels）
	if (widthPx <= 0 || heightPx <= 0 || widthPx > kPdfRenderMaxSide || heightPx > kPdfRenderMaxSide || static_cast<qint64>(widthPx) * heightPx > kPdfRenderMaxPixels)
        return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("渲染尺寸非法: %1 × %2 px").arg(widthPx).arg(heightPx), err);

	PdfRenderSpec spec;
    spec.page = page;
    spec.targetSize = QSize(widthPx, heightPx);
    spec.annotations = (flags & 1) != 0;       // bit0=含注释
    spec.antialias = (flags & 2) != 0;         // bit1=抗锯齿
    PdfRenderResult result;

	return false;
}

bool PdfViewSession::openPath(const QString &path, const QString &password, int engine, QString &err)
{
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	PdfOpenOptions opts;
	opts.password = password;
	opts.engine = static_cast<PdfEngineId>(normalizeEngine(engine));

	PdfError pe;
    std::unique_ptr<IPdfDocument> doc = PdfEngineFactory::open(path, opt, pe);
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