#include "PdfEditSession.h"
#include "PdfEditGeometry.h"
#include "PdfEditOverlayOps.h"

#include <QFile>
#include <QString>

#include <mupdf/pdf.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

/// M5 内容叠加类编辑的会话层封装（Qt/文档校验/撤销快照 + 纯 MuPDF 叠加实现）
/// @author  lzj  2026-12-31
//
// 分层：
//   - PdfEditOverlayOps.cpp：纯 C++/MuPDF，手写内容流完成文本框/图片/水印/展平；
//   - PdfEditFontProvider.cpp：字体解析优先级（嵌入复用→系统同名→近似→OFL 兜底）；
//   - 本文件：参数校验、QFile 读图、撤销快照/失败回滚、IsModified 维护。

namespace scpdf {

namespace {

OverlayRect toOverlayRect(const PdfEditRect &r)
{
	OverlayRect o;
	o.x = r.x;
	o.y = r.y;
	o.w = r.w;
	o.h = r.h;
	return o;
}

std::string toUtf8Std(const QString &s)
{
	const QByteArray u = s.toUtf8();
	return std::string(u.constData(), static_cast<size_t>(u.size()));
}

template <size_t N>
void copyUtf8(char (&dst)[N], const std::string &src)
{
	std::memset(dst, 0, N);
	size_t n = std::min(src.size(), N - 1);
	// 截断时回退到完整 UTF-8 码点边界，避免把汉字的 2~4 字节序列切一半
	if (n < src.size()) {
		while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
	}
	if (n > 0) std::memcpy(dst, src.data(), n);
	dst[n] = '\0';
}

bool isFontRequestArgError(const std::string &opErr)
{
	return opErr.find("不支持的字体请求标记") == 0 ||
		   opErr.find("字体名称为空") == 0 ||
		   opErr.find("字体解析令牌无效或已失效") == 0 ||
		   opErr.find("字体文件不存在") == 0;
}

bool readImageBytes(const QString &path, std::string &out, QString &err)
{
	if (path.isEmpty()) {
		err = QStringLiteral("图片路径为空");
		return false;
	}
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) {
		err = QStringLiteral("无法读取图片: %1").arg(f.errorString());
		return false;
	}
	const QByteArray data = f.readAll();
	f.close();
	if (data.isEmpty()) {
		err = QStringLiteral("图片文件为空");
		return false;
	}
	out.assign(data.constData(), static_cast<size_t>(data.size()));
	return true;
}

int clampInt(int v, int lo, int hi)
{
	if (v < lo) return lo;
	if (v > hi) return hi;
	return v;
}

bool normalizePageList(const int *pages, int pageCount, int totalPages,
					   std::vector<int> &out, QString &err)
{
	out.clear();
	if (pageCount < 0) {
		err = QStringLiteral("pageCount 不能为负数");
		return false;
	}
	if (pageCount == 0) return true;   // 空列表 = 全部页（由下游展开）
	if (!pages) {
		err = QStringLiteral("pages 为空但 pageCount > 0");
		return false;
	}
	for (int i = 0; i < pageCount; ++i) {
		const int p = pages[i];
		if (p < 0 || p >= totalPages) {
			err = QStringLiteral("pages[%1] 页码越界: %2（有效范围 0~%3）")
					  .arg(i).arg(p).arg(totalPages - 1);
			return false;
		}
		if (std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
	}
	return true;
}

} // namespace

bool PdfEditSession::addTextBox(int page, PdfEditRect rect, const QString &text,
								const PdfEditTextStyle *style, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	}
	if (!geom::rectValid(rect) || rect.w <= 0.0 || rect.h <= 0.0) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("文本框 rect 非法（宽高必须 > 0）"), err);
	}
	if (text.isEmpty()) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("文本框文字不能为空"), err);

	OverlayTextStyle st;
	st.fontSizePt = 12.0;
	st.lineHeight = 1.2;
	st.opacity = 1.0;
	st.autoWrap = 1;
	st.backgroundRgb = -1;
	if (style) {
		if (style->fontPath) st.fontRequest = style->fontPath;
		if (std::isfinite(style->fontSizePt) && style->fontSizePt > 0.0) st.fontSizePt = style->fontSizePt;
		st.bold = (style->bold != 0) ? 1 : 0;
		st.alignment = clampInt(style->alignment, 0, 2);
		if (std::isfinite(style->lineHeight) && style->lineHeight > 0.0) st.lineHeight = style->lineHeight;
		if (std::isfinite(style->opacity) && style->opacity > 0.0)
			st.opacity = std::max(0.01, std::min(1.0, style->opacity));
		st.autoWrap = (style->autoWrap != 0) ? 1 : 0;
		st.backgroundRgb = style->backgroundRgb;
		if (style->color.a != 0) {
			st.hasColor = true;
			st.colorR = style->color.r;
			st.colorG = style->color.g;
			st.colorB = style->color.b;
		}
	}

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	const std::string utf8 = toUtf8Std(text);
	std::string opErr;
	bool ok = false;
	fz_var(ok);
	fz_try(c) {
		ok = overlayAddTextBox(c, m_doc, page, toOverlayRect(rect), utf8, st, m_fonts, opErr);
	}
	fz_catch(c) {
		opErr = fz_caught_message(c);
		ok = false;
	}
	if (!ok) {
		rollbackFailedMutation();
		const int code = isFontRequestArgError(opErr) ? PDF_EDIT_ERR_INVALID_ARG : PDF_EDIT_ERR_INTERNAL;
		return fail(code,
					opErr.empty() ? QStringLiteral("添加文本框失败")
								  : QStringLiteral("添加文本框失败: %1").arg(QString::fromUtf8(opErr.c_str())),
					err);
	}
	markModifiedPage(page);
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	err.clear();
	return true;
}

bool PdfEditSession::addImage(int page, PdfEditRect rect, const QString &imgPath,
							  double opacity, int keepAspect, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	}
	if (!geom::rectValid(rect) || rect.w <= 0.0 || rect.h <= 0.0) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("图片 rect 非法（宽高必须 > 0）"), err);
	}
	std::string imgBytes;
	QString readErr;
	if (!readImageBytes(imgPath, imgBytes, readErr)) {
		return fail(PDF_EDIT_ERR_IO, readErr, err);
	}

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	std::string opErr;
	bool ok = false;
	fz_var(ok);
	fz_try(c) {
		ok = overlayAddImage(c, m_doc, page, toOverlayRect(rect), imgBytes, opacity, keepAspect, opErr);
	}
	fz_catch(c) {
		opErr = fz_caught_message(c);
		ok = false;
	}
	if (!ok) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					opErr.empty() ? QStringLiteral("添加图片失败")
								  : QStringLiteral("添加图片失败: %1").arg(QString::fromUtf8(opErr.c_str())),
					err);
	}
	markModifiedPage(page);
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	err.clear();
	return true;
}

bool PdfEditSession::addWatermark(const PdfEditWatermarkStyle *style, const int *pages,
								  int pageCount, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (!style) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("style 不能为空"), err);

	const QString text = style->text ? QString::fromUtf8(style->text) : QString();
	const QString imgPath = style->imgPath ? QString::fromUtf8(style->imgPath) : QString();
	const bool hasText = !text.isEmpty();
	const bool hasImage = !imgPath.isEmpty();
	if (hasText == hasImage) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("文字水印（text）与图片水印（imgPath）必须二选一"), err);
	}

	std::vector<int> pageList;
	QString pageErr;
	if (!normalizePageList(pages, pageCount, m_pageCount, pageList, pageErr)) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, pageErr, err);
	}

	std::string imgBytes;
	if (hasImage) {
		QString readErr;
		if (!readImageBytes(imgPath, imgBytes, readErr)) return fail(PDF_EDIT_ERR_IO, readErr, err);
	}

	OverlayWatermarkStyle ws;
	ws.text = toUtf8Std(text);
	ws.imgPath = toUtf8Std(imgPath);
	ws.fontSizePt = (std::isfinite(style->fontSizePt) && style->fontSizePt > 0.0) ? style->fontSizePt : 36.0;
	if (style->color.a != 0) {
		ws.hasColor = true;
		ws.colorR = style->color.r;
		ws.colorG = style->color.g;
		ws.colorB = style->color.b;
	}
	ws.opacity = (std::isfinite(style->opacity) && style->opacity > 0.0)
					 ? std::max(0.01, std::min(1.0, style->opacity)) : 0.3;
	ws.rotationDeg = std::isfinite(style->rotationDeg) ? style->rotationDeg : -45.0;
	ws.tile = (style->tile != 0) ? 1 : 0;
	ws.scale = (std::isfinite(style->scale) && style->scale > 0.0) ? style->scale : 0.35;
	ws.behindContent = (style->behindContent != 0) ? 1 : 0;

	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	std::string opErr;
	bool ok = false;
	fz_var(ok);
	fz_try(c) {
		ok = overlayAddWatermark(c, m_doc, ws, pageList, imgBytes, m_fonts, opErr);
	}
	fz_catch(c) {
		opErr = fz_caught_message(c);
		ok = false;
	}
	if (!ok) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					opErr.empty() ? QStringLiteral("添加水印失败")
								  : QStringLiteral("添加水印失败: %1").arg(QString::fromUtf8(opErr.c_str())),
					err);
	}
	markModified();
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	err.clear();
	return true;
}

bool PdfEditSession::flattenAnnotations(const int *pages, int pageCount, int flags, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);

	std::vector<int> pageList;
	QString pageErr;
	if (!normalizePageList(pages, pageCount, m_pageCount, pageList, pageErr)) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, pageErr, err);
	}
	if (flags != 0) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("FlattenAnnotations 的 flags 当前仅支持 0（POC）"), err);
	}

	// 含表单 Widget 的页先拒绝（错误码按头文件契约返回 INVALID_ARG），
	// 避免整页栅格后删除 /Annots 让 /AcroForm 残留悬空引用
	fz_context *c = m_ctx.get();
	bool hasWidget = false;
	fz_var(hasWidget);
	fz_try(c) {
		for (int p : pageList) {
			pdf_obj *pageObj = pdf_lookup_page_obj(c, m_doc, p);
			if (!pageObj) continue;
			pdf_obj *annots = pdf_dict_get(c, pageObj, PDF_NAME(Annots));
			if (!pdf_is_array(c, annots)) continue;
			for (int i = 0; i < pdf_array_len(c, annots); ++i) {
				pdf_obj *a = pdf_array_get(c, annots, i);
				if (pdf_name_eq(c, pdf_dict_get(c, a, PDF_NAME(Subtype)), PDF_NAME(Widget))) {
					hasWidget = true;
					break;
				}
			}
			if (hasWidget) break;
		}
	}
	fz_catch(c) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					QStringLiteral("展平前检查表单控件失败: %1").arg(QString::fromUtf8(fz_caught_message(c))),
					err);
	}
	if (hasWidget) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("该页含表单控件，FlattenAnnotations 暂不支持；请先使用 FlattenForm"),
					err);
	}

	if (!snapshotBeforeMutation(err)) return false;

	std::string opErr;
	bool ok = false;
	fz_var(ok);
	fz_try(c) {
		ok = overlayFlattenAnnotations(c, m_doc, pageList, flags, opErr);
	}
	fz_catch(c) {
		opErr = fz_caught_message(c);
		ok = false;
	}
	if (!ok) {
		rollbackFailedMutation();
		return fail(PDF_EDIT_ERR_INTERNAL,
					opErr.empty() ? QStringLiteral("展平注解失败")
								  : QStringLiteral("展平注解失败: %1").arg(QString::fromUtf8(opErr.c_str())),
					err);
	}
	markModified();
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	err.clear();
	return true;
}

bool PdfEditSession::resolveTextFont(int page, const PdfEditRect *rect, const char *fontRequest,
									 const QString &text, PdfEditFontMatchInfo &out, QString &err)
{
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) {
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	}
	double area[4] = {0.0, 0.0, 0.0, 0.0};
	const double *areaPtr = nullptr;
	if (rect) {
		if (!geom::rectValid(*rect) || rect->w < 0.0 || rect->h < 0.0) {
			return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rect 含非法坐标"), err);
		}
		area[0] = rect->x;
		area[1] = rect->y;
		area[2] = rect->w;
		area[3] = rect->h;
		areaPtr = area;
	}

	const std::string request = fontRequest ? std::string(fontRequest) : std::string();
	const std::string utf8Text = toUtf8Std(text);
	PdfEditFontMatch match;
	std::string opErr;
	bool ok = false;
	fz_var(ok);
	fz_context *c = m_ctx.get();
	fz_try(c) {
		ok = m_fonts.resolve(c, m_doc, page, areaPtr, request.c_str(), utf8Text, match, opErr);
	}
	fz_catch(c) {
		opErr = fz_caught_message(c);
		ok = false;
	}
	if (!ok) {
		// 请求标记/字体名/令牌/路径类错误属于调用方参数问题，统一映射 INVALID_ARG；其余为运行期失败
		int code = PDF_EDIT_ERR_INTERNAL;
		if (isFontRequestArgError(opErr)) code = PDF_EDIT_ERR_INVALID_ARG;
		return fail(code,
					opErr.empty() ? QStringLiteral("字体解析失败")
								  : QStringLiteral("字体解析失败: %1").arg(QString::fromUtf8(opErr.c_str())),
					err);
	}

	out = PdfEditFontMatchInfo{};
	out.h.structSize = static_cast<int>(sizeof(PdfEditFontMatchInfo));
	out.h.version = PDF_EDIT_API_VERSION;
	out.status = match.status;
	out.coversAll = match.coversAll ? 1 : 0;
	out.embedded = match.embedded ? 1 : 0;
	out.missingGlyphCount = match.missingGlyphCount;
	out.matchScore = match.matchScore;
	copyUtf8(out.fontName, match.fontName);
	copyUtf8(out.token, match.token);
	copyUtf8(out.message, match.message);
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	err.clear();
	return true;
}

} // namespace scpdf
