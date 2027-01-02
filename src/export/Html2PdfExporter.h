#ifndef HTML2_PDF_EXPORTER_H
#define HTML2_PDF_EXPORTER_H

#include <QObject>
#include <QString>
#include <QStringList>
#include "scChatPdfApi.h"

// HTML 导出附加选项（非 ABI；C API 见 PdfModule_ExportHtmlToPdfEx / PdfExportOptions）
struct HtmlExportOptions
{
	QString wkPath;                 // 显式指定 wkhtmltopdf 路径（空 = 自动：环境变量 > ini > 应用目录/PATH）
	int timeoutMs = 0;              // 0 = 自动（3000 + jsDelayMs + 7000）；>= 1000 生效；其余非法
	int dpi = 0;                    // 0 = 不传；1~4800 -> --dpi
	double zoom = 0.0;              // 0 = 不传；(0, 10] -> --zoom
	bool disableSmartShrinking = false; // true -> --disable-smart-shrinking
	QString extraArgs;              // 追加参数（QProcess::splitCommand 解析，放在标准参数之后、输入/输出路径之前）
};

class Html2PdfExporter : public QObject
{
	Q_OBJECT
public:
	explicit Html2PdfExporter(QObject *parent = nullptr);
	~Html2PdfExporter() override;

	// 探测顺序：explicitPath（非空时找不到即失败，不回退）> 环境变量 SCPDF_WKHTMLTOPDF
	//         > scChatPdf.ini [HtmlExport] wkPath > 应用目录/wkhtmltopdf(.exe)
	//         > 应用目录下 bin / tools / wkhtmltopdf/bin > PATH
	// 返回空表示未找到；searched/source 用于错误诊断与日志。
	static QString resolveWkBinary(const QString &explicitPath = QString(),
								   QStringList *searched = nullptr,
								   QString *source = nullptr,
								   QString *configured = nullptr);

	bool exportHtmlToPdf(const QString &html, const QString &outPath,
						 const PdfExportConf &conf, QString &errorMsg);
	// 附加选项重载（C API PdfModule_ExportHtmlToPdfEx 使用）
	bool exportHtmlToPdf(const QString &html, const QString &outPath,
						 const PdfExportConf &conf, const HtmlExportOptions &opts,
						 QString &errorMsg);
};

#endif // HTML2_PDF_EXPORTER_H
