#include "Html2PdfExporter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTextStream>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringConverter>
#else
#include <QTextCodec>
#endif

Html2PdfExporter::Html2PdfExporter(QObject *parent) : QObject(parent)
{
}

Html2PdfExporter::~Html2PdfExporter()
{
	if (m_tempHtml) {
		m_tempHtml->close();
		delete m_tempHtml;
	}
}

QString Html2PdfExporter::findWkBinary()
{
#ifdef _WIN32
	QString binName = "wkhtmltopdf.exe";
#else
	QString binName = "wkhtmltopdf";
#endif
	QString curPath = QCoreApplication::applicationDirPath() + "/" + binName;
	if (QFile::exists(curPath)) {
		return curPath;
	}
	return binName;	// 系统path
}

bool Html2PdfExporter::exportHtmlToPdf(const QString &html, const QString &outPath, const PdfExportConf &conf, QString &errorMsg)
{
	m_tempHtml = new QTemporaryFile(QDir::tempPath() + "/PdfMoudle_XXXXXX.html");	// 转html
	if (!m_tempHtml->open()) {
		errorMsg = "create temp html failed";
		return false;
	}
	// 字节流
	QTextStream ts(m_tempHtml);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	ts.setEncoding(QStringConverter::Utf8);
#else
	ts.setCodec("UTF-8");
#endif
	ts << html;
	m_tempHtml->flush();

	QString wkBin = findWkBinary();
	QStringList args;
	args << "--page-size" << QString("%1mmx%2mm").arg(conf.pageSizeW).arg(conf.pageSizeH);
    args << "--margin-top" << QString::number(conf.marginTopMm);
    args << "--margin-bottom" << QString::number(conf.marginBottomMm);
    args << "--margin-left" << QString::number(conf.marginLeftMm);
    args << "--margin-right" << QString::number(conf.marginRightMm);
    if(conf.landscape) args << "--orientation" << "Landscape";
    args << "--javascript-delay" << QString::number(conf.jsDelayMs);
    args << m_tempHtml->fileName();
    args << outPath;

	QProcess process;
	process.start(wkBin, args);
	if (!process.waitForStarted(3000)) {
		errorMsg = "wkhtmltopdf start failed: " + process.errorString();
		return false;
	}
	if (!process.waitForFinished(3000)) {
		errorMsg = "wkhtmltopdf timeout";
		return false;
	}
	if (process.exitCode() != 0) {
		errorMsg = "wkhtmltopdf error" + process.readAllStandardError();
		return false;
	}
	return true;
}
