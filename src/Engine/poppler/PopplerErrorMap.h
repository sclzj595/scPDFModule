#ifndef PDF_POPPLER_ERROR_MAP_H
#define PDF_POPPLER_ERROR_MAP_H

#include "PdfEngineTypes.h"

#include <exception>
#include <new>
#include <utility>

namespace scpdf {

PdfError popplerError(PdfErrorCode code, const QString &message);

// poppler 没有错误码  写好守卫函数  来包装
// 用法：if (!popplerGuard("render", PdfErrorCode::RenderFailed, err, [&]{ img = page->renderToImage(xres, yres); }))
//        return false;
// 注意：fn 里不要放需要手工释放的裸资源，异常一抛就跳过后续清理了，用 unique_ptr 兜。
template <typename Fn>
bool popplerGuard(const char* stage, PdfErrorCode fallback, PdfError &err, Fn &&fn) {
	try {
		std::forward<Fn>(fn)();
		return true;
	} catch (const std::bad_alloc &) {
		err = popplerError(PdfErrorCode::OutOfMemory, QStringLiteral("poppler: 内存不足 [%1]").arg(QString::fromLatin1(stage)));
	} catch (const std::exception &e) {
		err = popplerError(fallback, QStringLiteral("poppler: %1 [%2]").arg(QString::fromUtf8(e.what()), QString::fromLatin1(stage)));
	} catch (...) {
		err = popplerError(PdfErrorCode::Internal, QStringLiteral("poppler: 未知错误 [%1]").arg(QString::fromLatin1(stage)));
	}
	return false;
}

} // namespace scpdf

#endif // PDF_POPPLER_ERROR_MAP_H