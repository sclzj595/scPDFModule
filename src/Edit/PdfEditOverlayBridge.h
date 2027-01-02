#ifndef PDF_EDIT_OVERLAY_BRIDGE_H
#define PDF_EDIT_OVERLAY_BRIDGE_H

/// v3 编辑 M6：PdfEditOverlay -> PdfEditSession 后端桥接（仅编辑内核编入时参与构建）
/// @author  lzj  2026-12-31
//
// 把控件层手势产生的高层请求转换为 Session 调用；控件层不直接依赖 PdfEditSession。

#include "PdfEditOverlay.h"

namespace scpdf {

class PdfEditSession;

class PdfEditSessionOverlayBackend : public PdfEditOverlayBackend
{
public:
	explicit PdfEditSessionOverlayBackend(PdfEditSession *session);
	~PdfEditSessionOverlayBackend() override;

	bool hasDocument() const override;
	QVector<PdfEditQuad> textQuadsInRect(int page, const QRectF &rect) override;
	bool addTextMarkup(int page, const QVector<PdfEditQuad> &quads, int kind,
					   const PdfEditAnnotStyle &style, QString &err) override;
	bool addTextAnnot(int page, const QPointF &at, const QString &text,
					  const PdfEditAnnotStyle &style, QString &err) override;
	bool addInk(int page, const QVector<QPointF> &points,
				const PdfEditAnnotStyle &style, QString &err) override;
	bool addShape(int page, int shape, const QRectF &rect,
				  const PdfEditAnnotStyle &style, QString &err) override;
	bool addTextBox(int page, const QRectF &rect, const QString &text,
					const PdfEditAnnotStyle &style, QString &err) override;
	// FREE_TEXT（工具码 18）：框选区域后由 overlay 弹输入，写成 FreeText 注解
	bool addFreeText(int page, const QRectF &rect, const QString &text,
					 const PdfEditAnnotStyle &style, QString &err) override;
	bool addImage(int page, const QRectF &rect, const QString &filePath,
				  double opacity, int keepAspect, QString &err) override;
	bool findFormFieldAt(int page, const QPointF &pt, QString &name,
						 QString &value, int &type, QString &err) override;
	bool formFieldOptions(const QString &name, QVector<QString> &options, QString &err) override;
	bool formFieldDisplayValue(const QString &name, const QString &rawValue,
							   QString &display, QString &err) override;
	bool setFormFieldValue(const QString &name, const QString &value, QString &err) override;
	void notifySelectionChanged() override;
	// INLINE_TEXT（就地编辑）：命中行 → 行矩形 + 原文；提交时空文本 = 只删除
	bool lineTextAt(int page, const QPointF &pt, QRectF &lineRect, QString &text,
					double &fontSizePt) override;
	bool commitInlineText(int page, const QRectF &rect, const QString &text,
						  double fontSizePt, QString &err) override;

private:
	PdfEditSession *m_session = nullptr;
};

} // namespace scpdf

#endif // PDF_EDIT_OVERLAY_BRIDGE_H
