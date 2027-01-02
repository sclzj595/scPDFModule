#ifndef PDF_RENDER_SERVICE_H
#define PDF_RENDER_SERVICE_H

#include <QObject>
#include <QThread>
#include <QImage>
#include <QSize>
#include <QString>
#include <QByteArray>

#include "IPdfDocument.h"
#include "PdfPageCache.h"

namespace scpdf {

class PdfRenderWorker;

class PdfRenderService : public QObject
{
	Q_OBJECT
public:
	explicit PdfRenderService(QObject* parent = nullptr);
	~PdfRenderService() override;

	void open(const QString &path, const PdfOpenOptions &options = PdfOpenOptions());
	// 内存流打开（预览 Memory / 编辑工作副本序列化重载用；只支持 MuPDF，由工厂决定）
	void openFromMemory(const QByteArray &data, const PdfOpenOptions &options = PdfOpenOptions());
	void requestPage(int page, const QSize &targetSize, bool annotations = true);
	void cancel();
	void close();
	// 失效单页缓存并放弃该页在途请求（脏页刷新/编辑后重渲染前调用）
	void invalidatePage(int page);
	void setCacheBytes(qint64 bytes);

signals:
	void documentOpened(int pageCount, const QString &engineName);
	void openFailed(int code, const QString &message);
	void pageReady(int page, const QImage &image);
	void pageFailed(int page, int code, const QString &message);

private slots:
	void onDocumentOpened(quint64 openGen, int pageCount, const QString &engineName);
	void onOpenFailed(quint64 openGen, int code, const QString &message);
	void onPageReady(quint64 reqId, int page, const QImage &image);
	void onPageFailed(quint64 reqId, int code, const QString &message);

private:
	void resetForNewDocument();

	QThread m_thread;
	PdfRenderWorker *m_worker = nullptr;
	PdfPageCache m_cache;
	quint64 m_nextReqId = 0;
	quint64 m_latestReqId = 0;
	quint64 m_nextOpenGen = 0;
	quint64 m_latestOpenGen = 0;
	int m_pendingPage = -1;
	QSize m_pendingSize;
	bool m_pendingAnnotations = true;

};

} // namespace scpdf


#endif // PDF_RENDER_SERVICE_H
