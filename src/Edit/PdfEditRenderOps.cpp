#include "PdfEditRenderOps.h"
#include "PdfEditGeometry.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <cstdlib>
#include <cstring>

namespace scpdf {

namespace {
constexpr int kEditRenderMaxSide = 8192;
constexpr long long kEditRenderMaxPixels = 64LL * 1024 * 1024;
}

bool pdfEditRenderPageRGBA(fz_context *ctx, pdf_document *doc, int page,
						   int widthPx, int heightPx, int flags,
						   EditRenderBuffer &out, std::string &err)
{
	out = EditRenderBuffer{};
	err.clear();
	if (!ctx || !doc) {
		err = "渲染参数非法";
		return false;
	}
	if (widthPx <= 0 || heightPx <= 0 || widthPx > kEditRenderMaxSide || heightPx > kEditRenderMaxSide ||
		static_cast<long long>(widthPx) * static_cast<long long>(heightPx) > kEditRenderMaxPixels) {
		err = "渲染尺寸非法（单边上限 8192px、总像素上限 64M）";
		return false;
	}

	int pages = 0;
	int failed = 0;
	fz_try(ctx) {
		pages = pdf_count_pages(ctx, doc);
	}
	fz_catch(ctx) {
		failed = 1;
		err = fz_caught_message(ctx) ? fz_caught_message(ctx) : "读取页数失败";
	}
	if (failed) return false;
	if (page < 0 || page >= pages) {
		err = "page 越界（Edit API 为 0-based）";
		return false;
	}

	pdf_page *pg = nullptr;
	fz_pixmap *pix = nullptr;
	fz_device *dev = nullptr;
	fz_var(pg);
	fz_var(pix);
	fz_var(dev);
	failed = 0;
	const int oldAa = fz_aa_level(ctx);

	fz_try(ctx) {
		pg = pdf_load_page(ctx, doc, page);
		if (!pg) {
			err = "加载页面失败";
			failed = 1;
		} else {
			// 先刷新注解/表单外观，保证渲染看到的是最新编辑结果
			pdf_update_page(ctx, pg);
			const fz_rect bounds = fz_bound_page(ctx, reinterpret_cast<fz_page *>(pg));
			const double bw = static_cast<double>(bounds.x1 - bounds.x0);
			const double bh = static_cast<double>(bounds.y1 - bounds.y0);
			if (bw <= 0.0 || bh <= 0.0) {
				err = "页面尺寸为 0";
				failed = 1;
			} else {
				fz_irect bbox;
				bbox.x0 = 0;
				bbox.y0 = 0;
				bbox.x1 = widthPx;
				bbox.y1 = heightPx;
				// DeviceRGB + alpha：4 分量 RGBA8888，alpha 初始 255 不透明
				pix = fz_new_pixmap_with_bbox(ctx, fz_device_rgb(ctx), bbox, nullptr, 1);
				fz_clear_pixmap_with_value(ctx, pix, 255);

				const double sx = static_cast<double>(widthPx) / bw;
				const double sy = static_cast<double>(heightPx) / bh;
				fz_matrix ctm;
				ctm.a = static_cast<float>(sx);
				ctm.b = 0.0f;
				ctm.c = 0.0f;
				ctm.d = static_cast<float>(sy);
				ctm.e = static_cast<float>(-static_cast<double>(bounds.x0) * sx);
				ctm.f = static_cast<float>(-static_cast<double>(bounds.y0) * sy);

				fz_set_aa_level(ctx, (flags & 2) ? 8 : 0);
				dev = fz_new_draw_device(ctx, ctm, pix);
				if (flags & 1) {
					fz_run_page(ctx, reinterpret_cast<fz_page *>(pg), dev, geom::identityMatrix(), nullptr);
				} else {
					fz_run_page_contents(ctx, reinterpret_cast<fz_page *>(pg), dev, geom::identityMatrix(), nullptr);
				}
				fz_close_device(ctx, dev);
			}
		}
	}
	fz_always(ctx) {
		if (dev) {
			fz_drop_device(ctx, dev);
			dev = nullptr;
		}
		// M6 复审：恢复调用前的抗锯齿级别，避免污染同一 fz_context 的后续渲染
		fz_set_aa_level(ctx, oldAa);
	}
	fz_catch(ctx) {
		failed = 1;
		const char *m = fz_caught_message(ctx);
		err = m ? m : "渲染页面失败";
	}
	if (pg) pdf_drop_page(ctx, pg);
	if (failed || !pix) {
		if (pix) fz_drop_pixmap(ctx, pix);
		if (err.empty()) err = "渲染页面失败";
		return false;
	}

	const int w = fz_pixmap_width(ctx, pix);
	const int h = fz_pixmap_height(ctx, pix);
	const int comps = fz_pixmap_components(ctx, pix);
	const int stride = static_cast<int>(pix->stride);
	if (comps != 4 || w <= 0 || h <= 0 || stride < w * 4) {
		fz_drop_pixmap(ctx, pix);
		err = "渲染输出格式异常";
		return false;
	}
	const size_t bytes = static_cast<size_t>(stride) * static_cast<size_t>(h);
	unsigned char *copy = static_cast<unsigned char *>(std::malloc(bytes));
	if (!copy) {
		fz_drop_pixmap(ctx, pix);
		err = "内存不足";
		return false;
	}
	std::memcpy(copy, fz_pixmap_samples(ctx, pix), bytes);
	fz_drop_pixmap(ctx, pix);

	out.data = copy;
	out.width = w;
	out.height = h;
	out.stride = stride;
	return true;
}

} // namespace scpdf
