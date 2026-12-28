#include "PopplerErrorMap.h"

namespace scpdf {

PdfError popplerError(PdfErrorCode code, const QString &message)
{
	PdfError e;
	e.code = code;
	e.message = message;
	return e;
}

} // namespace scpdf