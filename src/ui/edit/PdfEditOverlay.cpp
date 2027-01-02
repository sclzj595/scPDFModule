#include "PdfEditOverlay.h"

#include "PdfPreviewWidget.h"

#include <QAbstractTextDocumentLayout>
#include <QColor>
#include <QDateTime>
#include <QEvent>
#include <QFileDialog>
#include <QFocusEvent>
#include <QFontMetricsF>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QPointF>
#include <QPointer>
#include <QStringList>
#include <QTextDocument>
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
		case 15: case 16: case 17: case 18:   // 波浪线 / 箭头 / 原位改写 / 自由文本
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
	if (m_tool == 14)
		setCursor(Qt::IBeamCursor);
	else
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
	if (m_tool == 14) {
		// INLINE_TEXT：单击文字行即就地进入编辑态（WPS 式双击/单击一致）
		// 单击 = 选中命中词（局部改字）；按住 Ctrl = 选中整行（整行重排 + 段落回流）
		beginInlineEdit(hit, (event->modifiers() & Qt::ControlModifier) != 0);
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
		// 脱敏工具下"单击"= 按关键词脱敏入口（与 Electron 壳同交互）：发出空 rect 交给宿主
		if (m_tool == 5) {
			m_hasRedact = false;
			m_redactPage = -1;
			m_redactRect = QRectF();
			emit redactionReady(m_active.page, QRectF());
		}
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
	} else if (m_tool == 2 || m_tool == 3 || m_tool == 4 || m_tool == 15) {
		// 15 = 波浪线（markup kind 3）；2/3/4 = 高亮/下划线/删除线
		const int kind = (m_tool == 2) ? 0 : (m_tool == 3 ? 1 : (m_tool == 4 ? 2 : 3));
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
	} else if (m_tool == 9 || m_tool == 10 || m_tool == 11 || m_tool == 16) {
		// 16 = 箭头（shape 1）；9/10/11 = 直线/矩形/椭圆
		const int shape = (m_tool == 9) ? 0 : (m_tool == 16 ? 1 : (m_tool == 10 ? 2 : 3));
		QRectF box = pageRect;
		if (shape == 0 || shape == 1) {
			if (box.width() < 1.0) box.setWidth(1.0);
			if (box.height() < 1.0) box.setHeight(1.0);
		}
		if (!m_backend->addShape(m_active.page, shape, box, m_style, err)) {
			reportError(err.isEmpty() ? QStringLiteral("添加形状失败") : err);
		}
	} else if (m_tool == 17) {
		// REWRITE：框选要改写的文字区域，由宿主弹框输入新内容后执行「删除原文 + 原位叠加」
		emit rewriteReady(m_active.page, pageRect);
	} else if (m_tool == 18) {
		// FREE_TEXT：框选区域后弹出多行输入，直接写成 FreeText 注解（手工外观流，字体自包含）
		bool ok = false;
		const QString text = QInputDialog::getMultiLineText(this, QStringLiteral("添加自由文本"),
															QStringLiteral("文本内容:"), QString(), &ok);
		if (ok && !text.trimmed().isEmpty()) {
			if (!m_backend->addFreeText(m_active.page, pageRect, text.trimmed(), m_style, err)) {
				reportError(err.isEmpty() ? QStringLiteral("添加自由文本失败") : err);
			}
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
	// QTextEdit 是 QAbstractScrollArea：鼠标事件发给 viewport 子控件，两个都要拦
	const bool onEditor = m_textEditor
						  && (watched == m_textEditor || watched == m_textEditor->viewport());
	if (onEditor) {
		// 双击打开就地编辑时，第二下会落在刚创建的输入框上（QTextEdit 双击 = 选中一个词），
		// 会把预选整行塌缩成一个词：开场 300ms 内吞掉鼠标事件并保持全选。
		if (m_inlineMode && m_inlineGuardUntilMs > 0
			&& QDateTime::currentMSecsSinceEpoch() < m_inlineGuardUntilMs
			&& (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease
				|| event->type() == QEvent::MouseButtonDblClick)) {
			if (event->type() != QEvent::MouseButtonPress) m_textEditor->selectAll();
			return true;
		}
		if (event->type() == QEvent::KeyPress) {
			QKeyEvent *ke = static_cast<QKeyEvent *>(event);
			if (ke->key() == Qt::Key_Escape) {
				finishTextEditor(false);
				return true;
			}
			// INLINE_TEXT：回车即提交（与 WPS 就地改字一致）；TEXTBOX 仍用 Ctrl+回车
			const bool submit =
				(m_inlineMode && (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter))
				|| ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
					&& (ke->modifiers() & Qt::ControlModifier));
			if (submit) {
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

void PdfEditOverlay::beginInlineEdit(const PageHit &hit, bool selectLine)
{
	if (!m_preview || !m_backend) return;
	QRectF lineRect;
	QString original;
	double fontPt = 0.0;
	const bool ok = m_backend->lineTextAt(hit.page, hit.pt, lineRect, original, fontPt);
	if (!ok) {
		reportError(QStringLiteral("这里没有可编辑的文字（要新增文字请用文本框工具）"));
		return;
	}
	const QRectF pr = m_preview->pageRectInCanvas(hit.page);
	const double s = m_preview->viewScale();
	if (pr.isEmpty() || s <= 0.0) return;
	finishTextEditor(false);

	m_textPage = hit.page;
	m_textRect = lineRect;
	m_inlineMode = true;
	m_inlineFontPt = fontPt;

	QRectF cr(pr.left() + lineRect.x() * s, pr.top() + lineRect.y() * s,
			  qMax(lineRect.width() * s, 40.0),
			  qMax(lineRect.height() * s, fontPt > 0.0 ? fontPt * s * 1.6 : 22.0));
	m_textEditor = new QTextEdit(this);
	m_textEditor->setGeometry(cr.toAlignedRect());
	m_textEditor->setStyleSheet(QStringLiteral(
		"QTextEdit { background: #FFFFFF; color: #111827; border: 2px solid #4F46E5;"
		" border-radius: 3px; padding: 0px 2px; }"));
	// 与原行同宽：超出即换行（所见即所得，不再横向溢出页面），高度随行数自动增高
	m_textEditor->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
	m_textEditor->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_textEditor->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	QFont f = m_textEditor->font();
	if (fontPt > 0.0) {
		// 页面 1pt 在预览里 = s 个设备像素；QFont 的 pointSize 会再乘 96/72，必须用像素字号才对得上
		f.setPixelSize(qBound(6, qRound(fontPt * s), 400));
	}
	m_textEditor->setFont(f);
	m_textEditor->setPlainText(original);      // 预填原文：Del 清空即删除
	m_textEditor->installEventFilter(this);
	m_textEditor->viewport()->installEventFilter(this);
	m_textEditor->show();
	m_textEditor->setFocus(Qt::OtherFocusReason);
	m_inlineGuardUntilMs = QDateTime::currentMSecsSinceEpoch() + 300;
	// 选区：Ctrl 单击 = 整行；否则选中命中词（局部改字）。编辑器始终携带整行文本，
	// 真正改动的区间由内核差异比对定位（未改动的字原样保留）。
	if (selectLine || original.isEmpty()) {
		m_textEditor->selectAll();
	} else {
		const QFontMetricsF fm(m_textEditor->font());
		const double totalW = fm.horizontalAdvance(original);
		const double relFrac = lineRect.width() > 0.0
								   ? qBound(0.0, (hit.pt.x() - lineRect.x()) / lineRect.width(), 1.0)
								   : 0.0;
		const double targetX = relFrac * totalW;
		int idx = 0;
		double acc = 0.0;
		for (; idx < original.size(); ++idx) {
			const double w = fm.horizontalAdvance(original.at(idx));
			if (acc + w * 0.5 >= targetX) break;
			acc += w;
		}
		idx = qBound(0, idx, original.size() - 1);
		const QChar hitCh = original.at(idx);
		if (hitCh.isSpace()) {
			// 点在空白处不整行全选，只把光标放到该位置，避免误触整行替换
			QTextCursor cur = m_textEditor->textCursor();
			cur.setPosition(qMin(idx + 1, original.size()));
			m_textEditor->setTextCursor(cur);
		} else {
			int s0 = idx;
			int e0 = idx + 1;
			while (s0 > 0 && !original.at(s0 - 1).isSpace()) --s0;
			while (e0 < original.size() && !original.at(e0).isSpace()) ++e0;
			QTextCursor cur = m_textEditor->textCursor();
			cur.setPosition(s0);
			cur.setPosition(e0, QTextCursor::KeepAnchor);
			m_textEditor->setTextCursor(cur);
		}
	}
	// 输入增删时按排版后的文档高度增高/回落（宽度固定为原行宽度）
	const QPointer<QTextEdit> guard(m_textEditor);
	const int minH = cr.height();
	connect(m_textEditor->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
			this, [this, guard, minH](const QSizeF &size) {
				QTextEdit *ed = guard.data();
				if (!ed || ed != m_textEditor) return;
				const int need = qCeil(size.height()) + 2 * ed->frameWidth() + 4;
				QRect g = ed->geometry();
				const int h = qMax(minH, need);
				if (h != g.height()) ed->setGeometry(g.x(), g.y(), g.width(), h);
			});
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
	QString text = editor->toPlainText();
	if (m_inlineMode)
		text = text.replace(QLatin1Char('\n'), QLatin1Char(' '));   // 行内编辑保留首尾空格，避免 diff 误判改动区间
	else
		text = text.trimmed();
	const int page = m_textPage;
	const QRectF rect = m_textRect;
	const bool inlineMode = m_inlineMode;
	const double fontPt = m_inlineFontPt;
	m_inlineMode = false;
	m_inlineFontPt = 0.0;
	editor->hide();
	editor->deleteLater();

	if (commit && m_backend && page >= 0) {
		QString err;
		if (inlineMode) {
			// 空文本 = 只删除原行内容；非空 = 透明删除 + 原位覆盖（1 步撤销）
			if (!m_backend->commitInlineText(page, rect, text, fontPt, err)) {
				reportError(err.isEmpty() ? QStringLiteral("就地编辑失败") : err);
			}
		} else if (!text.isEmpty()) {
			if (!m_backend->addTextBox(page, rect, text, m_style, err)) {
				reportError(err.isEmpty() ? QStringLiteral("添加文本框失败") : err);
			}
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
