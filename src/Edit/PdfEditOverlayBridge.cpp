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
	ts.fontPath = nullptr;
	ts.fontSizePt = style.fontSizePt > 0.0 ? style.fontSizePt : 12.0;
	ts.color = style.color;
	ts.bold = 0;
	ts.alignment = style.alignment;
	ts.lineHeight = 1.2;
	ts.opacity = style.opacity > 0.0 ? style.opacity : 1.0;
	ts.autoWrap = 1;
	ts.backgroundRgb = -1;
	return m_session->addTextBox(page, toEditRect(rect), text, &ts, err);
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
	std::vector<FormFieldRecord> fields;
	if (!m_session->listFormFields(fields, err)) return false;
	for (const FormFieldRecord &f : fields) {
		if (f.page != page && f.page != -1) continue;
		const double x0 = f.x;
		const double y0 = f.y;
		const double x1 = f.x + f.w;
		const double y1 = f.y + f.h;
		if (pt.x() < x0 || pt.x() > x1 || pt.y() < y0 || pt.y() > y1) continue;
		if (f.readOnly) {
			err = QStringLiteral("字段为只读");
			return false;
		}
		if (f.type == 4) {
			err = QStringLiteral("签名域暂不支持直接填写");
			return false;
		}
		name = QString::fromUtf8(f.name.c_str());
		value = QString::fromUtf8(f.value.c_str());
		type = f.type;
		return true;
	}
	err.clear();
	return false;
}

bool PdfEditSessionOverlayBackend::setFormFieldValue(const QString &name, const QString &value, QString &err)
{
	if (!m_session || !m_session->valid()) {
		err = QStringLiteral("会话未打开");
		return false;
	}
	return m_session->setFormFieldValue(name, value, err);
}

} // namespace scpdf
