#include "PdfRenderWorker.h"
#include "PdfEngineFactory.h"

namespace scpdf {

PdfRenderWorker::PdfRenderWorker(QObject *parent) : QObject(parent)
{
}

PdfRenderWorker::~PdfRenderWorker() = default;

void PdfRenderWorker::requestCancel()
{
	m_cancelRequested.store(true, std::memory_order_release);
	if (m_doc) m_doc->requestCancel();	// 任意线程调用
}
void PdfRenderWorker::openDocument(const QString &path, int engineId, const QString &password)
{
	// 有残留就先关一下  重开
	closeDocument();
	m_cancelRequested.store(false, std::memory_order_release);

	PdfOpenOptions opt;
	opt.engine = static_cast<PdfEngineId>(engineId);
    opt.password = password;

    PdfError err;
    m_doc = PdfEngineFactory::open(path, opt, err);
	if (!m_doc) {
		// 发一下singal
		emit openFailed(static_cast<int>(err.code), err.message);
		return;
	}
	emit documentOpened(m_doc->pageCount(), m_doc->info().engineName);
}

void PdfRenderWorker::requestPage(quint64 reqId, int page, QSize targetSize, bool annotations)
{
	if (!m_doc) {
		emit pageFailed(reqId, static_cast<int>(PdfErrorCode::NotOpen), QStringLiteral("文档未打开"));
		return;
	}
	m_cancelRequested.store(false, std::memory_order_release);
    m_doc->resetCancel();

    PdfRenderSpec spec;
    spec.page = page;
    spec.targetSize = targetSize;
    spec.annotations = annotations;
    spec.antialias = true;
    spec.onProgress = [this](int, int) {
        return !m_cancelRequested.load(std::memory_order_acquire);
    };

    PdfRenderResult out;
    PdfError err;
    if (!m_doc->render(spec, out, err)) {
        emit pageFailed(reqId, static_cast<int>(err.code), err.message);
        return;
    }
    if (out.cancelled) {
        emit pageFailed(reqId, static_cast<int>(PdfErrorCode::Cancelled), QStringLiteral("已取消"));
        return;
    }
    emit pageReady(reqId, page, out.image);
}

void PdfRenderWorker::closeDocument()
{
	if (m_doc) {
        m_doc->requestCancel();
        m_doc.reset();   // 必须和 open 在同一线程析构
    }
    m_cancelRequested.store(false, std::memory_order_release);
}

} // namespace scpdf