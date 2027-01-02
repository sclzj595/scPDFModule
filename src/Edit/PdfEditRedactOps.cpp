#include "PdfEditRedactOps.h"

#include "PdfEditOverlayOps.h"
#include "PdfEditRedactDeep.h"
#include "PdfEditGeometry.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <cmath>
#include <cstddef>
#include <cstdio>

namespace scpdf {

bool normalizeRedactOptions(const PdfEditRedactOptions *in, PdfEditRedactOptions &out)
{
	out = PdfEditRedactOptions{};
	out.h.structSize = static_cast<int>(sizeof(PdfEditRedactOptions));
	out.h.version = PDF_EDIT_API_VERSION;
	out.fillRgb = 0x000000;
	out.removeMetadata = 0;
	out.fill = 1;
	if (!in) return true;

	// 尾部追加 fillRgb removeMetadata 必须fill  缺省 fill 1
	const int sz = in->h.structSize;
	if (sz < static_cast<int>(offsetof(PdfEditRedactOptions, removeMetadata) + sizeof(int))) return false;
	out.fillRgb = in->fillRgb & 0xFFFFFF;
	out.removeMetadata = (in->removeMetadata != 0) ? 1 : 0;
	if (sz >= static_cast<int>(offsetof(PdfEditRedactOptions, fill) + sizeof(int)))  out.fill = (in->fill != 0) ? 1 : 0;
	return true;
}

bool normalizeOptimizeOptions(const PdfEditOptimizeOptions *in, PdfEditOptimizeOptions &out)
{
	out = PdfEditOptimizeOptions{};
	out.h.structSize = static_cast<int>(sizeof(PdfEditOptimizeOptions));
	out.h.version = PDF_EDIT_API_VERSION;
	out.maxImageDpi = 0;
	out.jpegQuality = 0;
	out.removeMetadata = 0;
	if (!in) return true;
	if (in->h.structSize < static_cast<int>(sizeof(PdfEditOptimizeOptions))) return false;
	out = *in;
	out.h.structSize = static_cast<int>(sizeof(PdfEditOptimizeOptions));
	out.h.version = PDF_EDIT_API_VERSION;
	if (out.maxImageDpi < 0 || out.maxImageDpi > 2400) return false;
	if (out.jpegQuality < 0 || out.jpegQuality > 100) return false;
	out.removeMetadata = (out.removeMetadata != 0) ? 1 : 0;
	return true;
}

bool clearDocumentMetadata(fz_context *ctx, pdf_document *doc, std::string &err)
{
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		pdf_obj *trailer = pdf_trailer(ctx, doc);
		if (pdf_is_dict(ctx, trailer)) {
			pdf_dict_del(ctx, trailer, PDF_NAME(Info));
			pdf_obj *root = pdf_dict_get(ctx, trailer, PDF_NAME(Root));
			if (pdf_is_dict(ctx, root)) {
				pdf_dict_del(ctx, root, PDF_NAME(Metadata));
			}
		}
	}
	fz_catch(ctx) {
		failed = 1;
		const char *m = fz_caught_message(ctx);
		if (m) msg = m;
	}
	if (failed) {
		err = msg.empty() ? "清理元数据失败" : msg;
		return false;
	}
	return true;
}

bool optimizeDocumentImages(fz_context *ctx, pdf_document *doc, int maxImageDpi, int jpegQuality, std::string &err)
{
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (maxImageDpi <= 0 && jpegQuality <= 0) return true;

	// 质量串生命周期必须覆盖 pdf_rewrite_images 调用（options 里存的是裸指针）
	char quality[16] = { 0 };
	if (jpegQuality > 0) std::snprintf(quality, sizeof(quality), "%d", jpegQuality);

	pdf_image_rewriter_options o = {};
	if (maxImageDpi > 0) {
		// 仅当页面有效 DPI 超过 maxImageDpi 时等比缩到 maxImageDpi；
		// bitonal（1-bit 蒙版/传真扫描件）不降采样、不重编码（保护 /Mask 与掩码语义）
		o.color_lossy_image_subsample_threshold = maxImageDpi;
		o.color_lossy_image_subsample_to = maxImageDpi;
		o.color_lossless_image_subsample_threshold = maxImageDpi;
		o.color_lossless_image_subsample_to = maxImageDpi;
		o.gray_lossy_image_subsample_threshold = maxImageDpi;
		o.gray_lossy_image_subsample_to = maxImageDpi;
		o.gray_lossless_image_subsample_threshold = maxImageDpi;
		o.gray_lossless_image_subsample_to = maxImageDpi;
	}
	if (jpegQuality > 0) {
		// 有损图（JPEG / JPEG2000 / JPEG-XR 等）按 jpegQuality 重编 JPEG；
		// 无损图（Flate/PNG 类，多为文字截图）保持 Flate 无损、不转 JPEG；
		// 带 /SMask 的透明图：主图可重编，MuPDF 原样保留 oldimg->mask（不丢透明）
		o.color_lossy_image_recompress_method = FZ_RECOMPRESS_JPEG;
		o.color_lossy_image_recompress_quality = quality;
		o.gray_lossy_image_recompress_method = FZ_RECOMPRESS_JPEG;
		o.gray_lossy_image_recompress_quality = quality;
		o.color_lossless_image_recompress_method = FZ_RECOMPRESS_LOSSLESS;
		o.color_lossless_image_recompress_quality = quality;
		o.gray_lossless_image_recompress_method = FZ_RECOMPRESS_LOSSLESS;
		o.gray_lossless_image_recompress_quality = quality;
	} else {
		// 只降采样：有损保持原编码（SAME），无损走 Flate
		o.color_lossy_image_recompress_method = FZ_RECOMPRESS_SAME;
		o.gray_lossy_image_recompress_method = FZ_RECOMPRESS_SAME;
		o.color_lossless_image_recompress_method = FZ_RECOMPRESS_LOSSLESS;
		o.gray_lossless_image_recompress_method = FZ_RECOMPRESS_LOSSLESS;
	}
	// 0 = FZ_RECOMPRESS_WHEN_SMALLER：仅新图更小时才替换（不会把体积压大）
	o.recompress_when = FZ_RECOMPRESS_WHEN_SMALLER;

	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		pdf_rewrite_images(ctx, doc, &o);
	}
	fz_catch(ctx) {
		failed = 1;
		const char *m = fz_caught_message(ctx);
		if (m) msg = m;
	}
	if (failed) {
		err = msg.empty() ? "图片优化失败" : msg;
		return false;
	}
	return true;
}

namespace {
// 在已经加载的page上  为单个mark  创建 Redact  立刻应用
bool applyRedactMark(fz_context *ctx, pdf_page *pg, const RedactMark &m, std::string &err)
{
	int failed = 0;
	std::string msg;
	pdf_annot *annot = nullptr;
	fz_var(annot);
	fz_try(ctx) {
		annot = pdf_create_annot(ctx, pg, PDF_ANNOT_REDACT);
		if (!annot) failed = 1; 
		else {
			if (m.isQuad) {
				const fz_quad q = geom::toFzQuad(m.quad);
				pdf_set_annot_rect(ctx, annot, geom::quadBounds(q));
				pdf_set_annot_quad_points(ctx, annot, 1, &q);
			} else pdf_set_annot_rect(ctx, annot, geom::toFzRect(m.rect));

			pdf_redact_options ropt = { 0, PDF_REDACT_IMAGE_PIXELS, PDF_REDACT_LINE_ART_REMOVE_IF_COVERED, PDF_REDACT_TEXT_REMOVE };
			pdf_apply_redaction(ctx, annot, &ropt);
		}
	}
	fz_always(ctx) {
		// pdf_apply_redaction 已把注解从页上移除；pdf_create_annot 返回的调用方引用仍需释放
		if (annot) pdf_drop_annot(ctx, annot);
		annot = nullptr;
	}
	fz_catch(ctx) {
		failed = 1;
		const char *m = fz_caught_message(ctx);
		if (m) msg = m;
	}
	if (failed) {
		err = msg.empty() ? "脱敏应用失败" : msg;
		return false;
	}
	return true;
}

} // namespace 

bool redactDocumentPages(fz_context *ctx, pdf_document *doc, const std::vector<RedactPagePlan> &pages, int fillRgb, int fill, int removeMetadata, const char *stage, const std::function<int(int, int, const char *)> prog, bool &cancelled, std::string &err)
{
	cancelled = false;
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	const char* st = stage ? stage : "redact";

	int pageCount = 0;
	bool countFailed = false;
	std::string countMsg;
	fz_try(ctx) {
		pageCount = pdf_count_pages(ctx, doc);
	}
	fz_catch(ctx) {
		countFailed = true;
		const char *m = fz_caught_message(ctx);
		if (m) countMsg = m;
	}
	if (countFailed) {
		err = countMsg.empty() ? "获取文档页数失败" : countMsg;
		return false;
	}

	// 收尾检查点 
	int total = 1;   // +1 = 收尾检查点
	for (const RedactPagePlan &p : pages) total += static_cast<int>(p.marks.size());
	int done = 0;
	if (prog && prog(done, total, st) != 0) {
		cancelled = true;
		return false;
	}

	struct FillItem { int page; std::vector<OverlayPolygon> polys; };
	std::vector<FillItem> fills;

	for (const RedactPagePlan &p : pages) {
		if (p.marks.empty()) continue;
		if (p.page < 0 || p.page >= pageCount) {
			err = "脱敏页号越界";
			return false;
		}

		// 深层过滤（脱敏前）：软蒙版 Form / Tiling Pattern 内容流。
		// 必须在页面内容脱敏前扫描：脱敏会移除被覆盖的 scn/gs 使用点，届时将无法
		// 定位这些资源流并把脱敏区映射进其坐标空间（保存文件会残留明文）。
		if (!redactDeepPre(ctx, doc, p.page, p.marks, err)) return false;

		pdf_page *pg = nullptr;
		int failed = 0;
		std::string msg;
		fz_var(pg);
		fz_try(ctx) { pg = pdf_load_page(ctx, doc, p.page); }
		fz_catch(ctx) { failed = 1; const char *m = fz_caught_message(ctx); if (m) msg = m; }
		if (failed || !pg) {
			err = msg.empty() ? "加载脱敏页失败" : msg;
			return false;
		}

		for (const RedactMark &m : p.marks) {
			if (prog && prog(done, total, st) != 0) {
				cancelled = true;
				break;
			}
			if (!applyRedactMark(ctx, pg, m, msg)) {
				failed = 1;
				err = msg;
				break;
			}
			++done;
		}
		if (pg) fz_drop_page(ctx, reinterpret_cast<fz_page *>(pg));
		if (cancelled) return false;
		if (failed) {
			if (err.empty()) err = "脱敏应用失败";
			return false;
		}

		// 深层过滤（脱敏后）：Type3 未显示字符的 CharProcs（基于脱敏后的内容使用情况）
		if (!redactDeepPost(ctx, doc, p.page, p.marks, err)) return false;

		// 收集本页填充色块：全部脱敏完成后再叠加，避免新色块被后续脱敏过滤误删
		if (fill) {
			FillItem fi;
			fi.page = p.page;
			fi.polys.reserve(p.marks.size());
			for (const RedactMark &m : p.marks) {
				OverlayPolygon poly;
				if (m.isQuad)  poly.xy = { m.quad.ul.x, m.quad.ul.y, m.quad.ur.x, m.quad.ur.y, m.quad.lr.x, m.quad.lr.y, m.quad.ll.x, m.quad.ll.y };
				else {
					const double x0 = m.rect.x;
					const double y0 = m.rect.y;
					const double x1 = m.rect.x + m.rect.w;
					const double y1 = m.rect.y + m.rect.h;
					poly.xy = { x0, y0, x1, y0, x1, y1, x0, y1 };
				}
				fi.polys.push_back(std::move(poly));
			}
			fills.push_back(std::move(fi));
		}
	}

	if (removeMetadata) 	if (!clearDocumentMetadata(ctx, doc, err)) return false;
	for (const FillItem &fi : fills) {
		if (!overlayFillPolygons(ctx, doc, fi.page, fi.polys, static_cast<unsigned int>(fillRgb & 0xFFFFFF), err)) {
			return false;
		}
	}
	if (prog && prog(total, total, st) != 0) {
		cancelled = true;
		return false;
	}
	return true;
}

} // namespace scpdf