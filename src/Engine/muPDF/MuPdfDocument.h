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
	// M6：从内存字节打开（深拷贝进 Impl，供预览内存重载复用；不落盘）
	static std::unique_ptr<IPdfDocument> openFromMemory(const QByteArray &data, const PdfOpenOptions &options, PdfError &err);

	~MuPdfDocument() override;

	const PdfDocumentInfo &info() const override;
	PdfCapabilities capabilities() const override;
	int pageCount() const override;

	bool pageSize(int page, QSizeF &sizePt, PdfError &err) const override;
	int pageRotation(int page) const override;
	bool render(const PdfRenderSpec &spec, PdfRenderResult &out, PdfError &err) override;
	bool extractText(int page, QString &text, PdfError &err) override;
	bool search(const QString &query, bool caseSensitive, QVector<PdfSearchHit> &hits, PdfError &err) override;
	bool textLineQuadsInRects(int page, const QVector<QRectF> &rects,
							  QVector<PdfTextQuad> &out, PdfError &err) override;

	void requestCancel() override;
	void resetCancel() override;
	bool isCancelRequested() const override;

private:
	MuPdfDocument();
	static std::unique_ptr<IPdfDocument> openInternal(const QString &path, const QByteArray *memData,
													  const PdfOpenOptions &options, PdfError &err);

	struct Impl;
	std::unique_ptr<Impl> d;

};

} // namespace scpdf
#endif  // PDF_MUPDF_DOCUMENT_H