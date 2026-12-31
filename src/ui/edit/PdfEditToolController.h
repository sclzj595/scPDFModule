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

	static bool isValidTool(int tool) { return tool >= 0 && tool <= 13; }

signals:
	void toolChanged(int tool);

private:
	int m_tool = 0;
	PdfEditAnnotStyle m_style{};
};

#endif // PDF_EDIT_TOOL_CONTROLLER_H
