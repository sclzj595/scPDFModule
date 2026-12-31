#ifndef PDF_EDIT_GEOMETRY_H
#define PDF_EDIT_GEOMETRY_H

// v3 编辑内核：几何/坐标辅助（仅 src/Edit 内部使用，header-only）
// @author  lzj  2026-12-31
//
// MuPDF 1.28 的 pdf_annot_* 读写接口统一使用页面显示坐标（fitz page space：
// 左上原点、y 向下、已含 /Rotate 与 CropBox），与 scChatPdfEditApi.h 的
// PdfEditRect / PdfEditQuad 口径一致，因此创建注解时直接把 API 坐标交给
// MuPDF 即可，无需再手算矩阵；只有 ListAnnotations 读取原始 /Rect（PDF 用户
// 空间）时需要 pdf_page_transform 转成显示坐标。

#include "scChatPdfEditApi.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cmath>

namespace scpdf {
namespace geom {

// MSVC 宿主直接引用 MinGW libmupdf.dll 导出的 FZ_DATA 常量（fz_identity/fz_empty_rect 等）
// 会读到垃圾浮点（见 MuPdfDocument.cpp 的 kUnitMatrix 说明），统一改用本地构造的等价常量。
inline fz_matrix identityMatrix()
{
	fz_matrix m;
	m.a = 1.0f;
	m.b = 0.0f;
	m.c = 0.0f;
	m.d = 1.0f;
	m.e = 0.0f;
	m.f = 0.0f;
	return m;
}

inline fz_rect emptyRect() { return fz_make_rect(0.0f, 0.0f, 0.0f, 0.0f); }

inline bool finite(double v) { return std::isfinite(v); }

inline bool pointValid(const PdfEditPoint &p)
{
	return finite(p.x) && finite(p.y);
}

inline bool rectValid(const PdfEditRect &r)
{
	return finite(r.x) && finite(r.y) && finite(r.w) && finite(r.h);
}

inline bool quadValid(const PdfEditQuad &q)
{
	return pointValid(q.ul) && pointValid(q.ur) && pointValid(q.ll) && pointValid(q.lr);
}

inline fz_point toFzPoint(const PdfEditPoint &p)
{
	fz_point out;
	out.x = static_cast<float>(p.x);
	out.y = static_cast<float>(p.y);
	return out;
}

inline fz_rect toFzRect(const PdfEditRect &r)
{
	return fz_make_rect(static_cast<float>(r.x), static_cast<float>(r.y), static_cast<float>(r.x + r.w), static_cast<float>(r.y + r.h));
}

inline fz_quad toFzQuad(const PdfEditQuad &q)
{
	fz_quad out;
	out.ul = toFzPoint(q.ul);
	out.ur = toFzPoint(q.ur);
	out.ll = toFzPoint(q.ll);
	out.lr = toFzPoint(q.lr);
	return out;
}

inline PdfEditPoint fromFzPoint(const fz_point &p)
{
	PdfEditPoint out;
	out.x = p.x;
	out.y = p.y;
	return out;
}

inline PdfEditRect fromFzRect(const fz_rect &r)
{
	PdfEditRect out;
	out.x = r.x0;
	out.y = r.y0;
	out.w = r.x1 - r.x0;
	out.h = r.y1 - r.y0;
	return out;
}

inline PdfEditQuad fromFzQuad(const fz_quad &q)
{
	PdfEditQuad out;
	out.ul = fromFzPoint(q.ul);
	out.ur = fromFzPoint(q.ur);
	out.ll = fromFzPoint(q.ll);
	out.lr = fromFzPoint(q.lr);
	return out;
}

// 文本行聚合用：坐标轴对齐 quad（ul/ur 在上边，ll/lr 在下边）
inline PdfEditQuad axisAlignedQuad(float x0, float y0, float x1, float y1)
{
	PdfEditQuad q;
	q.ul.x = x0; q.ul.y = y0;
	q.ur.x = x1; q.ur.y = y0;
	q.ll.x = x0; q.ll.y = y1;
	q.lr.x = x1; q.lr.y = y1;
	return q;
}

inline fz_rect quadBounds(const fz_quad &q)
{
	const float x0 = std::min(std::min(q.ul.x, q.ur.x), std::min(q.ll.x, q.lr.x));
	const float y0 = std::min(std::min(q.ul.y, q.ur.y), std::min(q.ll.y, q.lr.y));
	const float x1 = std::max(std::max(q.ul.x, q.ur.x), std::max(q.ll.x, q.lr.x));
	const float y1 = std::max(std::max(q.ul.y, q.ur.y), std::max(q.ll.y, q.lr.y));
	return fz_make_rect(x0, y0, x1, y1);
}

} // namespace geom
} // namespace scpdf

#endif // PDF_EDIT_GEOMETRY_H
