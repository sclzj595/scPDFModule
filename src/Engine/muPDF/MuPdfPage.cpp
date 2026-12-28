#include "MuPdfPage.h"
#include "MuPdfErrorMap.h"

#include <mupdf/fitz.h>

#include <QPointF>

namespace scpdf {

MuPdfPage::MuPdfPage(fz_context *ctx, fz_page *page) noexcept : m_ctx(ctx), m_page(page)
{
}

MuPdfPage::~MuPdfPage()
{
	if (m_page) fz_drop_page(m_ctx, m_page);
}

MuPdfPage::MuPdfPage(MuPdfPage &&other) noexcept
{
	m_ctx = other.m_ctx;
	m_page = other.m_page;
	other.m_ctx = nullptr;
	other.m_page = nullptr;
}

MuPdfPage &MuPdfPage::operator=(MuPdfPage &&other) noexcept
{
	// TODO: 在此处插入 return 语句
	if (this != &other)
	{
		if (m_page) fz_drop_page(m_ctx, m_page);
		m_ctx = other.m_ctx;
		m_page = other.m_page;
		other.m_ctx = nullptr;
		other.m_page = nullptr;
	}
	return *this;
}

bool MuPdfPage::boundsPt(QRectF &out, PdfError &err) const
{
	out = QRectF();
	if (!m_ctx || !m_page) {
		err = muPdfError(PdfErrorCode::NotOpen, QStringLiteral("Page 未加载"));
		return false;
	}
	fz_rect r = {};
	int failed = 0;
	fz_try(m_ctx) {
		r = fz_bound_page(m_ctx, m_page);
	} fz_catch(m_ctx) {
		failed = 1;
		err = caughtMuPdfError(m_ctx, PdfErrorCode::RenderFailed, "bounds");
	}
	if (failed) 	return false;
	out = QRectF(QPointF(r.x0, r.y0), QPointF(r.x1, r.y1));
	return true;
}

}  // namespace scpdf