#ifndef PDF_EDIT_RENDER_OPS_H
#define PDF_EDIT_RENDER_OPS_H

/// v3 编辑内核 M6：编辑会话工作副本渲染（RGBA8888）
/// @author  lzj  2026-12-31
//
// 不依赖 Qt（只用 C++ 标准库 + MuPDF），输出 malloc 缓冲由桥接层用 PdfView_FreeImage 释放。
// page 为 0-based（与 Edit API 一致）；flags: bit0=含注释 bit1=抗锯齿。

#include <string>

struct fz_context;
struct pdf_document;

namespace scpdf {

struct EditRenderBuffer {
	unsigned char *data = nullptr;
	int width = 0;
	int height = 0;
	int stride = 0;
};

bool pdfEditRenderPageRGBA(fz_context *ctx, pdf_document *doc, int page,
						   int widthPx, int heightPx, int flags,
						   EditRenderBuffer &out, std::string &err);

} // namespace scpdf

#endif // PDF_EDIT_RENDER_OPS_H
