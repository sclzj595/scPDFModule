#include "PdfRenderService.h"
#include "PdfRenderWorker.h"

#include <QMetaObject>

namespace scpdf {

PdfRenderService::PdfRenderService(QObject *parent) : QObject(parent)
{
	m_worker = new PdfRenderWorker();
	m_worker->moveToThread(&m_thread);	// 工作线程独立

	connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
	connect(m_worker, &PdfRenderWorker::documentOpened, this, &PdfRenderService::onDocumentOpened);
	connect(m_worker, &PdfRenderWorker::openFailed, this, &PdfRenderService::onOpenFailed);
	connect(m_worker, &PdfRenderWorker::pageReady, this, &PdfRenderService::onPageReady);
	connect(m_worker, &PdfRenderWorker::pageFailed, this, &PdfRenderService::onPageFailed);

	m_thread.start();
}

PdfRenderService::~PdfRenderService()
{
	cancel();
	if (m_worker && m_thread.isRunning()) {
		QMetaObject::invokeMethod(m_worker, "closeDocument", Qt::BlockingQueuedConnection);
	}
	m_thread.quit();
	m_thread.wait();
}

void PdfRenderService::resetForNewDocument()
{
	m_cache.clear();
	m_latestReqId = 0;
	m_pendingPage = -1;
	if (m_worker) {
		// 让旧文档的在途请求/排队请求全部失效，再切文档
		m_worker->markLatestRequest(0);
		m_worker->requestCancel();
	}
}

void PdfRenderService::open(const QString &path, const PdfOpenOptions &options)
{
	resetForNewDocument();
	const quint64 gen = ++m_nextOpenGen;
	m_latestOpenGen = gen;
	if (!m_worker) return;

	QMetaObject::invokeMethod(m_worker, "openDocument", Qt::QueuedConnection,
		Q_ARG(quint64, gen),
		Q_ARG(QString, path),
		Q_ARG(int, static_cast<int>(options.engine)),
		Q_ARG(QString, options.password));
}

void PdfRenderService::openFromMemory(const QByteArray &data, const PdfOpenOptions &options)
{
	resetForNewDocument();
	const quint64 gen = ++m_nextOpenGen;
	m_latestOpenGen = gen;
	if (!m_worker) return;

	QMetaObject::invokeMethod(m_worker, "openDocumentFromMemory", Qt::QueuedConnection,
		Q_ARG(quint64, gen),
		Q_ARG(QByteArray, data),
		Q_ARG(int, static_cast<int>(options.engine)),
		Q_ARG(QString, options.password));
}

void PdfRenderService::requestPage(int page, const QSize &targetSize, bool annotations)
{
	if (!m_worker || page < 0 || targetSize.isEmpty()) return;

	PdfPageCacheKey key{page, targetSize, annotations};
	const QImage cached = m_cache.find(key);
	if (!cached.isNull()) {
		m_latestReqId = ++m_nextReqId;
		m_pendingPage = -1;
		m_worker->markLatestRequest(0);
		m_worker->requestCancel();
		emit pageReady(page, cached);
		return;
	}

	const quint64 reqId = ++m_nextReqId;
	m_latestReqId = reqId;
	m_pendingPage = page;
	m_pendingSize = targetSize;
	m_pendingAnnotations = annotations;

	// 先打断旧请求，再登记新序号：若反过来，工作线程可能在两步之间开始新页并 resetCancel，
	// 随后主线程的 requestCancel 又把取消标志置回 true，新页会被误判取消。
	m_worker->requestCancel();
	m_worker->markLatestRequest(reqId);

	QMetaObject::invokeMethod(m_worker, "requestPage", Qt::QueuedConnection,
		Q_ARG(quint64, reqId),
		Q_ARG(int, page),
		Q_ARG(QSize, targetSize),
		Q_ARG(bool, annotations));
}

void PdfRenderService::cancel()
{
	if (m_worker) {
		m_worker->markLatestRequest(0);
		m_worker->requestCancel();
	}
	++m_latestReqId;
	m_pendingPage = -1;
}

void PdfRenderService::close()
{
	cancel();
	if (m_worker) QMetaObject::invokeMethod(m_worker, "closeDocument", Qt::QueuedConnection);
	m_cache.clear();
}

void PdfRenderService::invalidatePage(int page)
{
	m_cache.removePage(page);
	if (m_pendingPage == page) cancel();
}

void PdfRenderService::setCacheBytes(qint64 bytes)
{
	m_cache = PdfPageCache(bytes);
}

void PdfRenderService::onDocumentOpened(quint64 openGen, int pageCount, const QString &engineName)
{
	if (openGen != m_latestOpenGen) return;   // 旧文档迟到的打开结果
	emit documentOpened(pageCount, engineName);
}

void PdfRenderService::onOpenFailed(quint64 openGen, int code, const QString &message)
{
	if (openGen != m_latestOpenGen) return;
	m_pendingPage = -1;
	emit openFailed(code, message);
}

void PdfRenderService::onPageReady(quint64 reqId, int page, const QImage &image)
{
	// 只处理最新请求的页面
	if (reqId != m_latestReqId) return;

	PdfPageCacheKey key{page, m_pendingSize, m_pendingAnnotations};
	m_cache.insert(key, image);

	m_pendingPage = -1;
	emit pageReady(page, image);
}

void PdfRenderService::onPageFailed(quint64 reqId, int code, const QString &message)
{
	// 只处理最新请求的页面
	if (reqId != m_latestReqId) return;

	const int page = m_pendingPage;
	m_pendingPage = -1;
	emit pageFailed(page, code, message);
}

} // namespace scpdf
