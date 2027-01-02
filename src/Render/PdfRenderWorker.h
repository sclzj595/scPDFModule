#ifndef PDF_RENDER_WORKER_H
#define PDF_RENDER_WORKER_H

#include <QObject>
#include <QSize>
#include <QString>
#include <QImage>
#include <QByteArray>
#include <QMutex>
#include <atomic>
#include <memory>

#include "IPdfDocument.h"

namespace scpdf {
class PdfRenderWorker : public QObject
{
	Q_OBJECT
public:
	explicit PdfRenderWorker(QObject* parent = nullptr);
	~PdfRenderWorker() override;

	// Func 线程安全  打断当前render
	void requestCancel();
	// Func 线程安全  记录最新请求序号，旧请求出队后直接取消，不再渲染过期页
	void markLatestRequest(quint64 reqId);

public slots:
	void openDocument(quint64 openGen, const QString &path, int engineId, const QString &password);
	void openDocumentFromMemory(quint64 openGen, const QByteArray &data, int engineId, const QString &password);
	void requestPage(quint64 reqId, int page, QSize targetSize, bool annotations);
	void closeDocument();

signals:
	void documentOpened(quint64 openGen, int pageCount, const QString &engineName);
	void openFailed(quint64 openGen, int code, const QString &message);
	void pageReady(quint64 reqId, int page, const QImage &image);
	void pageFailed(quint64 reqId, int code, const QString &message);

private:
	void openInternal(quint64 openGen, const QString &path, const QByteArray *memData,
					  int engineId, const QString &password);

	// m_doc 只在工作线程创建/销毁；requestCancel 可在任意线程读取，需用互斥锁保护指针生命周期
	QMutex m_docMutex;
	std::unique_ptr<IPdfDocument> m_doc;
	std::atomic<bool> m_cancelRequested{false};
	std::atomic<quint64> m_latestReqId{0};

};

} // namespace scpdf

#endif // PDF_RENDER_WORKER_H
