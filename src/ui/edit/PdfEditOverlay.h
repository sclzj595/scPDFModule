#ifndef PDF_EDIT_OVERLAY_H
#define PDF_EDIT_OVERLAY_H

// v3 预览控件内编辑 overlay（M6）：
//   - 负责页面坐标换算、鼠标手势（框选/拖拽/手绘）与内联文本输入框；
//   - 真正编辑动作经 PdfEditOverlayBackend 转给 DLL 桥接层 → PdfEditSession；
//   - REDACT_RECT 在 M6 仅维护选框并发出 redactionReady，不调用 M7 脱敏 API。

#include "PdfEditToolController.h"

#include <QWidget>

class PdfPreviewWidget;
class QTextEdit;

class PdfEditOverlay : public QWidget
{
	Q_OBJECT
public:
	explicit PdfEditOverlay(PdfEditOverlayBackend *backend, PdfPreviewWidget *preview,
							QWidget *parent = nullptr);
	~PdfEditOverlay() override;

	void setTool(int tool, const PdfEditAnnotStyle &style);
	int tool() const { return m_tool; }
	const PdfEditAnnotStyle &style() const { return m_style; }
	PdfEditOverlayBackend *backend() const { return m_backend; }
	// 预览重载/缩放/翻页后刷新（几何由 PdfPreviewWidget 同步，此处只清理临时态并重绘）
	void refreshFromPreview();

signals:
	void errorOccurred(const QString &message);
	void redactionReady(int page, const QRectF &rectPage);
	// REWRITE（工具码 17）：框选完成，交给宿主弹框输入新内容并执行「删原文 + 原位叠加」
	void rewriteReady(int page, const QRectF &rectPage);

protected:
	void paintEvent(QPaintEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void mouseReleaseEvent(QMouseEvent *event) override;
	void keyPressEvent(QKeyEvent *event) override;
	bool eventFilter(QObject *watched, QEvent *event) override;

private:
	struct PageHit {
		int page = -1;
		QRectF pageRect;          // 该页在画布中的逻辑矩形
		QPointF pt;               // 鼠标对应的页面显示坐标 pt
		bool valid() const { return page >= 0; }
	};

	PageHit hitTest(const QPointF &canvasPos) const;
	QPointF toPagePoint(const PageHit &hit, const QPointF &canvasPos) const;
	QRectF gestureCanvasRect() const;
	QRectF canvasRectToPageRect(const PageHit &hit, const QRectF &canvasRect) const;
	QRectF pageRectToCanvasRect(int page, const QRectF &pageRect) const;
	void reportError(const QString &msg);
	void clearSelection();

	void beginTextBox(const PageHit &hit, const QRectF &pageRect);
	// INLINE_TEXT（M7）：单击文字行 → 就地浮出输入框（预填原文）；空内容提交 = 只删除
	void beginInlineEdit(const PageHit &hit, bool selectLine = false);
	void finishTextEditor(bool commit);
	void commitFormClick(const PageHit &hit);
	void commitInkGesture();
	void cancelGesture();

	PdfEditOverlayBackend *m_backend = nullptr;
	PdfPreviewWidget *m_preview = nullptr;

	int m_tool = 0;
	PdfEditAnnotStyle m_style{};

	bool m_pressed = false;
	PageHit m_active;
	QPointF m_pressPos;
	QPointF m_currentPos;

	// INK 手势：页面坐标点序列
	int m_inkPage = -1;
	QVector<QPointF> m_inkPoints;

	// SELECT_TEXT M6 文本选区（页面坐标四角；用于高亮显示与选区变更回调）
	QVector<PdfEditQuad> m_selectionQuads;
	int m_selectionPage = -1;

	// REDACT_RECT M6 选区（仅维护/输出，不执行脱敏）
	bool m_hasRedact = false;
	int m_redactPage = -1;
	QRectF m_redactRect;

	// TEXTBOX / INLINE_TEXT 内联编辑器
	QTextEdit *m_textEditor = nullptr;
	int m_textPage = -1;
	QRectF m_textRect;
	bool m_inlineMode = false;       // true = INLINE_TEXT（提交语义：空文本 = 删除）
	double m_inlineFontPt = 0.0;     // 就地编辑沿用的原文字号
	qint64 m_inlineGuardUntilMs = 0; // 打开后 300ms 内吞掉落在输入框上的鼠标事件（双击残留）
};

#endif // PDF_EDIT_OVERLAY_H
