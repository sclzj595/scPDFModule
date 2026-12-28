#ifndef PDF_RENDER_SERVICE_H
#define PDF_RENDER_SERVICE_H

#include <QObject>
#include <QThread>
#include <QImage>
#include <QSize>
#include <QString>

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
	void requestPage(int page, const QSize &targetSize, bool annotations = true);
    void cancel();
    void close();
	void setCacheBytes(qint64 bytes);

signals:
	void documentOpened(int pageCount, const QString &engineName);
    void openFailed(int code, const QString &message);
    void pageReady(int page, const QImage &image);
    void pageFailed(int page, int code, const QString &message);

private slots:
    void onDocumentOpened(int pageCount, const QString &engineName);
    void onOpenFailed(int code, const QString &message);
    void onPageReady(quint64 reqId, int page, const QImage &image);
    void onPageFailed(quint64 reqId, int code, const QString &message);

private:
    QThread m_thread;
    PdfRenderWorker *m_worker = nullptr;
    PdfPageCache m_cache;
    quint64 m_nextReqId = 0;
    quint64 m_latestReqId = 0;
    int m_pendingPage = -1;
    QSize m_pendingSize;
    bool m_pendingAnnotations = true;

};

} // namespace scpdf


#endif // PDF_RENDER_SERVICE_H