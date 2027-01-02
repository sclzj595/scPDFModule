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
	if (QFile::exists(curPath)) return curPath;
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
	// v3 M7 修复：等待时间必须覆盖 jsDelayMs（--javascript-delay），否则带 JS 延迟的页面必超时
	const int jsDelay = (conf.jsDelayMs > 0) ? conf.jsDelayMs : 0;
	const int timeoutMs = 3000 + jsDelay + 7000;   // 启动余量 3s + 延迟 + 渲染收尾 7s
	if (!process.waitForFinished(timeoutMs)) {
		// 失败/超时路径必须 kill 子进程，避免残留 wkhtmltopdf 与 QProcess 析构告警
		process.kill();
		process.waitForFinished(1000);
		errorMsg = "wkhtmltopdf timeout";
		return false;
	}
	if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
		errorMsg = "wkhtmltopdf error" + process.readAllStandardError();
		return false;
	}
	return true;
}
