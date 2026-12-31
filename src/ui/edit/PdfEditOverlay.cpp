#include "PdfEditOverlay.h"

#include "PdfPreviewWidget.h"

#include <QColor>
#include <QEvent>
#include <QFileDialog>
#include <QFocusEvent>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QStringList>
#include <QTextEdit>
#include <QtMath>

namespace {

QPointF mousePos(const QMouseEvent *e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	return e->position();
#else
	return e->localPos();
#endif
}

QColor styleColor(const PdfEditColor &c, const QColor &fallback)
{
	if (c.a == 0) return fallback;
	return QColor(static_cast<int>(c.r), static_cast<int>(c.g), static_cast<int>(c.b),
				  static_cast<int>(c.a));
}

bool isRectTool(int tool)
{
	switch (tool) {
		case 1: case 2: case 3: case 4: case 5:
		case 7: case 9: case 10: case 11: case 12:
			return true;
		default:
			return false;
	}
}

} // namespace

PdfEditOverlay::PdfEditOverlay(PdfEditOverlayBackend *backend, PdfPreviewWidget *preview,
							   QWidget *parent)
	: QWidget(parent), m_backend(backend), m_preview(preview)
{
	setAttribute(Qt::WA_TranslucentBackground, true);
	setAttribute(Qt::WA_NoSystemBackground, true);
	setAttribute(Qt::WA_TransparentForMouseEvents, true);
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	m_style.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	m_style.h.version = PDF_EDIT_API_VERSION;
}

PdfEditOverlay::~PdfEditOverlay()
{
	if (m_textEditor) {
		m_textEditor->removeEventFilter(this);
		delete m_textEditor;
		m_textEditor = nullptr;
	}
	delete m_backend;
	m_backend = nullptr;
}

void PdfEditOverlay::setTool(int tool, const PdfEditAnnotStyle &style)
{
	m_tool = tool;
	m_style = style;
	m_style.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	m_style.h.version = PDF_EDIT_API_VERSION;
	clearSelection();
	cancelGesture();
	// 切换工具时清掉上一次的脱敏选框，避免切回 REDACT_RECT 还残留旧红框
	m_hasRedact = false;
	m_redactPage = -1;
	m_redactRect = QRectF();
	setAttribute(Qt::WA_TransparentForMouseEvents, m_tool == 0);
	setCursor(m_tool == 0 ? Qt::ArrowCursor : Qt::CrossCursor);
	update();
}

void PdfEditOverlay::refreshFromPreview()
{
	if (m_selectionPage >= 0 && m_preview && m_selectionPage >= m_preview->pageCount()) {
		clearSelection();
	}
	if (m_textEditor && m_preview) {
		const QRectF pr = m_preview->pageRectInCanvas(m_textPage);
		if (pr.isEmpty()) {
			finishTextEditor(false);
		} else {
			const double s = m_preview->viewScale();
			const QRectF cr(pr.left() + m_textRect.x() * s, pr.top() + m_textRect.y() * s,
							m_textRect.width() * s, m_textRect.height() * s);
			m_textEditor->setGeometry(cr.toAlignedRect());
		}
	}
	update();
}

PdfEditOverlay::PageHit PdfEditOverlay::hitTest(const QPointF &canvasPos) const
{
	PageHit hit;
	if (!m_preview) return hit;
	const int pages = m_preview->pageCount();
	for (int p = 0; p < pages; ++p) {
		const QRectF r = m_preview->pageRectInCanvas(p);
		if (r.isEmpty() || !r.contains(canvasPos)) continue;
		hit.page = p;
		hit.pageRect = r;
		hit.pt = toPagePoint(hit, canvasPos);
		return hit;
	}
	return hit;
}

QPointF PdfEditOverlay::toPagePoint(const PageHit &hit, const QPointF &canvasPos) const
{
	if (!m_preview) return QPointF();
	const double s = m_preview->viewScale();
	if (s <= 0.0) return QPointF();
	return QPointF((canvasPos.x() - hit.pageRect.left()) / s,
				   (canvasPos.y() - hit.pageRect.top()) / s);
}

QRectF PdfEditOverlay::gestureCanvasRect() const
{
	if (!m_active.valid()) return QRectF();
	QRectF r(m_pressPos, m_currentPos);
	r = r.normalized();
	const QRectF pr = m_active.pageRect;
	const double x0 = qBound(pr.left(), r.left(), pr.right());
	const double y0 = qBound(pr.top(), r.top(), pr.bottom());
	const double x1 = qBound(pr.left(), r.right(), pr.right());
	const double y1 = qBound(pr.top(), r.bottom(), pr.bottom());
	return QRectF(QPointF(x0, y0), QPointF(x1, y1)).normalized();
}

QRectF PdfEditOverlay::canvasRectToPageRect(const PageHit &hit, const QRectF &canvasRect) const
{
	if (!m_preview) return QRectF();
	const double s = m_preview->viewScale();
	if (s <= 0.0) return QRectF();
	const QRectF r = canvasRect.normalized();
	return QRectF((r.left() - hit.pageRect.left()) / s,
				  (r.top() - hit.pageRect.top()) / s,
				  r.width() / s,
				  r.height() / s);
}

QRectF PdfEditOverlay::pageRectToCanvasRect(int page, const QRectF &pageRect) const
{
	if (!m_preview) return QRectF();
	const QRectF pr = m_preview->pageRectInCanvas(page);
	const double s = m_preview->viewScale();
	if (pr.isEmpty() || s <= 0.0) return QRectF();
	return QRectF(pr.left() + pageRect.x() * s, pr.top() + pageRect.y() * s,
				  pageRect.width() * s, pageRect.height() * s);
}

void PdfEditOverlay::reportError(const QString &msg)
{
	if (!msg.isEmpty()) emit errorOccurred(msg);
}

void PdfEditOverlay::clearSelection()
{
	if (m_selectionQuads.isEmpty() && m_selectionPage < 0) return;
	m_selectionQuads.clear();
	m_selectionPage = -1;
	if (m_backend) m_backend->notifySelectionChanged();
	update();
}

void PdfEditOverlay::paintEvent(QPaintEvent *event)
{
	Q_UNUSED(event);
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	if (m_selectionPage >= 0 && !m_selectionQuads.isEmpty() && m_preview) {
		const QRectF pr = m_preview->pageRectInCanvas(m_selectionPage);
		const double s = m_preview->viewScale();
		if (!pr.isEmpty() && s > 0.0) {
			QColor fill(59, 130, 246, 80);
			QColor stroke(37, 99, 235, 180);
			for (const PdfEditQuad &q : m_selectionQuads) {
				QPolygonF poly;
				poly << QPointF(pr.left() + q.ul.x * s, pr.top() + q.ul.y * s)
					 << QPointF(pr.left() + q.ur.x * s, pr.top() + q.ur.y * s)
					 << QPointF(pr.left() + q.lr.x * s, pr.top() + q.lr.y * s)
					 << QPointF(pr.left() + q.ll.x * s, pr.top() + q.ll.y * s);
				p.setPen(QPen(stroke, 1.0));
				p.setBrush(fill);
				p.drawPolygon(poly);
			}
		}
	}

	if (m_tool == 5 && m_hasRedact) {
		const QRectF cr = pageRectToCanvasRect(m_redactPage, m_redactRect);
		if (!cr.isEmpty()) {
			p.fillRect(cr, QColor(220, 38, 38, 55));
			QPen pen(QColor(220, 38, 38, 220));
			pen.setWidthF(1.5);
			pen.setStyle(Qt::DashLine);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			p.drawRect(cr);
		}
	}

	if (m_pressed && m_tool == 8 && m_inkPage >= 0 && !m_inkPoints.isEmpty() && m_preview) {
		const QRectF pr = m_preview->pageRectInCanvas(m_inkPage);
		const double s = m_preview->viewScale();
		if (!pr.isEmpty() && s > 0.0) {
			QPainterPath path;
			for (int i = 0; i < m_inkPoints.size(); ++i) {
				const QPointF c(pr.left() + m_inkPoints.at(i).x() * s,
								pr.top() + m_inkPoints.at(i).y() * s);
				if (i == 0) path.moveTo(c);
				else path.lineTo(c);
			}
			QPen pen(styleColor(m_style.color, QColor(0x4F, 0x46, 0xE5, 255)));
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			pen.setWidthF(qMax(1.0, (m_style.strokeWidthPt > 0.0 ? m_style.strokeWidthPt : 2.0) * s));
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			p.drawPath(path);
		}
	}

	if (m_pressed && isRectTool(m_tool)) {
		const QRectF cr = gestureCanvasRect();
		if (!cr.isEmpty()) {
			QColor fill;
			QColor stroke(0x4F, 0x46, 0xE5, 230);
			if (m_tool == 2) {
				fill = QColor(250, 204, 21, 90);
				stroke = QColor(202, 138, 4, 230);
			} else if (m_tool == 5) {
				fill = QColor(220, 38, 38, 55);
				stroke = QColor(220, 38, 38, 230);
			} else {
				fill = QColor(79, 70, 229, 35);
			}
			p.fillRect(cr, fill);
			QPen pen(stroke);
			pen.setWidthF(1.5);
			pen.setStyle(m_tool == 5 ? Qt::DashLine : Qt::SolidLine);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			p.drawRect(cr);
		}
	}
}

void PdfEditOverlay::mousePressEvent(QMouseEvent *event)
{
	if (m_tool == 0) {
		QWidget::mousePressEvent(event);
		return;
	}
	if (event->button() != Qt::LeftButton) {
		QWidget::mousePressEvent(event);
		return;
	}
	if (!m_backend || !m_backend->hasDocument()) {
		reportError(QStringLiteral("未绑定可编辑文档"));
		return;
	}
	const QPointF pos = mousePos(event);
	const PageHit hit = hitTest(pos);
	if (!hit.valid()) return;

	m_active = hit;
	m_pressPos = pos;
	m_currentPos = pos;

	if (m_tool == 6) {
		// NOTE：点击即弹便签输入；at 为图标左上角（取点击点）
		bool ok = false;
		const QString text = QInputDialog::getMultiLineText(this, QStringLiteral("添加便签"),
															QStringLiteral("便签内容:"), QString(), &ok);
		if (ok && !text.isEmpty()) {
			QString err;
			if (!m_backend->addTextAnnot(hit.page, hit.pt, text, m_style, err)) {
				reportError(err.isEmpty() ? QStringLiteral("添加便签失败") : err);
			}
		}
		m_active = PageHit();
		return;
	}
	if (m_tool == 13) {
		commitFormClick(hit);
		m_active = PageHit();
		return;
	}

	m_pressed = true;
	if (m_tool == 8) {
		m_inkPage = hit.page;
		m_inkPoints.clear();
		m_inkPoints.append(hit.pt);
	}
	setFocus(Qt::MouseFocusReason);
	update();
}

void PdfEditOverlay::mouseMoveEvent(QMouseEvent *event)
{
	if (!m_pressed) {
		QWidget::mouseMoveEvent(event);
		return;
	}
	const QPointF pos = mousePos(event);
	m_currentPos = pos;
	if (m_tool == 8 && m_inkPage >= 0 && m_active.valid() && m_preview) {
		// 手绘点限制在当前页内
		const double s = m_preview->viewScale();
		if (s > 0.0) {
			const QRectF pr = m_active.pageRect;
			const double cx = qBound(pr.left(), pos.x(), pr.right());
			const double cy = qBound(pr.top(), pos.y(), pr.bottom());
			const QPointF pt((cx - pr.left()) / s, (cy - pr.top()) / s);
			if (m_inkPoints.isEmpty() ||
				QLineF(m_inkPoints.last(), pt).length() >= 0.5) {
				m_inkPoints.append(pt);
			}
		}
	}
	update();
}

void PdfEditOverlay::mouseReleaseEvent(QMouseEvent *event)
{
	if (event->button() != Qt::LeftButton || !m_pressed) {
		QWidget::mouseReleaseEvent(event);
		return;
	}
	m_pressed = false;
	m_currentPos = mousePos(event);
	if (!m_active.valid() || !m_backend) {
		m_active = PageHit();
		update();
		return;
	}

	if (m_tool == 8) {
		commitInkGesture();
		m_active = PageHit();
		update();
		return;
	}

	const QRectF canvasRect = gestureCanvasRect();
	const QRectF pageRect = canvasRectToPageRect(m_active, canvasRect);
	const bool tooSmall = canvasRect.width() < 2.0 && canvasRect.height() < 2.0;

	if (m_tool == 7) {
		QRectF box = pageRect;
		if (tooSmall || box.width() < 8.0 || box.height() < 8.0) {
			box = QRectF(m_active.pt.x(), m_active.pt.y(), 180.0, 40.0);
		}
		beginTextBox(m_active, box);
		m_active = PageHit();
		update();
		return;
	}

	if (tooSmall) {
		m_active = PageHit();
		update();
		return;
	}

	QString err;
	if (m_tool == 1) {
		// SELECT_TEXT：命中文字四角保留为选区（高亮绘制），并通知会话 selectionChanged
		const QVector<PdfEditQuad> quads = m_backend->textQuadsInRect(m_active.page, pageRect);
		if (quads.isEmpty()) {
			clearSelection();
			reportError(QStringLiteral("选区内没有文字"));
		} else {
			m_selectionPage = m_active.page;
			m_selectionQuads = quads;
			m_backend->notifySelectionChanged();
			update();
		}
	} else if (m_tool == 2 || m_tool == 3 || m_tool == 4) {
		const int kind = (m_tool == 2) ? 0 : (m_tool == 3 ? 1 : 2);
		const QVector<PdfEditQuad> quads = m_backend->textQuadsInRect(m_active.page, pageRect);
		if (quads.isEmpty()) {
			reportError(QStringLiteral("选区内没有可标记的文字"));
		} else if (!m_backend->addTextMarkup(m_active.page, quads, kind, m_style, err)) {
			reportError(err.isEmpty() ? QStringLiteral("添加文本标记失败") : err);
		}
	} else if (m_tool == 5) {
		// REDACT_RECT：M6 仅维护选区并输出，真实脱敏留 M7
		m_hasRedact = true;
		m_redactPage = m_active.page;
		m_redactRect = pageRect;
		emit redactionReady(m_active.page, pageRect);
	} else if (m_tool == 9 || m_tool == 10 || m_tool == 11) {
		const int shape = (m_tool == 9) ? 0 : (m_tool == 10 ? 2 : 3);
		QRectF box = pageRect;
		if (shape == 0) {
			if (box.width() < 1.0) box.setWidth(1.0);
			if (box.height() < 1.0) box.setHeight(1.0);
		}
		if (!m_backend->addShape(m_active.page, shape, box, m_style, err)) {
			reportError(err.isEmpty() ? QStringLiteral("添加形状失败") : err);
		}
	} else if (m_tool == 12) {
		const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("选择图片"), QString(),
														  QStringLiteral("图片 (*.png *.jpg *.jpeg *.bmp)"));
		if (!path.isEmpty()) {
			if (!m_backend->addImage(m_active.page, pageRect, path, 1.0, 1, err)) {
				reportError(err.isEmpty() ? QStringLiteral("添加图片失败") : err);
			}
		}
	}

	m_active = PageHit();
	update();
}

void PdfEditOverlay::keyPressEvent(QKeyEvent *event)
{
	if (event->key() == Qt::Key_Escape) {
		cancelGesture();
		return;
	}
	QWidget::keyPressEvent(event);
}

bool PdfEditOverlay::eventFilter(QObject *watched, QEvent *event)
{
	if (watched == m_textEditor && m_textEditor) {
		if (event->type() == QEvent::KeyPress) {
			QKeyEvent *ke = static_cast<QKeyEvent *>(event);
			if (ke->key() == Qt::Key_Escape) {
				finishTextEditor(false);
				return true;
			}
			if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
				(ke->modifiers() & Qt::ControlModifier)) {
				finishTextEditor(true);
				return true;
			}
		} else if (event->type() == QEvent::FocusOut) {
			finishTextEditor(true);
			return false;
		}
	}
	return QWidget::eventFilter(watched, event);
}

void PdfEditOverlay::beginTextBox(const PageHit &hit, const QRectF &pageRect)
{
	if (!m_preview) return;
	const QRectF pr = m_preview->pageRectInCanvas(hit.page);
	const double s = m_preview->viewScale();
	if (pr.isEmpty() || s <= 0.0) return;
	finishTextEditor(false);

	m_textPage = hit.page;
	m_textRect = pageRect;
	const QRectF cr(pr.left() + pageRect.x() * s, pr.top() + pageRect.y() * s,
					pageRect.width() * s, pageRect.height() * s);
	m_textEditor = new QTextEdit(this);
	m_textEditor->setGeometry(cr.toAlignedRect());
	m_textEditor->setStyleSheet(QStringLiteral(
		"QTextEdit { background: rgba(255,255,255,240); color: #111827; border: 1px solid #4F46E5; }"));
	m_textEditor->setPlainText(QString());
	m_textEditor->installEventFilter(this);
	m_textEditor->show();
	m_textEditor->setFocus(Qt::OtherFocusReason);
}

void PdfEditOverlay::finishTextEditor(bool commit)
{
	if (!m_textEditor) return;
	QTextEdit *editor = m_textEditor;
	m_textEditor = nullptr;
	editor->removeEventFilter(this);
	const QString text = editor->toPlainText().trimmed();
	const int page = m_textPage;
	const QRectF rect = m_textRect;
	editor->hide();
	editor->deleteLater();

	if (commit && !text.isEmpty() && m_backend && page >= 0) {
		QString err;
		if (!m_backend->addTextBox(page, rect, text, m_style, err)) {
			reportError(err.isEmpty() ? QStringLiteral("添加文本框失败") : err);
		}
	}
	update();
}

void PdfEditOverlay::commitFormClick(const PageHit &hit)
{
	if (!m_backend) return;
	QString name, value, err;
	int type = 0;
	if (!m_backend->findFormFieldAt(hit.page, hit.pt, name, value, type, err)) {
		if (!err.isEmpty()) reportError(err);
		return;
	}
	if (type == 4) {
		reportError(QStringLiteral("签名域不支持直接编辑"));
		return;
	}
	QString newValue;
	if (type == 1) {
		// 复选框：Off/false → Yes，否则 Off
		const bool isOff = value.isEmpty() ||
						   value.compare(QStringLiteral("Off"), Qt::CaseInsensitive) == 0 ||
						   value.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 ||
						   value == QLatin1String("0");
		newValue = isOff ? QStringLiteral("Yes") : QStringLiteral("Off");
	} else if (type == 2 || type == 3) {
		// 单选/下拉：只列出后端返回的字段选项，不再允许自由输入
		QVector<QString> options;
		if (!m_backend->formFieldOptions(name, options, err)) {
			reportError(err.isEmpty() ? QStringLiteral("读取字段选项失败") : err);
			return;
		}
		if (options.isEmpty()) {
			reportError(QStringLiteral("该字段没有可选项"));
			return;
		}
		QString displayValue = value;
		if (!m_backend->formFieldDisplayValue(name, value, displayValue, err)) {
			reportError(err.isEmpty() ? QStringLiteral("读取字段显示值失败") : err);
			return;
		}
		QStringList items;
		int cur = 0;
		bool curByDisplay = false;
		for (int i = 0; i < options.size(); ++i) {
			items << options.at(i);
			if (options.at(i) == displayValue) {
				cur = i;
				curByDisplay = true;
			} else if (!curByDisplay && options.at(i) == value) {
				cur = i;
			}
		}
		bool ok = false;
		newValue = QInputDialog::getItem(this, QStringLiteral("选择表单字段"), name,
										 items, cur, false, &ok);
		if (!ok || newValue.isEmpty()) return;
	} else {
		bool ok = false;
		newValue = QInputDialog::getText(this, QStringLiteral("填写表单字段"), name,
										 QLineEdit::Normal, value, &ok);
		if (!ok) return;
	}
	if (!m_backend->setFormFieldValue(name, newValue, err)) {
		reportError(err.isEmpty() ? QStringLiteral("设置表单字段失败") : err);
	}
}

void PdfEditOverlay::commitInkGesture()
{
	if (m_inkPage < 0 || m_inkPoints.size() < 2 || !m_backend) {
		m_inkPage = -1;
		m_inkPoints.clear();
		return;
	}
	QString err;
	if (!m_backend->addInk(m_inkPage, m_inkPoints, m_style, err)) {
		reportError(err.isEmpty() ? QStringLiteral("添加手绘失败") : err);
	}
	m_inkPage = -1;
	m_inkPoints.clear();
}

void PdfEditOverlay::cancelGesture()
{
	m_pressed = false;
	m_active = PageHit();
	m_inkPage = -1;
	m_inkPoints.clear();
	finishTextEditor(false);
	update();
}
