#ifndef PDF_POPPLER_DOCUMENT_H
#define PDF_POPPLER_DOCUMENT_H

#include "IPdfDocument.h"

#include <memory>

namespace scpdf {

class PopplerDocument final : public IPdfDocument
{
public:
	static std::unique_ptr<PopplerDocument> open(const QString &pdfPath, const PdfOpenOptions &options, PdfError &error);
	~PopplerDocument() override;

	const PdfDocumentInfo &info() const override;
	PdfCapabilities capabilities() const override;
	int pageCount() const override;

	bool pageSize(int page, QSizeF &sizePt, PdfError &err) const override;
	int pageRotation(int page) const override;
	bool render(const PdfRenderSpec &spec, PdfRenderResult &out, PdfError &err) override;
	bool extractText(int page, QString &text, PdfError &err) override;
	bool search(const QString &query, bool caseSensitive, QVector<PdfSearchHit> &hits, PdfError &err) override;

	void requestCancel() override;
	void resetCancel() override;
	bool isCancelRequested() const override;

private:
	PopplerDocument();

	struct Impl;
	std::unique_ptr<Impl> d;
};

}

#endif // PDF_POPPLER_DOCUMENT_H