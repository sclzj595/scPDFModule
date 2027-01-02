#include "PdfEditOverlayBridge.h"

#include "PdfEditSession.h"

namespace scpdf {

namespace {

PdfEditRect toEditRect(const QRectF &r)
{
	PdfEditRect out;
	out.x = r.x();
	out.y = r.y();
	out.w = r.width();
	out.h = r.height();
	return out;
}

} // namespace

PdfEditSessionOverlayBackend::PdfEditSessionOverlayBackend(PdfEditSession *session)
	: m_session(session)
{
}

PdfEditSessionOverlayBackend::~PdfEditSessionOverlayBackend() = default;

bool PdfEditSessionOverlayBackend::hasDocument() const
{
	return m_session && m_session->valid();
}

QVector<PdfEditQuad> PdfEditSessionOverlayBackend::textQuadsInRect(int page, const QRectF &rect)
{
	QVector<PdfEditQuad> quads;
	if (!m_session || !m_session->valid()) return quads;
	const PdfEditRect r = toEditRect(rect);
	QString err;
	m_session->textQuadsInRects(page, &r, 1, quads, err);
	return quads;
}

bool PdfEditSessionOverlayBackend::addTextMarkup(int page, const QVector<PdfEditQuad> &quads,
												 int kind, const PdfEditAnnotStyle &style, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	if (quads.isEmpty()) {
		err = QStringLiteral("选区没有文字");
		return false;
	}
	return m_session->addTextMarkup(page, quads.constData(), quads.size(), kind, &style, err);
}

bool PdfEditSessionOverlayBackend::addTextAnnot(int page, const QPointF &at, const QString &text,
												const PdfEditAnnotStyle &style, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	PdfEditPoint pt;
	pt.x = at.x();
	pt.y = at.y();
	return m_session->addTextAnnot(page, pt, text, &style, err);
}

bool PdfEditSessionOverlayBackend::addInk(int page, const QVector<QPointF> &points,
										  const PdfEditAnnotStyle &style, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	if (points.size() < 2) {
		err = QStringLiteral("手绘点数不足");
		return false;
	}
	QVector<PdfEditPoint> pts;
	pts.reserve(points.size());
	for (const QPointF &p : points) {
		PdfEditPoint ep;
		ep.x = p.x();
		ep.y = p.y();
		pts.append(ep);
	}
	int starts[1] = { 0 };
	return m_session->addInk(page, pts.constData(), pts.size(), starts, 1, &style, err);
}

bool PdfEditSessionOverlayBackend::addShape(int page, int shape, const QRectF &rect,
											const PdfEditAnnotStyle &style, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->addShape(page, shape, toEditRect(rect), &style, err);
}

bool PdfEditSessionOverlayBackend::addTextBox(int page, const QRectF &rect, const QString &text,
											  const PdfEditAnnotStyle &style, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	PdfEditTextStyle ts;
	ts.h.structSize = static_cast<int>(sizeof(PdfEditTextStyle));
	ts.h.version = PDF_EDIT_API_VERSION;
	// M6 复审：不再固定内置字体/丢粗体；透传 SetTool 传入的字体请求与 bold
	ts.fontPath = style.fontPath;
	ts.fontSizePt = style.fontSizePt > 0.0 ? style.fontSizePt : 12.0;
	ts.color = style.color;
	ts.bold = style.bold ? 1 : 0;
	ts.alignment = style.alignment;
	ts.lineHeight = 1.2;
	ts.opacity = style.opacity > 0.0 ? style.opacity : 1.0;
	ts.autoWrap = 1;
	ts.backgroundRgb = -1;
	return m_session->addTextBox(page, toEditRect(rect), text, &ts, err);
}

bool PdfEditSessionOverlayBackend::addFreeText(int page, const QRectF &rect, const QString &text,
											   const PdfEditAnnotStyle &style, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->addFreeText(page, toEditRect(rect), text, &style, err);
}

bool PdfEditSessionOverlayBackend::addImage(int page, const QRectF &rect, const QString &filePath,
											double opacity, int keepAspect, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->addImage(page, toEditRect(rect), filePath, opacity, keepAspect, err);
}

bool PdfEditSessionOverlayBackend::findFormFieldAt(int page, const QPointF &pt, QString &name,
												   QString &value, int &type, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	err.clear();
	// 按真实 widget 矩形逐页命中（同名跨页字段/单选组不能用列表里合并后的 bbox 判定）
	const FormHitStatus st = m_session->findFormFieldAt(page, pt.x(), pt.y(), name, value, type, err);
	if (st == FormHitOk) return true;
	if (st == FormHitReadOnly) {
		err = QStringLiteral("字段为只读");
	} else if (st == FormHitSignature) {
		err = QStringLiteral("签名域暂不支持直接填写");
	} else if (st == FormHitError && err.isEmpty()) {
		err = QStringLiteral("查询表单字段失败");
	}
	// FormHitNone 时 err 保持为空（点击空白处不弹错误）
	return false;
}

bool PdfEditSessionOverlayBackend::formFieldOptions(const QString &name, QVector<QString> &options,
													QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->formFieldOptions(name, options, err);
}

void PdfEditSessionOverlayBackend::notifySelectionChanged()
{
	if (m_session && m_session->valid()) m_session->markSelectionChanged();
}

bool PdfEditSessionOverlayBackend::formFieldDisplayValue(const QString &name, const QString &rawValue,
														 QString &display, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->formFieldDisplayValue(name, rawValue, display, err);
}

bool PdfEditSessionOverlayBackend::setFormFieldValue(const QString &name, const QString &value, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->setFormFieldValue(name, value, err);
}

bool PdfEditSessionOverlayBackend::commitInlineText(int page, const QRectF &rect,
												   const QString &text, double fontSizePt, QString &err)
{
	(void)fontSizePt;   // 字号/字色/换行已下沉到内核 PdfEditSession::commitInlineText，两壳同源
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->commitInlineText(page, toEditRect(rect), text, err);
}

bool PdfEditSessionOverlayBackend::lineTextAt(int page, const QPointF &pt, QRectF &lineRect,
											  QString &text, double &fontSizePt)
{
	lineRect = QRectF();
	text.clear();
	fontSizePt = 0.0;
	if (!m_session || !m_session->valid()) return false;

	QVector<PdfEditQuad> quads;
	QString e;
	if (!m_session->textQuadsInRects(page, nullptr, 0, quads, e)) return false;

	bool found = false;
	double bestArea = 0.0;
	QRectF best;
	const double tol = 2.0;   // pt：允许点在字形框边缘外一点点
	for (const PdfEditQuad &q : quads) {
		const double x0 = qMin(qMin(q.ul.x, q.ur.x), qMin(q.ll.x, q.lr.x));
		const double x1 = qMax(qMax(q.ul.x, q.ur.x), qMax(q.ll.x, q.lr.x));
		const double y0 = qMin(qMin(q.ul.y, q.ur.y), qMin(q.ll.y, q.lr.y));
		const double y1 = qMax(qMax(q.ul.y, q.ur.y), qMax(q.ll.y, q.lr.y));
		if (pt.x() < x0 - tol || pt.x() > x1 + tol || pt.y() < y0 - tol || pt.y() > y1 + tol)
			continue;
		const double area = (x1 - x0) * (y1 - y0);
		if (!found || area < bestArea) {
			found = true;
			bestArea = area;
			best = QRectF(x0, y0, x1 - x0, y1 - y0);
		}
	}
	if (!found) return false;

	const PdfEditRect r = toEditRect(best);
	QString te;
	if (!m_session->textInRect(page, &r, text, te) || text.isEmpty()) return false;
	lineRect = best;
	// 输入框字号跟随原文真实字号（估算值只作兜底）
	PdfEditSession::TextMetrics metrics;
	QString me;
	if (m_session->textMetricsInRect(page, &r, metrics, me) && metrics.fontSizePt > 0.0)
		fontSizePt = qBound(4.0, metrics.fontSizePt, 300.0);
	else
		fontSizePt = qBound(4.0, best.height() * 0.8, 300.0);
	return true;
}

} // namespace scpdf
