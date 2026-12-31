#include "PdfEngineFactory.h"

#if SCPDF_HAS_MUPDF
#include "muPDF/MuPdfDocument.h"
#endif
#if SCPDF_HAS_POPPLER
#include "poppler/PopplerDocument.h"
#endif

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>

namespace scpdf {

namespace {

bool shouldFallback(PdfErrorCode code) {
	switch (code) {
		case PdfErrorCode::OpenFailed:
		case PdfErrorCode::Corrupt:
		case PdfErrorCode::Unsupported:
		case PdfErrorCode::Internal:
			return true;
		default: 	return false;
	}
}


std::unique_ptr<IPdfDocument> openOne(PdfEngineId id, const QString& path, const PdfOpenOptions& options, PdfError& err) {
#if SCPDF_HAS_MUPDF || SCPDF_HAS_POPPLER
	switch (id) {
#if SCPDF_HAS_MUPDF
		case PdfEngineId::MuPDF: 	return MuPdfDocument::open(path, options, err);
#endif

#if SCPDF_HAS_POPPLER
		case PdfEngineId::Poppler: 	return PopplerDocument::open(path, options, err);
#endif
		default: 	break;
	}
#else
	// 两个引擎都没编进来
	(void)id;
	(void)path;
	(void)options;
	(void)err;
#endif
	// 默认没检测到dll  就output msg
	err.code = PdfErrorCode::Unsupported;
	err.message = QStringLiteral("引擎未编译进当前库: %1").arg(QString::fromLatin1(PdfEngineFactory::engineName(id)));
	return nullptr;
}

} // namespace

std::vector<PdfEngineId> PdfEngineFactory::availableEngines()
{
	std::vector<PdfEngineId> list;
#if SCPDF_HAS_MUPDF
	list.push_back(PdfEngineId::MuPDF);
#endif
#if SCPDF_HAS_POPPLER
	list.push_back(PdfEngineId::Poppler);
#endif
	return list;
}

bool PdfEngineFactory::isAvailable(PdfEngineId engine)
{
	switch (engine) {
#if SCPDF_HAS_MUPDF
	case PdfEngineId::MuPDF:   return true;
#endif
#if SCPDF_HAS_POPPLER
	case PdfEngineId::Poppler: return true;
#endif
	default:
		return false;
	}
}

PdfEngineId PdfEngineFactory::resolve(PdfEngineId requested)
{
	if (requested != PdfEngineId::Auto && isAvailable(requested)) return requested;
	// Auto 或指定引擎不可用时，优先 MuPDF（同时是 v3 编辑引擎，保持预览/编辑一致）
	if (isAvailable(PdfEngineId::MuPDF)) return PdfEngineId::MuPDF;
	if (isAvailable(PdfEngineId::Poppler)) return PdfEngineId::Poppler;
	return PdfEngineId::Auto;
}

std::unique_ptr<IPdfDocument> PdfEngineFactory::open(const QString &path, const PdfOpenOptions &options, PdfError &err)
{
	err = PdfError();

	// Auto = 跟随 scChatPdf.ini 的引擎偏好（没配就是 Auto，最终由 resolve() 优先 MuPDF）
	PdfEngineId requested = options.engine;
	if (requested == PdfEngineId::Auto) {
		requested = engineFromIni();
	}

	const PdfEngineId first = resolve(requested);
	if (first == PdfEngineId::Auto) {
		err.code = PdfErrorCode::Unsupported;
		err.message = QStringLiteral("没有可用的 PDF 引擎");
		return nullptr;
	}

	auto doc = openOne(first, path, options, err);
	if (doc) return doc;

	// 只有可回退错误才换引擎；密码错误/参数错误/取消不换
	if (!shouldFallback(err.code)) return nullptr;

	const std::vector<PdfEngineId> engines = availableEngines();
	for (PdfEngineId id : engines) {
		if (id == first) continue;
		PdfError altErr;
		auto alt = openOne(id, path, options, altErr);
		if (alt) return alt;
	}
	return nullptr; // 保留首次引擎失败时的错误信息
}

std::unique_ptr<IPdfDocument> PdfEngineFactory::openFromMemory(const QByteArray &data, const PdfOpenOptions &options, PdfError &err)
{
	err = PdfError();
#if SCPDF_HAS_MUPDF
	// 内存预览/重载只走 MuPDF：Poppler 无内存流打开入口，且编辑态统一 MuPDF 工作副本
	return MuPdfDocument::openFromMemory(data, options, err);
#else
	(void)data;
	(void)options;
	err.code = PdfErrorCode::Unsupported;
	err.message = QStringLiteral("当前库未编入 MuPDF，预览内存加载不可用");
	return nullptr;
#endif
}

const char *PdfEngineFactory::engineName(PdfEngineId engine)
{
	switch (engine) {
		case PdfEngineId::Poppler: return "poppler";
		case PdfEngineId::MuPDF:   return "mupdf";
		case PdfEngineId::Auto:    return "auto";
		default:                   return "unknown";
	}
}

PdfEngineId PdfEngineFactory::engineFromIni()
{
	// 没有 QCoreApplication 时 applicationDirPath() 不可用，按未配置处理
	if (!QCoreApplication::instance()) return PdfEngineId::Auto;

	const QString iniPath = QDir(QCoreApplication::applicationDirPath())
								.filePath(QStringLiteral("scChatPdf.ini"));
	if (!QFileInfo::exists(iniPath)) return PdfEngineId::Auto;

	QSettings settings(iniPath, QSettings::IniFormat);
	const QString type = settings.value(QStringLiteral("Engine/type")).toString().trimmed().toLower();
	if (type == QLatin1String("mupdf")) return PdfEngineId::MuPDF;
	if (type == QLatin1String("poppler")) return PdfEngineId::Poppler;
	return PdfEngineId::Auto;   // auto / 空 / 非法值
}

} // namespace scpdf
