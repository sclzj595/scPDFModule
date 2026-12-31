#ifndef PDF_MUPDF_DOCUMENT_H
#define PDF_MUPDF_DOCUMENT_H

#include "IPdfDocument.h"

#include <memory>

namespace scpdf {

class MuPdfDocument final : public IPdfDocument
{
public:
	// 基类指针  factory 直接获取  nullptr的时候 携带err
	static std::unique_ptr<IPdfDocument> open(const QString &path, const PdfOpenOptions &options, PdfError &err);

	~MuPdfDocument() override;

	const PdfDocumentInfo &info() const override;
	PdfCapabilities capabilities() const override;
	int pageCount() const override;

	bool pageSize(int page, QSizeF &sizePt, PdfError &err) const override;
	int pageRotation(int page) const override;
	bool render(const PdfRenderSpec &spec, PdfRenderResult &out, PdfError &err) override;
	bool extractText(int page, QString &text, PdfError &err) override;
	bool search(const QString &query, bool caseSensitive, QVector<PdfSearchHit> &hits, PdfError &err) override;
	bool textLineRectsInRects(int page, const QVector<QRectF> &rects, QVector<QRectF> &out, PdfError &err) override;

	void requestCancel() override;
	void resetCancel() override;
	bool isCancelRequested() const override;

private:
	MuPdfDocument();

	struct Impl;
	std::unique_ptr<Impl> d;

};

} // namespace scpdf
#endif  // PDF_MUPDF_DOCUMENT_H