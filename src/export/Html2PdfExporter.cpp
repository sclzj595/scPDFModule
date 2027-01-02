#include "Html2PdfExporter.h"
#include "LoggerAdapter.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QUuid>

#include <algorithm>
#include <cmath>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringConverter>
#else
#include <QTextCodec>
#endif

namespace {

QString wkBinName()
{
#ifdef _WIN32
	return QStringLiteral("wkhtmltopdf.exe");
#else
	return QStringLiteral("wkhtmltopdf");
#endif
}

QString wkInstallHint()
{
	return QStringLiteral("请安装 wkhtmltopdf（https://wkhtmltopdf.org/downloads.html），"
						  "将可执行文件放到程序目录，或在 scChatPdf.ini 的 [HtmlExport] wkPath= 指定，"
						  "或设置环境变量 SCPDF_WKHTMLTOPDF");
}

void logInfo(const QString &msg)
{
#if defined(SCPDF_ENABLE_LOGGER) && SCPDF_ENABLE_LOGGER
	SCPDF_LOGI("html", msg);
#else
	Q_UNUSED(msg);
#endif
}

void logWarn(const QString &msg)
{
#if defined(SCPDF_ENABLE_LOGGER) && SCPDF_ENABLE_LOGGER
	SCPDF_LOGW("html", msg);
#else
	Q_UNUSED(msg);
#endif
}

// 错误消息里的外部文本（stderr / 路径）做单行化与截断，避免占满 512 字节错误缓冲
QString compactText(const QString &s, int maxChars = 240)
{
	QString t = s;
	t.replace(QLatin1Char('\r'), QLatin1Char(' '));
	t.replace(QLatin1Char('\n'), QLatin1Char(' '));
	t = t.simplified();
	if (t.size() > maxChars) t = t.left(maxChars) + QStringLiteral("...");
	return t;
}

// scChatPdf.ini [HtmlExport] 配置（可经环境变量 SCPDF_CONFIG_INI 指向其它 ini，便于测试/多实例）
struct IniHtmlConfig
{
	QString path;                   // 实际读取的 ini 路径（空=未找到）
	QString wkPath;
	int timeoutMs = 0;
	int dpi = 0;
	double zoom = 0.0;
	int disableSmartShrinking = 0;
	QString extraArgs;
};

IniHtmlConfig readIniConfig()
{
	IniHtmlConfig cfg;
	QString iniPath = qEnvironmentVariable("SCPDF_CONFIG_INI").trimmed();
	if (iniPath.isEmpty()) {
		if (!QCoreApplication::instance()) return cfg;
		iniPath = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("scChatPdf.ini"));
	}
	QFile f(iniPath);
	if (!f.exists() || !f.open(QIODevice::ReadOnly)) return cfg;
	cfg.path = iniPath;

	// 手写解析 [HtmlExport] 段：不经过 QSettings 的转义规则，Windows 路径可直接写单反斜杠
	QByteArray raw = f.readAll();
	if (raw.startsWith("\xEF\xBB\xBF")) raw.remove(0, 3);
	QString text = QString::fromUtf8(raw);
	if (text.contains(QChar::ReplacementCharacter)) text = QString::fromLocal8Bit(raw);

	auto stripValue = [](const QString &in, bool allowUnescape) -> QString {
		QString v = in.trimmed();
		if (v.size() >= 2 && v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"'))) {
			const QString inner = v.mid(1, v.size() - 2);
			if (allowUnescape) {
				QString un = inner;
				un.replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
				v = un;
			} else if (!inner.contains(QLatin1Char('"'))) {
				v = inner;
			}
		}
		return v.trimmed();
	};

	bool inSection = false;
	const QStringList lines = text.split(QLatin1Char('\n'));
	for (const QString &rawLine : lines) {
		const QString line = rawLine.trimmed();
		if (line.isEmpty() || line.startsWith(QLatin1Char(';')) || line.startsWith(QLatin1Char('#')))
			continue;
		if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
			inSection = (line.mid(1, line.size() - 2).trimmed().compare(QStringLiteral("HtmlExport"), Qt::CaseInsensitive) == 0);
			continue;
		}
		if (!inSection) continue;
		const int eq = line.indexOf(QLatin1Char('='));
		if (eq <= 0) continue;
		const QString key = line.left(eq).trimmed().toLower();
		const QString val = line.mid(eq + 1);
		if (key == QLatin1String("wkpath")) {
			cfg.wkPath = stripValue(val, true);
		} else if (key == QLatin1String("timeoutms")) {
			bool ok = false;
			const int n = stripValue(val, false).toInt(&ok);
			if (ok) cfg.timeoutMs = n;
		} else if (key == QLatin1String("dpi")) {
			bool ok = false;
			const int n = stripValue(val, false).toInt(&ok);
			if (ok) cfg.dpi = n;
		} else if (key == QLatin1String("zoom")) {
			bool ok = false;
			const double n = stripValue(val, false).toDouble(&ok);
			if (ok) cfg.zoom = n;
		} else if (key == QLatin1String("disablesmartshrinking")) {
			const QString b = stripValue(val, false).toLower();
			cfg.disableSmartShrinking = (b == QLatin1String("1") || b == QLatin1String("true")
										 || b == QLatin1String("yes") || b == QLatin1String("on")) ? 1 : 0;
		} else if (key == QLatin1String("extraargs")) {
			cfg.extraArgs = stripValue(val, false);
		}
	}
	// 非法数值一律按未配置处理（不阻断导出）
	if (cfg.timeoutMs < 1000) cfg.timeoutMs = 0;
	if (cfg.dpi < 0 || cfg.dpi > 4800) cfg.dpi = 0;
	if (!std::isfinite(cfg.zoom) || cfg.zoom < 0.0 || cfg.zoom > 10.0) cfg.zoom = 0.0;
	return cfg;
}

bool looksLikePath(const QString &v)
{
	return v.contains(QLatin1Char('/')) || v.contains(QLatin1Char('\\')) || QDir::isAbsolutePath(v);
}

// 判断候选文件是否可执行（Windows 校验扩展名/存在性，类 Unix 校验可执行位）
bool isExecutableFile(const QString &path)
{
	QFileInfo fi(path);
	if (!fi.exists() || !fi.isFile()) return false;
#ifdef Q_OS_WIN
	return fi.suffix().compare(QLatin1String("exe"), Qt::CaseInsensitive) == 0
		   || fi.suffix().compare(QLatin1String("com"), Qt::CaseInsensitive) == 0
		   || fi.suffix().compare(QLatin1String("bat"), Qt::CaseInsensitive) == 0
		   || fi.suffix().compare(QLatin1String("cmd"), Qt::CaseInsensitive) == 0;
#else
	return fi.isExecutable();
#endif
}

QString resolveConfigured(const QString &raw, const QString &sourceLabel, QStringList *searched,
						  QString *source, QString *configured)
{
	const QString v = raw.trimmed();
	if (v.isEmpty()) return QString();
	if (looksLikePath(v)) {
		const QString abs = QDir::cleanPath(QDir(v).absolutePath());
		if (searched) searched->append(abs);
		if (isExecutableFile(abs)) {
			if (source) *source = sourceLabel;
			return abs;
		}
	} else {
		// 裸文件名：先看程序目录（及标准子目录），再查 PATH
		const QString appDir = QCoreApplication::instance() ? QCoreApplication::applicationDirPath() : QString();
		if (!appDir.isEmpty()) {
			const QStringList rel = {QString(), QStringLiteral("bin"), QStringLiteral("tools"),
									 QStringLiteral("wkhtmltopdf/bin")};
			for (const QString &r : rel) {
				const QString p = QDir::cleanPath(r.isEmpty() ? QDir(appDir).filePath(v)
															 : QDir(appDir).filePath(r + QLatin1Char('/') + v));
				if (searched) searched->append(p);
				if (isExecutableFile(p)) {
					if (source) *source = sourceLabel;
					return p;
				}
			}
		}
		const QString onPath = QStandardPaths::findExecutable(v);
		if (!onPath.isEmpty()) {
			if (source) *source = sourceLabel;
			return onPath;
		}
		if (searched) searched->append(v + QStringLiteral(" (PATH)"));
	}
	if (configured) *configured = v;
	if (source) *source = sourceLabel;
	return QString();
}

} // namespace

Html2PdfExporter::Html2PdfExporter(QObject *parent) : QObject(parent)
{
}

Html2PdfExporter::~Html2PdfExporter() = default;

QString Html2PdfExporter::resolveWkBinary(const QString &explicitPath, QStringList *searched,
										 QString *source, QString *configured)
{
	if (searched) searched->clear();
	if (source) source->clear();
	if (configured) configured->clear();

	// 1) 显式参数 > 2) 环境变量 > 3) scChatPdf.ini [HtmlExport] wkPath
	if (!explicitPath.trimmed().isEmpty()) {
		QString hit = resolveConfigured(explicitPath, QStringLiteral("显式指定"), searched, source, configured);
		if (!hit.isEmpty()) return hit;
		if (configured && !configured->isEmpty()) return QString();   // 显式配置错误不静默回退
	}
	const QString envPath = qEnvironmentVariable("SCPDF_WKHTMLTOPDF").trimmed();
	if (!envPath.isEmpty()) {
		QString hit = resolveConfigured(envPath, QStringLiteral("环境变量 SCPDF_WKHTMLTOPDF"), searched, source, configured);
		if (!hit.isEmpty()) return hit;
		if (configured && !configured->isEmpty()) return QString();
	}
	const IniHtmlConfig ini = readIniConfig();
	if (!ini.wkPath.isEmpty()) {
		QString hit = resolveConfigured(ini.wkPath, QStringLiteral("scChatPdf.ini [HtmlExport] wkPath"),
										searched, source, configured);
		if (!hit.isEmpty()) return hit;
		if (configured && !configured->isEmpty()) return QString();
	}

	// 4) 标准探测：应用目录及其子目录 -> PATH
	const QString binName = wkBinName();
	const QString appDir = QCoreApplication::instance() ? QCoreApplication::applicationDirPath() : QString();
	if (!appDir.isEmpty()) {
		const QStringList candidates = {
			QDir(appDir).filePath(binName),
			QDir(appDir).filePath(QStringLiteral("bin/") + binName),
			QDir(appDir).filePath(QStringLiteral("tools/") + binName),
			QDir(appDir).filePath(QStringLiteral("wkhtmltopdf/bin/") + binName),
		};
		for (const QString &c : candidates) {
			const QString p = QDir::cleanPath(c);
			if (searched) searched->append(p);
			if (isExecutableFile(p)) {
				if (source) *source = QStringLiteral("程序目录");
				return p;
			}
		}
	}
	const QString onPath = QStandardPaths::findExecutable(binName);
	if (!onPath.isEmpty()) {
		if (source) *source = QStringLiteral("PATH");
		return onPath;
	}
	if (searched) searched->append(binName + QStringLiteral(" (PATH)"));
	return QString();
}

bool Html2PdfExporter::exportHtmlToPdf(const QString &html, const QString &outPath,
									   const PdfExportConf &conf, QString &errorMsg)
{
	return exportHtmlToPdf(html, outPath, conf, HtmlExportOptions(), errorMsg);
}

bool Html2PdfExporter::exportHtmlToPdf(const QString &html, const QString &outPath,
									   const PdfExportConf &conf, const HtmlExportOptions &opts,
									   QString &errorMsg)
{
	errorMsg.clear();

	auto fail = [&errorMsg](const QString &msg) {
		errorMsg = msg;
		logWarn(msg);
		return false;
	};

	// ---------------- 参数校验 ----------------
	if (outPath.trimmed().isEmpty()) return fail(QStringLiteral("输出路径为空"));
	if (conf.pageSizeW <= 0 || conf.pageSizeH <= 0) {
		return fail(QStringLiteral("页面尺寸非法（pageSizeW=%1, pageSizeH=%2，必须 > 0）")
						.arg(conf.pageSizeW).arg(conf.pageSizeH));
	}
	if (opts.timeoutMs < 0 || (opts.timeoutMs > 0 && opts.timeoutMs < 1000)) {
		return fail(QStringLiteral("timeoutMs 非法（%1）：需为 0（自动）或 >= 1000").arg(opts.timeoutMs));
	}
	if (opts.dpi < 0 || opts.dpi > 4800) {
		return fail(QStringLiteral("dpi 非法（%1）：需为 0（默认）或 1~4800").arg(opts.dpi));
	}
	if (!std::isfinite(opts.zoom) || opts.zoom < 0.0 || opts.zoom > 10.0) {
		return fail(QStringLiteral("zoom 非法（%1）：需为 0（默认）或 (0, 10]").arg(opts.zoom));
	}

	// ---------------- 合并配置（显式参数 > ini；ini 非法值已在读取时忽略） ----------------
	const IniHtmlConfig ini = readIniConfig();
	const int timeoutMs = (opts.timeoutMs > 0) ? opts.timeoutMs : ini.timeoutMs;
	const int dpi = (opts.dpi > 0) ? opts.dpi : ini.dpi;
	const double zoom = (opts.zoom > 0.0) ? opts.zoom : ini.zoom;
	const bool disableSmart = opts.disableSmartShrinking || (ini.disableSmartShrinking != 0);
	QString extraArgs = opts.extraArgs.trimmed();
	if (extraArgs.isEmpty()) extraArgs = ini.extraArgs;

	// ---------------- 探测 wkhtmltopdf ----------------
	QStringList searched;
	QString source;
	QString configured;
	const QString wkBin = resolveWkBinary(opts.wkPath, &searched, &source, &configured);
	if (wkBin.isEmpty()) {
		QString msg = QStringLiteral("wkhtmltopdf 未找到");
		if (!configured.isEmpty()) {
			msg += QStringLiteral("：配置的路径无效（%1，来源：%2）").arg(configured, source.isEmpty() ? QStringLiteral("配置") : source);
		} else {
			msg += QStringLiteral("（已搜索：%1）").arg(searched.join(QStringLiteral("、")));
		}
		msg += QStringLiteral("。") + wkInstallHint();
		return fail(msg);
	}
	logInfo(QStringLiteral("resolve bin=%1 source=%2").arg(wkBin, source.isEmpty() ? QStringLiteral("unknown") : source));

	// ---------------- 临时目录（每次调用独立，结束即清） ----------------
	QTemporaryDir tempDir(QDir::tempPath() + QStringLiteral("/scpdf_html_XXXXXX"));
	if (!tempDir.isValid()) {
		return fail(QStringLiteral("创建临时目录失败：%1").arg(tempDir.errorString()));
	}
	const QString htmlPath = tempDir.filePath(QStringLiteral("page.html"));
	{
		QFile f(htmlPath);
		if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			return fail(QStringLiteral("写入临时 HTML 失败（%1）：%2").arg(htmlPath, f.errorString()));
		}
		QTextStream ts(&f);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
		ts.setEncoding(QStringConverter::Utf8);
#else
		ts.setCodec("UTF-8");
#endif
		ts << html;
		ts.flush();
		if (f.error() != QFileDevice::NoError) {
			return fail(QStringLiteral("写入临时 HTML 失败（%1）：%2").arg(htmlPath, f.errorString()));
		}
	}

	// ---------------- 输出校验与临时输出文件 ----------------
	const QFileInfo outInfo(outPath);
	if (outInfo.fileName().isEmpty()) return fail(QStringLiteral("输出路径非法：%1").arg(outPath));
	const QDir outDir(outInfo.absolutePath());
	if (!outDir.exists()) {
		return fail(QStringLiteral("输出目录不存在：%1").arg(outInfo.absolutePath()));
	}
	const QString tmpOut = outDir.filePath(QStringLiteral(".%1.scpdf-tmp-%2.pdf")
											   .arg(outInfo.fileName(),
													QUuid::createUuid().toString(QUuid::WithoutBraces)));
	auto discardTmpOut = [&tmpOut]() {
		if (QFileInfo::exists(tmpOut)) QFile::remove(tmpOut);
	};

	// ---------------- 组装参数 ----------------
	const int jsDelay = std::max(0, std::min(conf.jsDelayMs, 600000));
	QStringList args;
	args << QStringLiteral("--page-size")
		 << QStringLiteral("%1mmx%2mm").arg(conf.pageSizeW).arg(conf.pageSizeH);
	args << QStringLiteral("--margin-top") << QString::number(std::max(0, conf.marginTopMm));
	args << QStringLiteral("--margin-bottom") << QString::number(std::max(0, conf.marginBottomMm));
	args << QStringLiteral("--margin-left") << QString::number(std::max(0, conf.marginLeftMm));
	args << QStringLiteral("--margin-right") << QString::number(std::max(0, conf.marginRightMm));
	if (conf.landscape) args << QStringLiteral("--orientation") << QStringLiteral("Landscape");
	args << QStringLiteral("--javascript-delay") << QString::number(jsDelay);
	if (dpi > 0) args << QStringLiteral("--dpi") << QString::number(dpi);
	if (zoom > 0.0) args << QStringLiteral("--zoom") << QString::number(zoom, 'g', 10);
	if (disableSmart) args << QStringLiteral("--disable-smart-shrinking");
	if (!extraArgs.isEmpty()) {
		const QStringList extra = QProcess::splitCommand(extraArgs);
		for (const QString &a : extra) {
			if (!a.isEmpty()) args << a;
		}
	}
	args << htmlPath << tmpOut;

	// ---------------- 执行 ----------------
	const int autoTimeoutMs = 3000 + jsDelay + 7000;
	const int effectiveTimeoutMs = (timeoutMs > 0) ? timeoutMs : autoTimeoutMs;

	QProcess process;
	process.start(wkBin, args);
	if (!process.waitForStarted(3000)) {
		discardTmpOut();
		return fail(QStringLiteral("wkhtmltopdf 启动失败（%1）：%2").arg(wkBin, process.errorString()));
	}
	if (!process.waitForFinished(effectiveTimeoutMs)) {
		process.kill();
		process.waitForFinished(1000);
		discardTmpOut();
		return fail(QStringLiteral("wkhtmltopdf 渲染超时（等待 %1 ms，jsDelay=%2 ms，程序：%3）")
						.arg(effectiveTimeoutMs).arg(jsDelay).arg(wkBin));
	}
	if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
		const QString stderrText = compactText(QString::fromLocal8Bit(process.readAllStandardError()));
		discardTmpOut();
		return fail(QStringLiteral("wkhtmltopdf 执行失败（exitCode=%1，退出状态=%2，程序：%3）：%4")
						.arg(process.exitCode())
						.arg(process.exitStatus() == QProcess::NormalExit ? QStringLiteral("正常退出") : QStringLiteral("崩溃"))
						.arg(wkBin, stderrText.isEmpty() ? QStringLiteral("无错误输出") : stderrText));
	}

	// 校验产物：存在、非空、含 %PDF 头（允许头部前导空白/BOM）
	const QFileInfo tmpInfo(tmpOut);
	if (!tmpInfo.exists() || tmpInfo.size() <= 0) {
		discardTmpOut();
		return fail(QStringLiteral("wkhtmltopdf 未生成有效 PDF（输出为空或缺失）：%1").arg(tmpOut));
	}
	bool headerOk = false;
	QString readErr;
	{
		QFile f(tmpOut);
		if (!f.open(QIODevice::ReadOnly)) {
			readErr = f.errorString();
		} else {
			QByteArray trimmedHead = f.read(16);
			while (!trimmedHead.isEmpty()
				   && (trimmedHead.at(0) == ' ' || trimmedHead.at(0) == '\t'
					   || trimmedHead.at(0) == '\r' || trimmedHead.at(0) == '\n')) {
				trimmedHead.remove(0, 1);
			}
			headerOk = trimmedHead.startsWith("%PDF");
			f.close();
		}
	}
	if (!readErr.isEmpty()) {
		discardTmpOut();
		return fail(QStringLiteral("无法读取 wkhtmltopdf 输出：%1").arg(readErr));
	}
	if (!headerOk) {
		discardTmpOut();
		return fail(QStringLiteral("wkhtmltopdf 输出不是有效 PDF（缺少 %PDF 文件头）：%1").arg(tmpOut));
	}

	// 替换目标文件（已有文件先改名备份，重命名失败时恢复，避免破坏旧输出）
	if (QFileInfo::exists(outPath)) {
		const QString bak = outDir.filePath(QStringLiteral(".%1.scpdf-bak-%2")
												.arg(outInfo.fileName(),
													 QUuid::createUuid().toString(QUuid::WithoutBraces)));
		if (!QFile::rename(outPath, bak)) {
			discardTmpOut();
			return fail(QStringLiteral("无法替换已有输出文件（备份失败）：%1").arg(outPath));
		}
		if (!QFile::rename(tmpOut, outPath)) {
			QFile::rename(bak, outPath);
			discardTmpOut();
			return fail(QStringLiteral("无法写入输出文件：%1").arg(outPath));
		}
		QFile::remove(bak);
	} else {
		if (!QFile::rename(tmpOut, outPath)) {
			discardTmpOut();
			return fail(QStringLiteral("无法写入输出文件：%1").arg(outPath));
		}
	}

	tempDir.remove();
	logInfo(QStringLiteral("export ok bin=%1 out=%2 bytes=%3 timeout=%4ms jsDelay=%5ms")
				.arg(wkBin, outPath).arg(QFileInfo(outPath).size())
				.arg(effectiveTimeoutMs).arg(jsDelay));
	return true;
}
