#ifndef PDF_RENDER_WORKER_H
#define PDF_RENDER_WORKER_H

#include <QObject>
#include <QSize>
#include <QString>
#include <QImage>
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

public slots: 
	void openDocument(const QString &path, int engineId, const QString &password);
    void requestPage(quint64 reqId, int page, QSize targetSize, bool annotations);
    void closeDocument();

signals:
    void documentOpened(int pageCount, const QString &engineName);
    void openFailed(int code, const QString &message);
    void pageReady(quint64 reqId, int page, const QImage &image);
    void pageFailed(quint64 reqId, int code, const QString &message);

private:
    std::unique_ptr<IPdfDocument> m_doc;
    std::atomic<bool> m_cancelRequested{false};

};

} // namespace scpdf

#endif // PDF_RENDER_WORKER_H