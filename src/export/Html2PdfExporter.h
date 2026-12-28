#ifndef HTML2_PDF_EXPORTER_H
#define HTML2_PDF_EXPORTER_H

#include <QObject>
#include <QProcess>
#include <QTemporaryFile>
#include "scChatPdfApi.h"

class Html2PdfExporter : public QObject
{
	Q_OBJECT
private:
	QString findWkBinary();
	QTemporaryFile* m_tempHtml = nullptr;

public:
	explicit Html2PdfExporter(QObject *parent = nullptr);
	~Html2PdfExporter() override;

	bool exportHtmlToPdf(const QString& html, const QString& outPath, const PdfExportConf& conf, QString& errorMsg);

};

#endif // HTML2_PDF_EXPORTER_H