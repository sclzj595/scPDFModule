#ifndef PDF_EDIT_TOOL_CONTROLLER_H
#define PDF_EDIT_TOOL_CONTROLLER_H

// v3 编辑工具状态机（M6）：工具切换 + 当前标注样式
// 说明：手势绘制在 PdfEditOverlay；后端抽象 PdfEditOverlayBackend 由 DLL 桥接层实现
// （把界面坐标/手势转换成 PdfEditSession 调用），不把 Session 暴露给控件层。

#include "scChatPdfEditApi.h"

#include <QObject>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>

class PdfEditOverlayBackend
{
public:
	virtual ~PdfEditOverlayBackend() = default;

	virtual bool hasDocument() const = 0;
	virtual QVector<PdfEditQuad> textQuadsInRect(int page, const QRectF &rect) = 0;
	virtual bool addTextMarkup(int page, const QVector<PdfEditQuad> &quads, int kind,
							   const PdfEditAnnotStyle &style, QString &err) = 0;
	virtual bool addTextAnnot(int page, const QPointF &at, const QString &text,
							  const PdfEditAnnotStyle &style, QString &err) = 0;
	virtual bool addInk(int page, const QVector<QPointF> &points,
						const PdfEditAnnotStyle &style, QString &err) = 0;
	virtual bool addShape(int page, int shape, const QRectF &rect,
						  const PdfEditAnnotStyle &style, QString &err) = 0;
	virtual bool addTextBox(int page, const QRectF &rect, const QString &text,
							const PdfEditAnnotStyle &style, QString &err) = 0;
	virtual bool addImage(int page, const QRectF &rect, const QString &filePath,
						  double opacity, int keepAspect, QString &err) = 0;
	// 在页面坐标 pt 命中的表单字段：name/value/type 由后端回填（type 同 PdfEditFormFieldInfo）
	virtual bool findFormFieldAt(int page, const QPointF &pt, QString &name,
								 QString &value, int &type, QString &err) = 0;
	virtual bool formFieldOptions(const QString &name, QVector<QString> &options, QString &err) = 0;
	// 把字段当前原始值（/V export）映射为选项列表中的显示值，供单选/下拉初始选中项定位
	virtual bool formFieldDisplayValue(const QString &name, const QString &rawValue,
									   QString &display, QString &err) = 0;
	virtual bool setFormFieldValue(const QString &name, const QString &value, QString &err) = 0;
	// 文本选区更新（M6：SELECT_TEXT 命中后通知会话 markSelectionChanged）
	virtual void notifySelectionChanged() = 0;

	// INLINE_TEXT（就地编辑，M7 追加）：取页面 pt 命中的文本行（行矩形 + 原文 + 估算字号）；
	// 命中不到文字返回 false（err 可为空，表示"这里是空白"而非故障）
	virtual bool lineTextAt(int page, const QPointF &pt, QRectF &lineRect, QString &text,
							double &fontSizePt) = 0;
	// INLINE_TEXT 提交：text 为空 = 只删除该行原文；否则透明删除 + 原位覆盖（合并为 1 步撤销）
	virtual bool commitInlineText(int page, const QRectF &rect, const QString &text,
								  double fontSizePt, QString &err) = 0;
	// FREE_TEXT（框选后弹输入）：写 FreeText 注解（手工外观流 + 自包含字体）
	virtual bool addFreeText(int page, const QRectF &rect, const QString &text,
							 const PdfEditAnnotStyle &style, QString &err) = 0;
};

class PdfEditToolController : public QObject
{
	Q_OBJECT
public:
	explicit PdfEditToolController(QObject *parent = nullptr);
	~PdfEditToolController() override;

	int tool() const { return m_tool; }
	const PdfEditAnnotStyle &annotStyle() const { return m_style; }
	void setTool(int tool);
	void setTool(int tool, const PdfEditAnnotStyle &style);

	// 0 NONE 1 SELECT_TEXT 2 HIGHLIGHT 3 UNDERLINE 4 STRIKEOUT 5 REDACT_RECT
	// 6 NOTE 7 TEXTBOX 8 INK 9 SHAPE_LINE 10 SHAPE_RECT 11 SHAPE_ELLIPSE
	// 12 IMAGE 13 FORM_FIELD 14 INLINE_TEXT（双击/单击文字行就地改写）
	// 15 SQUIGGLY 16 SHAPE_ARROW 17 REWRITE（框选后由宿主弹框改写）18 FREE_TEXT
	static bool isValidTool(int tool) { return tool >= 0 && tool <= 18; }

signals:
	void toolChanged(int tool);

private:
	int m_tool = 0;
	PdfEditAnnotStyle m_style{};
};

#endif // PDF_EDIT_TOOL_CONTROLLER_H
