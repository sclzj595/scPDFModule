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
	// 页面 /Rotate 原始角度（0/90/180/270，顺时针显示；越界/失败返回 0）
	// 无窗口视图层做"未旋转搜索坐标 -> 显示坐标"换算时需要
	virtual int pageRotation(int page) const = 0;
	virtual bool render(const PdfRenderSpec &spec, PdfRenderResult &out, PdfError &err) = 0;
	virtual bool extractText(int page, QString &text, PdfError &err) = 0;
	virtual bool search(const QString &query, bool caseSensitive, QVector<PdfSearchHit> &hits, PdfError &err) = 0;

	// 取页面若干矩形（显示坐标 pt，左上原点，已含 /Rotate 与 CropBox）内的文本行定向四边形；
	// rects 为空表示整页。默认不支持：仅 MuPDF 实现，Poppler 走这里返回 Unsupported。
	virtual bool textLineQuadsInRects(int page, const QVector<QRectF> &rects,
									  QVector<PdfTextQuad> &out, PdfError &err)
	{
		(void)page;
		(void)rects;
		(void)out;
		err = PdfError{};
		err.code = PdfErrorCode::Unsupported;
		err.message = QStringLiteral("当前引擎不支持文本行几何提取");
		return false;
	}

	virtual void requestCancel() = 0;	 // 任意线程可以调用
	virtual void resetCancel() = 0;	     // 新任务开始之前调用
	virtual bool isCancelRequested() const = 0;
};

}  // namespace scpdf

#endif  // PDF_I_PDF_DOCUMENT_H
