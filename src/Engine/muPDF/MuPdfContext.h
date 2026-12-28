#ifndef PDF_MUPDF_CONTEXT_H
#define PDF_MUPDF_CONTEXT_H

#include "IPdfDocument.h"

struct fz_context;

namespace scpdf {
	
/// @brief fz_context的包装  RAII
// 一个实例只在一个线程: MuPdfDocument 内部持有一个，
// 跟着文档在同一个线程创建、使用、销毁。
class MuPdfContext {
public:
	explicit MuPdfContext(std::size_t storeBytes = 64u * 1024u * 1024u, int aaLevel = 8) noexcept;
	~MuPdfContext();

	// 不支持复制和赋值
	MuPdfContext(const MuPdfContext &) = delete;
    MuPdfContext &operator=(const MuPdfContext &) = delete;
    MuPdfContext(MuPdfContext &&other) noexcept;
    MuPdfContext &operator=(MuPdfContext &&other) noexcept;

	// Func 
	/// @brief 获取fz_context指针
	/// @return fz_context指针
	fz_context *get() const noexcept { return m_ctx; };
	bool valid() const noexcept { return m_ctx != nullptr; };

private:
	fz_context *m_ctx = nullptr;

};

}  // namespace scpdf

#endif  // PDF_MUPDF_CONTEXT_H