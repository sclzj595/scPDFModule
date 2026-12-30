#include "MuPdfErrorMap.h"

#include <mupdf/fitz.h>

#include <cstring>

namespace scpdf {

PdfError muPdfError(PdfErrorCode code, const QString &message)
{
	PdfError e;
	e.code = code;
	e.message = message;
	return e;
}

PdfError caughtMuPdfError(fz_context *ctx, PdfErrorCode fallback, const char *stage)
{
	PdfError e;
	e.code = fallback;
	QString msg;
	if (ctx) {
		const char* raw = fz_caught_message(ctx);
		if (raw && *raw) msg = QString::fromUtf8(raw);
		switch (fz_caught(ctx)) {
			case FZ_ERROR_SYSTEM:
				// FZ_ERROR_SYSTEM 同时表示内存耗尽与系统调用失败（如 open-file 不存在/无权限）
				if (!(stage && std::strcmp(stage, "open-file") == 0))
					e.code = PdfErrorCode::OutOfMemory;
				break;
			case FZ_ERROR_ABORT: 		e.code = PdfErrorCode::Cancelled; 		break;
			case FZ_ERROR_FORMAT: 		e.code = PdfErrorCode::Corrupt; 		break;
			default:					break;
		}
	}
	if (msg.isEmpty())			msg = QStringLiteral("mupdf: 未知 error");
	e.message = (stage && *stage) ? QStringLiteral("[%1] %2").arg(QString::fromLatin1(stage), msg) : msg;
	return e;
}

} // namespace scpdf

