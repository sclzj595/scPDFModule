#include "PdfRenderWorker.h"
#include "PdfEngineFactory.h"

#include <QMutexLocker>

namespace scpdf {

PdfRenderWorker::PdfRenderWorker(QObject *parent) : QObject(parent)
{
}

PdfRenderWorker::~PdfRenderWorker() = default;

void PdfRenderWorker::requestCancel()
{
	m_cancelRequested.store(true, std::memory_order_release);
	// IPdfDocument::requestCancel 声明为任意线程可调用；锁只保护 m_doc 指针不在并发 reset 时悬空
	QMutexLocker locker(&m_docMutex);
	if (m_doc) m_doc->requestCancel();
}

void PdfRenderWorker::markLatestRequest(quint64 reqId)
{
	m_latestReqId.store(reqId, std::memory_order_release);
}

void PdfRenderWorker::openDocument(quint64 openGen, const QString &path, int engineId, const QString &password)
{
	openInternal(openGen, path, nullptr, engineId, password);
}

void PdfRenderWorker::openDocumentFromMemory(quint64 openGen, const QByteArray &data, int engineId,
											 const QString &password)
{
	openInternal(openGen, QString(), &data, engineId, password);
}

void PdfRenderWorker::openInternal(quint64 openGen, const QString &path, const QByteArray *memData,
								   int engineId, const QString &password)
{
	// 有残留就先关一下  重开
	closeDocument();
	m_cancelRequested.store(false, std::memory_order_release);

	PdfOpenOptions opt;
	opt.engine = static_cast<PdfEngineId>(engineId);
	opt.password = password;

	PdfError err;
	std::unique_ptr<IPdfDocument> doc = memData
		? PdfEngineFactory::openFromMemory(*memData, opt, err)
		: PdfEngineFactory::open(path, opt, err);
	if (!doc) {
		// 发一下singal
		emit openFailed(openGen, static_cast<int>(err.code), err.message);
		return;
	}
	int pageCount = 0;
	QString engineName;
	{
		QMutexLocker locker(&m_docMutex);
		m_doc = std::move(doc);
		pageCount = m_doc->pageCount();
		engineName = m_doc->info().engineName;
	}
	emit documentOpened(openGen, pageCount, engineName);
}

void PdfRenderWorker::requestPage(quint64 reqId, int page, QSize targetSize, bool annotations)
{
	// 已被更新的请求取代（或已被 cancel）：直接回取消，不浪费一次整页渲染
	if (reqId != m_latestReqId.load(std::memory_order_acquire)) {
		emit pageFailed(reqId, static_cast<int>(PdfErrorCode::Cancelled), QStringLiteral("已取消"));
		return;
	}

	IPdfDocument *doc = nullptr;
	{
		QMutexLocker locker(&m_docMutex);
		doc = m_doc.get();
	}
	if (!doc) {
		emit pageFailed(reqId, static_cast<int>(PdfErrorCode::NotOpen), QStringLiteral("文档未打开"));
		return;
	}
	m_cancelRequested.store(false, std::memory_order_release);
	doc->resetCancel();

	PdfRenderSpec spec;
	spec.page = page;
	spec.targetSize = targetSize;
	spec.annotations = annotations;
	spec.antialias = true;
	spec.onProgress = [this, reqId](int, int) {
		if (m_cancelRequested.load(std::memory_order_acquire)) return false;
		return reqId == m_latestReqId.load(std::memory_order_acquire);
	};

	PdfRenderResult out;
	PdfError err;
	if (!doc->render(spec, out, err)) {
		if (out.cancelled || err.code == PdfErrorCode::Cancelled) {
			emit pageFailed(reqId, static_cast<int>(PdfErrorCode::Cancelled), QStringLiteral("已取消"));
			return;
		}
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
	QMutexLocker locker(&m_docMutex);
	if (m_doc) {
		m_doc->requestCancel();
		m_doc.reset();   // 必须和 open 在同一线程析构
	}
	locker.unlock();
	m_cancelRequested.store(false, std::memory_order_release);
}

} // namespace scpdf
