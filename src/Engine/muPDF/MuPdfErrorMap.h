#ifndef PDF_MUPDF_ERROR_MAP_H
#define PDF_MUPDF_ERROR_MAP_H

#include "PdfEngineTypes.h"

struct fz_context;

namespace scpdf {

PdfError muPdfError(PdfErrorCode code, const QString &message);

// 只能在 fz_catch 里调用；会把 fz_caught_message 和错误类别一起收进来
PdfError caughtMuPdfError(fz_context *ctx, PdfErrorCode fallback, const char *stage);

} // namespace scpdf

#endif // PDF_MUPDF_ERROR_MAP_H
