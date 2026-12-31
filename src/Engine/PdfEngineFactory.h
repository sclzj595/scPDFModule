#ifndef PDF_ENGINE_FACTORY_H
#define PDF_ENGINE_FACTORY_H

#include "IPdfDocument.h"
#include "PdfEngineTypes.h"

#include <QByteArray>

#include <memory>
#include <vector>

namespace scpdf {

// Engine Fac 
/// 编译期 注册  SCPDF_HAS_* define  +  运行期选择  +  Auto 回退
/// 同步  无状态  全部线程都可调用  注意线程封闭

class PdfEngineFactory
{
public:
	static std::vector<PdfEngineId> availableEngines();
	static bool isAvailable(PdfEngineId engine);
	static PdfEngineId resolve(PdfEngineId requested);

	static std::unique_ptr<IPdfDocument> open(const QString& path, const PdfOpenOptions& options, PdfError& err);
	// M6：从内存字节打开（仅 MuPDF；Poppler/未编入时返回 Unsupported，供编辑预览内存重载）
	static std::unique_ptr<IPdfDocument> openFromMemory(const QByteArray& data, const PdfOpenOptions& options, PdfError& err);

	static const char* engineName(PdfEngineId engine);

	// 读取 exe 同目录 scChatPdf.ini 的 [Engine] type=auto|poppler|mupdf；
	// 文件不存在 / 读不到 / 值非法时返回 Auto。open() 收到 Auto 时会自动调用它。
	// 配置的引擎未编入或不可用时由 resolve() 自动回退到可用引擎，上层无需关心。
	static PdfEngineId engineFromIni();
};

} // namespace scpdf

#endif // PDF_ENGINE_FACTORY_H