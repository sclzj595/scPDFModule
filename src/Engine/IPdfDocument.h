#ifndef PDF_I_PDF_DOCUMENT_H
#define PDF_I_PDF_DOCUMENT_H

#include "PdfEngineTypes.h"

namespace scpdf {

class IPdfDocument {
public:
	virtual ~IPdfDocument() = default;

	virtual const PdfDocumentInfo &info() const = 0;
	virtual PdfCapabilities capabilities() const = 0;
	virtual int pageCount() const = 0;

	// thread safe 必须在open 的同一线程去调用  析构也是
	virtual bool pageSize(int page, QSizeF &sizePt, PdfError &err) const = 0;
	virtual bool render(const PdfRenderSpec &spec, PdfRenderResult &out, PdfError &err) = 0;
    virtual bool extractText(int page, QString &text, PdfError &err) = 0;
    virtual bool search(const QString &query, bool caseSensitive, QVector<PdfSearchHit> &hits, PdfError &err) = 0;

	virtual void requestCancel() = 0;	 // 任意线程可以调用  
	virtual void resetCancel() = 0;	     // 新任务开始之前调用
	virtual bool isCancelRequested() const = 0; 
};

}  // namespace scpdf

#endif  // PDF_I_PDF_DOCUMENT_H
