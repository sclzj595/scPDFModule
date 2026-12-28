#include "MuPdfContext.h"

#include <mupdf/fitz.h>

namespace scpdf {

MuPdfContext::MuPdfContext(std::size_t storeBytes, int aaLevel) noexcept
{
	m_ctx = fz_new_context(nullptr, nullptr, storeBytes);
	if (!m_ctx)		return;

	// 解析器靠这个注册 
	fz_register_document_handlers(m_ctx);
    fz_set_aa_level(m_ctx, aaLevel);
}

MuPdfContext::~MuPdfContext()
{
	if (m_ctx)		fz_drop_context(m_ctx);
}

MuPdfContext::MuPdfContext(MuPdfContext &&other) noexcept : m_ctx(other.m_ctx)
{
	other.m_ctx = nullptr;
}

MuPdfContext &MuPdfContext::operator=(MuPdfContext &&other) noexcept
{
	// TODO: 在此处插入 return 语句
	if (this != &other) {
		if (m_ctx)		fz_drop_context(m_ctx);
		m_ctx = other.m_ctx;
		other.m_ctx = nullptr;
	}
	return *this;
}

}  // namespace scpdf
