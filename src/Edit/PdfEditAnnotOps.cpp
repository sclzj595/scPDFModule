#include "PdfEditSession.h"
#include "PdfEditGeometry.h"
#include "PdfEditOverlayOps.h"

#include "muPDF/MuPdfErrorMap.h"

#include <QByteArray>

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

/// 标注操作（M4）
/// @author  lzj  2026-12-31
//
// 坐标口径：MuPDF 1.28 的 pdf_annot_* 读写接口统一使用页面显示坐标（左上原点、
// 已含 /Rotate 与 CropBox），与 C API 的 PdfEditRect/PdfEditQuad 一致；只有
// ListAnnotations 读原始 /Rect（PDF 用户空间）时用 pdf_page_transform 转显示坐标。
//
// 行为要点（MuPDF 1.28.2 实测）：
//   - 文本标记/Ink/Line 不能用 pdf_set_annot_rect 设 Rect（会抛 "have no Rect
//     property"），由 pdf_update_annot 生成 appearance 时按 QuadPoints/InkList/L
//     反算并写回 /Rect；
//   - pdf_update_annot 必须在创建注解的同一个 pdf_page 实例上、改完属性立刻调用，
//     否则重新 load 页面后脏标记丢失，保存时没有 /AP；
//   - 保存/快照序列化前再统一对含注解的页面 pdf_update_page（updateAnnotationAppearances）。

namespace scpdf {

namespace {

enum class AnnotPreset {
	Highlight, Underline, StrikeOut, Squiggly, Note, FreeText, Ink, Shape
};

struct ResolvedStyle {
	float color[3] = {0.0f, 0.0f, 0.0f};
	float interior[3] = {0.0f, 0.0f, 0.0f};
	bool hasInterior = false;
	float strokeWidth = 1.0f;
	float opacity = 1.0f;
	bool dash = false;
	float fontSize = 12.0f;
	int alignment = 0;     // 0 左 1 中 2 右
	int rotateDeg = 0;     // 仅 FreeText：0 = 不写 /Rotate（沿用 MuPDF 跟随页旋转的默认）
};

float clampFloat(double v, float lo, float hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return static_cast<float>(v);
}

ResolvedStyle resolveStyle(const PdfEditAnnotStyle *style, AnnotPreset preset)
{
	ResolvedStyle s;
	switch (preset) {
	case AnnotPreset::Highlight:
		s.color[0] = 1.0f; s.color[1] = 1.0f; s.color[2] = 0.0f; s.opacity = 0.5f;
		break;
	case AnnotPreset::Underline:
	case AnnotPreset::StrikeOut:
	case AnnotPreset::Squiggly:
		s.color[0] = 1.0f; s.color[1] = 0.0f; s.color[2] = 0.0f;
		break;
	case AnnotPreset::Note:
		s.color[0] = 1.0f; s.color[1] = 1.0f; s.color[2] = 0.0f;
		break;
	case AnnotPreset::FreeText:
		s.strokeWidth = 0.0f;   // 默认无边框
		break;
	case AnnotPreset::Ink:
		s.strokeWidth = 2.0f;
		break;
	case AnnotPreset::Shape:
		s.color[0] = 0.1f; s.color[1] = 0.1f; s.color[2] = 0.8f;
		s.strokeWidth = 2.0f;
		break;
	}
	if (!style) return s;

	// color.a == 0 视为“未指定”→ 用默认色；a != 0 只表示已指定，透明度统一由 opacity 控制
	if (style->color.a != 0) {
		s.color[0] = style->color.r / 255.0f;
		s.color[1] = style->color.g / 255.0f;
		s.color[2] = style->color.b / 255.0f;
	}
	// interiorColor.a == 0 表示不填充（形状 / FreeText 背景）
	if (style->interiorColor.a != 0 &&
		(preset == AnnotPreset::Shape || preset == AnnotPreset::FreeText)) {
		s.interior[0] = style->interiorColor.r / 255.0f;
		s.interior[1] = style->interiorColor.g / 255.0f;
		s.interior[2] = style->interiorColor.b / 255.0f;
		s.hasInterior = true;
	}
	if (std::isfinite(style->strokeWidthPt) && style->strokeWidthPt > 0.0)
		s.strokeWidth = clampFloat(style->strokeWidthPt, 0.1f, 200.0f);
	if (std::isfinite(style->opacity) && style->opacity > 0.0)
		s.opacity = clampFloat(style->opacity, 0.01f, 1.0f);
	s.dash = (style->dash != 0);
	if (std::isfinite(style->fontSizePt) && style->fontSizePt > 0.0)
		s.fontSize = clampFloat(style->fontSizePt, 2.0f, 500.0f);
	s.alignment = qBound(0, style->alignment, 2);
	if (std::isfinite(style->rotationDeg)) {
		double deg = std::fmod(static_cast<double>(style->rotationDeg), 360.0);
		if (deg < 0.0) deg += 360.0;
		const int quarter = static_cast<int>(std::lround(deg / 90.0)) % 4;
		s.rotateDeg = quarter * 90;
	}
	return s;
}

void applyBorderAndOpacity(fz_context *c, pdf_annot *a, const ResolvedStyle &st)
{
	pdf_set_annot_border_width(c, a, st.strokeWidth);
	if (st.dash && st.strokeWidth > 0.0f) {
		pdf_set_annot_border_style(c, a, PDF_BORDER_STYLE_DASHED);
		pdf_add_annot_border_dash_item(c, a, 3.0f);
		pdf_add_annot_border_dash_item(c, a, 2.0f);
	}
	pdf_set_annot_opacity(c, a, st.opacity);
}

struct RawAnnot {
	int page = 0;
	int type = 0;
	fz_rect rect = {0, 0, 0, 0};
	std::string content;
};

} // namespace

bool PdfEditSession::addTextMarkup(int page, const PdfEditQuad *quads, int quadCount, int kind, const PdfEditAnnotStyle *style, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	if (!quads || quadCount <= 0) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("quads 为空或 quadCount <= 0"), err);
	if (kind < 0 || kind > 3)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("kind 只能是 0高亮/1下划线/2删除线/3波浪线"), err);
	for (int i = 0; i < quadCount; ++i) {
		if (!geom::quadValid(quads[i])) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("quads[%1] 含非法坐标").arg(i), err);
	}

	std::vector<fz_quad> fzQuads(static_cast<std::size_t>(quadCount));
	for (int i = 0; i < quadCount; ++i)
		fzQuads[static_cast<std::size_t>(i)] = geom::toFzQuad(quads[i]);

	enum pdf_annot_type type = PDF_ANNOT_HIGHLIGHT;
	AnnotPreset preset = AnnotPreset::Highlight;
	if (kind == 1) { type = PDF_ANNOT_UNDERLINE; preset = AnnotPreset::Underline; }
	else if (kind == 2) { type = PDF_ANNOT_STRIKE_OUT; preset = AnnotPreset::StrikeOut; }
	else if (kind == 3) { type = PDF_ANNOT_SQUIGGLY; preset = AnnotPreset::Squiggly; }
	const ResolvedStyle st = resolveStyle(style, preset);

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	int failed = 0;
	QString msg;
	pdf_page *pg = nullptr;
	pdf_annot *annot = nullptr;
	fz_var(pg);
	fz_var(annot);
	fz_try(c) {
		pg = pdf_load_page(c, m_doc, page);
		if (!pg) {
			failed = 1;
			msg = QStringLiteral("加载页面失败");
		} else {
			annot = pdf_create_annot(c, pg, type);
			pdf_set_annot_quad_points(c, annot, quadCount, fzQuads.data());
			float rgb[3] = {st.color[0], st.color[1], st.color[2]};
			pdf_set_annot_color(c, annot, 3, rgb);
			pdf_set_annot_opacity(c, annot, st.opacity);
			pdf_update_annot(c, annot);
		}
	}
	fz_always(c) {
		if (annot) pdf_drop_annot(c, annot);
		if (pg) pdf_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "add-text-markup").message;
	}
	if (failed) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("添加文本标记失败") : msg, err);
	}
	markModifiedPage(page);
	return true;
}

bool PdfEditSession::addTextAnnot(int page, PdfEditPoint at, const QString &text, const PdfEditAnnotStyle *style, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	if (!geom::pointValid(at)) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("at 含非法坐标"), err);
	if (text.isEmpty()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("text 不能为空"), err);

	const ResolvedStyle st = resolveStyle(style, AnnotPreset::Note);
	const QByteArray utf8 = text.toUtf8();
	// 便签图标固定 20×20pt 方框，at 为图标左上角（显示坐标）
	const fz_rect iconRect = fz_make_rect(static_cast<float>(at.x), static_cast<float>(at.y),
										  static_cast<float>(at.x) + 20.0f,
										  static_cast<float>(at.y) + 20.0f);

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	int failed = 0;
	QString msg;
	pdf_page *pg = nullptr;
	pdf_annot *annot = nullptr;
	fz_var(pg);
	fz_var(annot);
	fz_try(c) {
		pg = pdf_load_page(c, m_doc, page);
		if (!pg) {
			failed = 1;
			msg = QStringLiteral("加载页面失败");
		} else {
			annot = pdf_create_annot(c, pg, PDF_ANNOT_TEXT);
			pdf_set_annot_icon_name(c, annot, "Note");
			pdf_set_annot_rect(c, annot, iconRect);
			pdf_set_annot_contents(c, annot, utf8.constData());
			float rgb[3] = {st.color[0], st.color[1], st.color[2]};
			pdf_set_annot_color(c, annot, 3, rgb);
			pdf_set_annot_opacity(c, annot, st.opacity);
			pdf_update_annot(c, annot);
		}
	}
	fz_always(c) {
		if (annot) pdf_drop_annot(c, annot);
		if (pg) pdf_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "add-text-annot").message;
	}
	if (failed) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("添加便签失败") : msg, err);
	}
	markModifiedPage(page);
	return true;
}

bool PdfEditSession::addFreeText(int page, PdfEditRect rect, const QString &text, const PdfEditAnnotStyle *style, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	if (!geom::rectValid(rect) || !(rect.w > 0.0) || !(rect.h > 0.0) ||
		!std::isfinite(rect.x + rect.w) || !std::isfinite(rect.y + rect.h))
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rect 宽高必须大于 0"), err);
	if (text.isEmpty()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("text 不能为空"), err);

	const ResolvedStyle st = resolveStyle(style, AnnotPreset::FreeText);
	const QByteArray utf8 = text.toUtf8();
	const std::string utf8Text(utf8.constData(), static_cast<size_t>(utf8.size()));
	const fz_rect box = geom::toFzRect(rect);

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	int failed = 0;
	QString msg;
	pdf_page *pg = nullptr;
	pdf_annot *annot = nullptr;
	fz_var(pg);
	fz_var(annot);
	fz_try(c) {
		pg = pdf_load_page(c, m_doc, page);
		if (!pg) {
			failed = 1;
			msg = QStringLiteral("加载页面失败");
		} else {
			annot = pdf_create_annot(c, pg, PDF_ANNOT_FREE_TEXT);
			pdf_set_annot_rect(c, annot, box);
			pdf_set_annot_contents(c, annot, utf8.constData());
			float rgb[3] = {st.color[0], st.color[1], st.color[2]};
			// 先用 MuPDF 临时生成基础注解属性（随后由自包含 /AP 覆盖，不再依赖未嵌入的 ChinaS）
			pdf_set_annot_default_appearance(c, annot, "Helv", st.fontSize, 3, rgb);
			pdf_set_annot_quadding(c, annot, st.alignment);
			if (st.hasInterior) {
				float ic[3] = {st.interior[0], st.interior[1], st.interior[2]};
				pdf_set_annot_interior_color(c, annot, 3, ic);
			}
			// 边框宽度放在 set_rect 之后：MuPDF 改边框会按差值微调 Rect/RD
			pdf_set_annot_border_width(c, annot, st.strokeWidth);
			if (st.dash && st.strokeWidth > 0.0f) {
				pdf_set_annot_border_style(c, annot, PDF_BORDER_STYLE_DASHED);
				pdf_add_annot_border_dash_item(c, annot, 3.0f);
				pdf_add_annot_border_dash_item(c, annot, 2.0f);
			}
			pdf_set_annot_opacity(c, annot, st.opacity);
			// 仅当显式指定 90/180/270 时才写 /Rotate；0 不写，保留 MuPDF 跟随页面 /Rotate 的默认
			if (st.rotateDeg == 90 || st.rotateDeg == 180 || st.rotateDeg == 270)
				pdf_dict_put_int(c, pdf_annot_obj(c, annot), PDF_NAME(Rotate), st.rotateDeg);
			pdf_update_annot(c, annot);

			OverlayRect orect;
			orect.x = rect.x;
			orect.y = rect.y;
			orect.w = rect.w;
			orect.h = rect.h;
			OverlayFreeTextStyle fst;
			fst.fontSizePt = st.fontSize;
			fst.lineHeight = 1.2;
			fst.alignment = st.alignment;
			fst.hasColor = true;
			fst.colorR = static_cast<unsigned char>(std::lround(std::max(0.0f, std::min(1.0f, st.color[0])) * 255.0f));
			fst.colorG = static_cast<unsigned char>(std::lround(std::max(0.0f, std::min(1.0f, st.color[1])) * 255.0f));
			fst.colorB = static_cast<unsigned char>(std::lround(std::max(0.0f, std::min(1.0f, st.color[2])) * 255.0f));
			fst.hasInterior = st.hasInterior;
			fst.interiorR = static_cast<unsigned char>(std::lround(std::max(0.0f, std::min(1.0f, st.interior[0])) * 255.0f));
			fst.interiorG = static_cast<unsigned char>(std::lround(std::max(0.0f, std::min(1.0f, st.interior[1])) * 255.0f));
			fst.interiorB = static_cast<unsigned char>(std::lround(std::max(0.0f, std::min(1.0f, st.interior[2])) * 255.0f));
			fst.strokeWidth = st.strokeWidth;
			fst.dash = st.dash;
			fst.opacity = st.opacity;
			fst.rotateDeg = st.rotateDeg;
			std::string apErr;
			if (!overlaySetFreeTextAppearance(c, m_doc, page, annot, orect, utf8Text, fst, m_fonts, apErr)) {
				failed = 1;
				msg = QString::fromUtf8(apErr.c_str());
			}
		}
	}
	fz_always(c) {
		if (annot) pdf_drop_annot(c, annot);
		if (pg) pdf_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "add-freetext").message;
	}
	if (failed) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("添加 FreeText 失败") : msg, err);
	}
	markModifiedPage(page);
	return true;
}

bool PdfEditSession::addInk(int page, const PdfEditPoint *points, int pointCount, const int *strokeStarts, int strokeCount, const PdfEditAnnotStyle *style, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	if (!points || pointCount <= 0) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("points 为空或 pointCount <= 0"), err);
	if (!strokeStarts || strokeCount <= 0) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("strokeStarts 为空或 strokeCount <= 0"), err);
	for (int i = 0; i < pointCount; ++i) {
		if (!geom::pointValid(points[i])) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("points[%1] 含非法坐标").arg(i), err);
	}
	if (strokeStarts[0] != 0) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("strokeStarts[0] 必须为 0"), err);
	for (int k = 0; k < strokeCount; ++k) {
		const int start = strokeStarts[k];
		if (start < 0 || start >= pointCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("strokeStarts[%1]=%2 越界（pointCount=%3）").arg(k).arg(start).arg(pointCount), err);
		if (k > 0 && start <= strokeStarts[k - 1]) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("strokeStarts 必须严格递增（index=%1）").arg(k), err);
	}

	std::vector<fz_point> pts(static_cast<std::size_t>(pointCount));
	for (int i = 0; i < pointCount; ++i)
		pts[static_cast<std::size_t>(i)] = geom::toFzPoint(points[i]);
	std::vector<int> counts(static_cast<std::size_t>(strokeCount));
	for (int k = 0; k < strokeCount; ++k) {
		const int start = strokeStarts[k];
		const int end = (k + 1 < strokeCount) ? strokeStarts[k + 1] : pointCount;
		counts[static_cast<std::size_t>(k)] = end - start;
	}

	const ResolvedStyle st = resolveStyle(style, AnnotPreset::Ink);

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	int failed = 0;
	QString msg;
	pdf_page *pg = nullptr;
	pdf_annot *annot = nullptr;
	fz_var(pg);
	fz_var(annot);
	fz_try(c) {
		pg = pdf_load_page(c, m_doc, page);
		if (!pg) {
			failed = 1;
			msg = QStringLiteral("加载页面失败");
		} else {
			annot = pdf_create_annot(c, pg, PDF_ANNOT_INK);
			pdf_set_annot_ink_list(c, annot, strokeCount, counts.data(), pts.data());
			float rgb[3] = {st.color[0], st.color[1], st.color[2]};
			pdf_set_annot_color(c, annot, 3, rgb);
			applyBorderAndOpacity(c, annot, st);
			pdf_update_annot(c, annot);
		}
	}
	fz_always(c) {
		if (annot) pdf_drop_annot(c, annot);
		if (pg) pdf_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "add-ink").message;
	}
	if (failed) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("添加手绘失败") : msg, err);
	}
	markModifiedPage(page);
	return true;
}

bool PdfEditSession::addShape(int page, int shape, PdfEditRect rect, const PdfEditAnnotStyle *style, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	if (shape < 0 || shape > 3)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("shape 只能是 0线/1箭头/2矩形/3椭圆"), err);
	if (!geom::rectValid(rect) || !std::isfinite(rect.x + rect.w) || !std::isfinite(rect.y + rect.h)) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rect 含非法坐标"), err);
	if (shape <= 1) {
		// 线/箭头：rect 左上角 → 右下角；允许水平/垂直（宽或高为 0），但不同时为 0
		if (rect.w < 0.0 || rect.h < 0.0 || !(rect.w > 0.0 || rect.h > 0.0))    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("线/箭头 rect 必须 w>=0、h>=0 且不同时为 0"), err);
	} else {
		if (!(rect.w > 0.0) || !(rect.h > 0.0))    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("矩形/椭圆 rect 宽高必须大于 0"), err);
	}

	const ResolvedStyle st = resolveStyle(style, AnnotPreset::Shape);

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	int failed = 0;
	QString msg;
	pdf_page *pg = nullptr;
	pdf_annot *annot = nullptr;
	fz_var(pg);
	fz_var(annot);
	fz_try(c) {
		pg = pdf_load_page(c, m_doc, page);
		if (!pg) {
			failed = 1;
			msg = QStringLiteral("加载页面失败");
		} else {
			if (shape <= 1) {
				annot = pdf_create_annot(c, pg, PDF_ANNOT_LINE);
				const fz_point p1 = geom::toFzPoint(PdfEditPoint{rect.x, rect.y});
				const fz_point p2 = geom::toFzPoint(PdfEditPoint{rect.x + rect.w, rect.y + rect.h});
				pdf_set_annot_line(c, annot, p1, p2);
				if (shape == 1)
					pdf_set_annot_line_end_style(c, annot, PDF_ANNOT_LE_OPEN_ARROW);
				float rgb[3] = {st.color[0], st.color[1], st.color[2]};
				pdf_set_annot_color(c, annot, 3, rgb);
				applyBorderAndOpacity(c, annot, st);
			} else {
				annot = pdf_create_annot(c, pg,
										 shape == 2 ? PDF_ANNOT_SQUARE : PDF_ANNOT_CIRCLE);
				const fz_rect box = geom::toFzRect(rect);
				pdf_set_annot_rect(c, annot, box);
				float rgb[3] = {st.color[0], st.color[1], st.color[2]};
				pdf_set_annot_color(c, annot, 3, rgb);
				if (st.hasInterior) {
					float ic[3] = {st.interior[0], st.interior[1], st.interior[2]};
					pdf_set_annot_interior_color(c, annot, 3, ic);
				}
				applyBorderAndOpacity(c, annot, st);
			}
			pdf_update_annot(c, annot);
		}
	}
	fz_always(c) {
		if (annot) pdf_drop_annot(c, annot);
		if (pg) pdf_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "add-shape").message;
	}
	if (failed) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("添加形状失败") : msg, err);
	}
	markModifiedPage(page);
	return true;
}

bool PdfEditSession::listAnnotations(int page, QVector<AnnotInfo> &out, QString &err)
{
	out.clear();
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < -1 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（-1=全部页，否则 0~%2）").arg(page).arg(m_pageCount - 1), err);

	const int first = page < 0 ? 0 : page;
	const int last = page < 0 ? m_pageCount : page + 1;
	fz_context *c = m_ctx.get();
	std::vector<RawAnnot> raw;
	int failed = 0;
	QString msg;
	fz_var(raw);
	fz_try(c) {
		for (int p = first; p < last; ++p) {
			pdf_page *pg = nullptr;
			fz_var(pg);
			fz_try(c) {
				pg = pdf_load_page(c, m_doc, p);
				if (pg) {
					fz_matrix ctm;
					pdf_page_transform(c, pg, nullptr, &ctm);
					for (pdf_annot *a = pdf_first_annot(c, pg); a; a = pdf_next_annot(c, a)) {
						RawAnnot r;
						r.page = p;
						r.type = static_cast<int>(pdf_annot_type(c, a));
						// 不能用 pdf_annot_rect：对 markup/ink/line 会抛错，统一读原始 /Rect 再转显示坐标
						const fz_rect rawRect =
							pdf_dict_get_rect(c, pdf_annot_obj(c, a), PDF_NAME(Rect));
						r.rect = fz_transform_rect(rawRect, ctm);
						const char *content = pdf_annot_contents(c, a);
						if (content) r.content.assign(content);
						raw.push_back(std::move(r));
					}
				}
			}
			fz_always(c) {
				if (pg) pdf_drop_page(c, pg);
			}
			fz_catch(c) {
				fz_rethrow(c);
			}
		}
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "list-annots").message;
	}
	if (failed) {
		out.clear();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("读取注解列表失败") : msg, err);
	}

	out.reserve(static_cast<int>(raw.size()));
	for (const RawAnnot &r : raw) {
		AnnotInfo info;
		info.page = r.page;
		info.annotType = r.type;
		info.rect = geom::fromFzRect(r.rect);
		info.content = QString::fromUtf8(r.content.c_str());
		out.push_back(info);
	}
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

bool PdfEditSession::deleteAnnotation(int page, int annotIndex, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	if (annotIndex < 0) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("annotIndex 不能为负"), err);

	fz_context *c = m_ctx.get();
	// 预检查：先统计当前页注解数，越界时不要白白压快照
	int annotCount = 0;
	int failed = 0;
	QString msg;
	fz_try(c) {
		pdf_page *pg = pdf_load_page(c, m_doc, page);
		if (!pg) {
			failed = 1;
			msg = QStringLiteral("加载页面失败");
		} else {
			fz_var(pg);
			fz_try(c) {
				for (pdf_annot *a = pdf_first_annot(c, pg); a; a = pdf_next_annot(c, a))
					++annotCount;
			}
			fz_always(c) {
				pdf_drop_page(c, pg);
			}
			fz_catch(c) {
				fz_rethrow(c);
			}
		}
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "count-annots").message;
	}
	if (failed) return fail(PDF_EDIT_ERR_INTERNAL, msg.isEmpty() ? QStringLiteral("统计页面注解失败") : msg, err);
	if (annotIndex >= annotCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("annotIndex 越界: %1（当前页共 %2 个注解）").arg(annotIndex).arg(annotCount), err);

	if (!snapshotBeforeMutation(err)) return false;

	failed = 0;
	msg.clear();
	fz_try(c) {
		pdf_page *pg = pdf_load_page(c, m_doc, page);
		if (!pg) {
			failed = 1;
			msg = QStringLiteral("加载页面失败");
		} else {
			fz_var(pg);
			fz_try(c) {
				pdf_annot *target = nullptr;
				int idx = 0;
				for (pdf_annot *a = pdf_first_annot(c, pg); a; a = pdf_next_annot(c, a), ++idx) {
					if (idx == annotIndex) {
						target = a;
						break;
					}
				}
				if (!target) {
					failed = 1;
					msg = QStringLiteral("目标注解不存在");
				} else {
					pdf_delete_annot(c, pg, target);
					pdf_update_page(c, pg);
				}
			}
			fz_always(c) {
				pdf_drop_page(c, pg);
			}
			fz_catch(c) {
				fz_rethrow(c);
			}
		}
	}
	fz_catch(c) {
		failed = 1;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "delete-annot").message;
	}
	if (failed) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("删除注解失败") : msg, err);
	}
	markModifiedPage(page);
	return true;
}

// 保存/快照序列化前：对所有带 /Annots 的页统一 pdf_update_page，
// 让新建/修改过的注解补齐 /AP 与 /Rect（已经 pdf_update_annot 过的对象重复调用无害）。
bool PdfEditSession::updateAnnotationAppearances(QString &err)
{
	fz_context *c = m_ctx.get();
	for (int p = 0; p < m_pageCount; ++p) {
		bool hasAnnots = false;
		int failed = 0;
		QString msg;
		fz_try(c) {
			pdf_obj *pageObj = pdf_lookup_page_obj(c, m_doc, p);
			pdf_obj *annots = pageObj ? pdf_dict_get(c, pageObj, PDF_NAME(Annots)) : nullptr;
			hasAnnots = pdf_is_array(c, annots) && pdf_array_len(c, annots) > 0;
		}
		fz_catch(c) {
			failed = 1;
			msg = caughtMuPdfError(c, PdfErrorCode::Internal, "check-annots").message;
		}
		if (failed) return fail(PDF_EDIT_ERR_INTERNAL, msg.isEmpty() ? QStringLiteral("检查页面注解失败（page=%1）").arg(p) : msg, err);
		if (!hasAnnots) continue;

		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(c) {
			pg = pdf_load_page(c, m_doc, p);
			if (pg) pdf_update_page(c, pg);
		}
		fz_always(c) {
			if (pg) pdf_drop_page(c, pg);
		}
		fz_catch(c) {
			failed = 1;
			msg = caughtMuPdfError(c, PdfErrorCode::Internal, "update-annots").message;
		}
		if (failed) return fail(PDF_EDIT_ERR_INTERNAL, msg.isEmpty() ? QStringLiteral("刷新注解外观失败（page=%1）").arg(p) : msg, err);
	}
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

// 修改失败时回滚快照，并恢复撤销/事务/预览状态（事务内回滚到事务起点并结束事务）
void PdfEditSession::rollbackFailedMutation()
{
	const bool hadBatchChanges = m_inBatch && m_batchChanged;
	const bool hadPreviewDirty = m_previewDirty || m_structureDirty || m_allPagesDirty ||
								 !m_dirtyPages.isEmpty() || m_forceFullPreview;
	QString ignored;
	if (!m_undo.isEmpty())    replaceDocFromData(m_undo.takeLast(), /*needAuth=*/false, ignored);
	m_inBatch = false;
	m_batchChanged = false;
	m_modified = !m_undo.isEmpty();
	if (hadPreviewDirty) {
		invalidatePreviewAll(true);
		schedulePreviewRefresh();
	}
	if (hadBatchChanges) notifyChanged(0);
}

} // namespace scpdf
