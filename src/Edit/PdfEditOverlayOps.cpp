#include "PdfEditOverlayOps.h"
#include "PdfEditGeometry.h"
#include "scChatPdfEditApi.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_map>

namespace scpdf {

namespace {

struct Mat {
	double a = 1.0, b = 0.0, c = 0.0, d = 1.0, e = 0.0, f = 0.0;
};

Mat matTranslate(double tx, double ty)
{
	Mat m;
	m.e = tx;
	m.f = ty;
	return m;
}

Mat matScale(double sx, double sy)
{
	Mat m;
	m.a = sx;
	m.d = sy;
	return m;
}

Mat matRotateDeg(double deg)
{
	const double rad = deg * 3.14159265358979323846 / 180.0;
	Mat m;
	m.a = std::cos(rad);
	m.b = std::sin(rad);
	m.c = -std::sin(rad);
	m.d = std::cos(rad);
	return m;
}

// 组合矩阵：先应用 rhs，再应用 lhs（PDF 列向量约定）
Mat matMul(const Mat &lhs, const Mat &rhs)
{
	Mat r;
	r.a = lhs.a * rhs.a + lhs.c * rhs.b;
	r.b = lhs.b * rhs.a + lhs.d * rhs.b;
	r.c = lhs.a * rhs.c + lhs.c * rhs.d;
	r.d = lhs.b * rhs.c + lhs.d * rhs.d;
	r.e = lhs.a * rhs.e + lhs.c * rhs.f + lhs.e;
	r.f = lhs.b * rhs.e + lhs.d * rhs.f + lhs.f;
	return r;
}

Mat matFromFz(fz_matrix m)
{
	Mat r;
	r.a = m.a; r.b = m.b; r.c = m.c; r.d = m.d; r.e = m.e; r.f = m.f;
	return r;
}

std::string fmtNum(double v)
{
	if (!std::isfinite(v)) v = 0.0;
	if (std::fabs(v) < 1e-9) v = 0.0;
	char buf[64];
	std::snprintf(buf, sizeof(buf), "%.4f", v);
	return std::string(buf);
}

std::string matStr(const Mat &m)
{
	return fmtNum(m.a) + " " + fmtNum(m.b) + " " + fmtNum(m.c) + " " +
		   fmtNum(m.d) + " " + fmtNum(m.e) + " " + fmtNum(m.f);
}

std::string hex4(int v)
{
	char buf[8];
	std::snprintf(buf, sizeof(buf), "%04X", v & 0xFFFF);
	return std::string(buf);
}

std::vector<unsigned int> decodeUtf8(const std::string &s)
{
	std::vector<unsigned int> out;
	const unsigned char *p = reinterpret_cast<const unsigned char *>(s.data());
	const size_t n = s.size();
	size_t i = 0;
	while (i < n) {
		unsigned int cp = p[i++];
		if (cp < 0x80) {
		} else if ((cp & 0xE0) == 0xC0 && i < n) {
			cp = ((cp & 0x1F) << 6) | (p[i++] & 0x3F);
		} else if ((cp & 0xF0) == 0xE0 && i + 1 < n) {
			cp = ((cp & 0x0F) << 12) | ((p[i] & 0x3F) << 6) | (p[i + 1] & 0x3F);
			i += 2;
		} else if ((cp & 0xF8) == 0xF0 && i + 2 < n) {
			cp = ((cp & 0x07) << 18) | ((p[i] & 0x3F) << 12) |
				 ((p[i + 1] & 0x3F) << 6) | (p[i + 2] & 0x3F);
			i += 3;
		} else {
			cp = 0xFFFD;
		}
		out.push_back(cp);
	}
	return out;
}

bool isSpaceCp(unsigned int cp)
{
	return cp == ' ' || cp == '\t' || cp == 0xA0 || cp == 0x3000;
}

struct PageAccess {
	pdf_obj *pageObj = nullptr;
	pdf_obj *resources = nullptr;
	pdf_obj *fonts = nullptr;
	pdf_obj *xobjects = nullptr;
	pdf_obj *extg = nullptr;
	fz_rect displayRect = geom::emptyRect();
	Mat top;
};

bool cloneResourcesToPage(fz_context *ctx, pdf_document *doc, pdf_page *pg, pdf_obj *pageObj,
						  pdf_obj **outRes, std::string &err)
{
	*outRes = nullptr;
	pdf_obj *fresh = nullptr;
	int failed = 0;
	std::string msg;
	fz_var(fresh);
	fz_try(ctx) {
		fresh = pdf_new_dict(ctx, doc, 8);
		pdf_obj *old = pdf_page_resources(ctx, pg);
		if (pdf_is_dict(ctx, old)) {
			const int n = pdf_dict_len(ctx, old);
			for (int i = 0; i < n; ++i) {
				pdf_dict_put(ctx, fresh, pdf_dict_get_key(ctx, old, i), pdf_dict_get_val(ctx, old, i));
			}
		}
		// 用 put（保留引用）而非 put_drop，异常时由 fz_always 释放本地引用
		pdf_dict_put(ctx, pageObj, PDF_NAME(Resources), fresh);
	}
	fz_always(ctx) {
		if (fresh) pdf_drop_obj(ctx, fresh);
		fresh = nullptr;
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed) {
		err = msg.empty() ? "复制页面资源字典失败" : msg;
		return false;
	}
	*outRes = pdf_dict_get(ctx, pageObj, PDF_NAME(Resources));
	return true;
}

bool openPage(fz_context *ctx, pdf_document *doc, int page, PageAccess &pa, std::string &err)
{
	pa = PageAccess{};
	pdf_page *pg = nullptr;
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		pa.pageObj = pdf_lookup_page_obj(ctx, doc, page);
		if (!pa.pageObj) {
			failed = 2;
		} else {
			pg = pdf_load_page(ctx, doc, page);
			if (!pg) {
				failed = 2;
			} else {
				pa.displayRect = fz_bound_page(ctx, reinterpret_cast<fz_page *>(pg));
				fz_matrix ctm = geom::identityMatrix();
				pdf_page_transform(ctx, pg, nullptr, &ctm);
				pa.top = matFromFz(fz_invert_matrix(ctm));
				if (!cloneResourcesToPage(ctx, doc, pg, pa.pageObj, &pa.resources, msg)) {
					failed = 1;
				} else {
					// 只读挂接目标页原有字体字典，供嵌入字体复用查找；
					// 真正写入新字体前必须再 ensureLocalSubdict() 克隆，避免改到共享子字典
					pa.fonts = pdf_dict_get(ctx, pa.resources, PDF_NAME(Font));
					if (!pdf_is_dict(ctx, pa.fonts)) pa.fonts = nullptr;
				}
			}
		}
	}
	fz_always(ctx) {
		if (pg) pdf_drop_page(ctx, pg);
	}
	fz_catch(ctx) {
		failed = 1;
		if (msg.empty()) msg = fz_caught_message(ctx);
	}
	if (failed) {
		err = msg.empty() ? "页面资源准备失败" : msg;
		return false;
	}
	return true;
}

pdf_obj *ensureLocalSubdict(fz_context *ctx, pdf_document *doc, PageAccess &pa, pdf_obj *key,
							std::string &err)
{
	pdf_obj *fresh = nullptr;
	int failed = 0;
	std::string msg;
	fz_var(fresh);
	fz_try(ctx) {
		fresh = pdf_new_dict(ctx, doc, 8);
		pdf_obj *old = pdf_dict_get(ctx, pa.resources, key);
		if (pdf_is_dict(ctx, old)) {
			const int n = pdf_dict_len(ctx, old);
			for (int i = 0; i < n; ++i) {
				pdf_dict_put(ctx, fresh, pdf_dict_get_key(ctx, old, i), pdf_dict_get_val(ctx, old, i));
			}
		}
		pdf_dict_put(ctx, pa.resources, key, fresh);
	}
	fz_always(ctx) {
		if (fresh) pdf_drop_obj(ctx, fresh);
		fresh = nullptr;
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed) {
		err = msg.empty() ? "准备页面资源子字典失败" : msg;
		return nullptr;
	}
	return pdf_dict_get(ctx, pa.resources, key);
}

std::string uniqueResName(fz_context *ctx, pdf_obj *dict, const char *prefix)
{
	for (int i = 1; i < 100000; ++i) {
		std::string name = std::string(prefix) + std::to_string(i);
		if (!pdf_dict_gets(ctx, dict, name.c_str())) return name;
	}
	return std::string(prefix) + "X";
}

std::string baseFontOf(fz_context *ctx, pdf_obj *fontObj)
{
	pdf_obj *base = pdf_dict_get(ctx, fontObj, PDF_NAME(BaseFont));
	if (pdf_is_name(ctx, base)) return std::string(pdf_to_name(ctx, base));
	return std::string();
}

std::string cleanBaseName(std::string name)
{
	const size_t plus = name.find('+');
	if (plus == 6 && name.size() > 7) name = name.substr(7);
	const size_t comma = name.find(',');
	if (comma != std::string::npos) name = name.substr(0, comma);
	return name;
}

std::string ensureExtGState(fz_context *ctx, pdf_document *doc, PageAccess &pa, double opacity,
							std::string &err)
{
	if (opacity >= 0.999) return std::string();
	if (!pa.extg) pa.extg = ensureLocalSubdict(ctx, doc, pa, PDF_NAME(ExtGState), err);
	if (!pa.extg) return std::string();
	const std::string name = uniqueResName(ctx, pa.extg, "GScM5_");
	const float a = static_cast<float>(std::max(0.0, std::min(1.0, opacity)));
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		pdf_obj *gs = pdf_new_dict(ctx, doc, 4);
		pdf_dict_put(ctx, gs, PDF_NAME(Type), PDF_NAME(ExtGState));
		pdf_dict_put_real(ctx, gs, PDF_NAME(ca), a);
		pdf_dict_put_real(ctx, gs, PDF_NAME(CA), a);
		pdf_dict_puts_drop(ctx, pa.extg, name.c_str(), gs);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed) {
		err = msg.empty() ? "写入透明度 ExtGState 失败" : msg;
		return std::string();
	}
	return name;
}

bool appendPageContent(fz_context *ctx, pdf_document *doc, pdf_obj *pageObj,
					   const std::string &ops, bool behind, std::string &err)
{
	if (ops.empty()) return true;
	fz_buffer *buf = nullptr;
	pdf_obj *stream = nullptr;
	pdf_obj *arr = nullptr;
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		buf = fz_new_buffer_from_copied_data(ctx,
											reinterpret_cast<const unsigned char *>(ops.data()),
											ops.size());
		stream = pdf_add_stream(ctx, doc, buf, nullptr, 1);
		const int n = pdf_array_len(ctx, pdf_dict_get(ctx, pageObj, PDF_NAME(Contents)));
		arr = pdf_new_array(ctx, doc, n + 2);
		if (behind) {
			pdf_array_push_drop(ctx, arr, stream);
			stream = nullptr;   // 已被 array 接管
			pdf_obj *old = pdf_dict_get(ctx, pageObj, PDF_NAME(Contents));
			if (pdf_is_array(ctx, old)) {
				const int m = pdf_array_len(ctx, old);
				for (int i = 0; i < m; ++i) pdf_array_push(ctx, arr, pdf_array_get(ctx, old, i));
			} else if (old) {
				pdf_array_push(ctx, arr, old);
			}
		} else {
			pdf_obj *old = pdf_dict_get(ctx, pageObj, PDF_NAME(Contents));
			if (pdf_is_array(ctx, old)) {
				const int m = pdf_array_len(ctx, old);
				for (int i = 0; i < m; ++i) pdf_array_push(ctx, arr, pdf_array_get(ctx, old, i));
			} else if (old) {
				pdf_array_push(ctx, arr, old);
			}
			pdf_array_push_drop(ctx, arr, stream);
			stream = nullptr;
		}
		pdf_dict_put_drop(ctx, pageObj, PDF_NAME(Contents), arr);
		arr = nullptr;
	}
	fz_always(ctx) {
		if (stream) pdf_drop_obj(ctx, stream);
		if (arr) pdf_drop_obj(ctx, arr);
		if (buf) fz_drop_buffer(ctx, buf);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed) {
		err = msg.empty() ? "追加页面内容流失败" : msg;
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// 字体绘制准备：嵌入复用（手动 CID）或新建 CID 字体
// ---------------------------------------------------------------------------

struct DrawFont {
	enum Mode { Embedded, File } mode = File;
	std::string resName;
	pdf_font_desc *fd = nullptr;
	fz_font *fzFont = nullptr;           // File 模式借用 Provider 缓存
	bool bold = false;
	float ascent = 0.88f;
	std::unordered_map<unsigned int, int> rev;   // Embedded: U+ -> CID
};

void releaseDrawFont(fz_context *ctx, DrawFont &df)
{
	if (df.fd) {
		pdf_drop_font(ctx, df.fd);
		df.fd = nullptr;
	}
}

bool findEmbeddedResourceOnPage(fz_context *ctx, pdf_document *doc, int page,
								const std::string &wantRes, const std::string &wantBase,
								pdf_obj **outObj, std::string &outName)
{
	pdf_page *pg = nullptr;
	fz_try(ctx) {
		pg = pdf_load_page(ctx, doc, page);
		if (pg) {
			pdf_obj *fonts = pdf_dict_get(ctx, pdf_page_resources(ctx, pg), PDF_NAME(Font));
			if (pdf_is_dict(ctx, fonts)) {
				const int n = pdf_dict_len(ctx, fonts);
				const std::string wantClean = cleanBaseName(wantBase);
				// 第一优先：资源名 + BaseFont 同时匹配
				for (int pass = 0; pass < 3 && !*outObj; ++pass) {
					for (int i = 0; i < n; ++i) {
						pdf_obj *k = pdf_dict_get_key(ctx, fonts, i);
						pdf_obj *v = pdf_dict_get_val(ctx, fonts, i);
						if (!k || !v) continue;
						const std::string rn = pdf_to_name(ctx, k);
						const std::string bn = baseFontOf(ctx, v);
						const std::string bc = cleanBaseName(bn);
						bool match = false;
						if (pass == 0) {
							match = (!wantRes.empty() && rn == wantRes &&
									 (wantBase.empty() || bc == wantClean || bn == wantBase));
						} else if (pass == 1) {
							match = (!wantClean.empty() && bc == wantClean);
						} else {
							match = (!wantRes.empty() && rn == wantRes);
						}
						if (match) {
							*outObj = v;
							outName = rn;
							break;
						}
					}
				}
			}
		}
	}
	fz_always(ctx) {
		if (pg) pdf_drop_page(ctx, pg);
	}
	fz_catch(ctx) {
		*outObj = nullptr;
	}
	return *outObj != nullptr;
}

bool prepareDrawFont(fz_context *ctx, pdf_document *doc, int page, PageAccess &pa,
					 const PdfEditResolvedFont &resolved, const std::string &utf8Text,
					 PdfEditFontProvider &fonts, DrawFont &df, std::string &err)
{
	releaseDrawFont(ctx, df);
	df = DrawFont{};
	const std::vector<unsigned int> cps = decodeUtf8(utf8Text);

	if (resolved.embeddedReuse) {
		std::string chosenName;
		pdf_obj *fontObj = nullptr;
		// 先看目标页（本地字体字典）；若解析结果来自其它页则直接去来源页找，
		// 避免同名但子集不同的本页字体抢先匹配导致缺字
		if (pa.fonts && (resolved.embedPage < 0 || resolved.embedPage == page)) {
			const std::string wantBase = cleanBaseName(resolved.fontName);
			const int n = pdf_dict_len(ctx, pa.fonts);
			for (int pass = 0; pass < 2 && !fontObj; ++pass) {
				for (int i = 0; i < n; ++i) {
					pdf_obj *k = pdf_dict_get_key(ctx, pa.fonts, i);
					pdf_obj *v = pdf_dict_get_val(ctx, pa.fonts, i);
					if (!k || !v) continue;
					const std::string rn = pdf_to_name(ctx, k);
					const std::string bn = baseFontOf(ctx, v);
					if (pass == 0 && rn == resolved.embedResource &&
						(wantBase.empty() || cleanBaseName(bn) == wantBase)) {
						fontObj = v;
						chosenName = rn;
						break;
					}
					if (pass == 1 && !wantBase.empty() && cleanBaseName(bn) == wantBase) {
						fontObj = v;
						chosenName = rn;
						break;
					}
				}
			}
		}
		if (!fontObj) {
			// 目标页没有：优先查解析结果记录的来源页，再从文档其它页找同名字体资源，复制到目标页字体字典
			const int pageCount = pdf_count_pages(ctx, doc);
			auto copyFromPage = [&](int p) -> bool {
				pdf_obj *srcObj = nullptr;
				std::string srcName;
				if (!findEmbeddedResourceOnPage(ctx, doc, p, resolved.embedResource,
												resolved.fontName, &srcObj, srcName)) {
					return false;
				}
				// 写入前无条件克隆字体子字典，pa.fonts 可能是只读挂接的原页字体字典
				pa.fonts = ensureLocalSubdict(ctx, doc, pa, PDF_NAME(Font), err);
				if (!pa.fonts) return false;
				chosenName = uniqueResName(ctx, pa.fonts, "FScM5_e");
				int failed = 0;
				fz_try(ctx) {
					pdf_dict_puts(ctx, pa.fonts, chosenName.c_str(), srcObj);
				}
				fz_catch(ctx) {
					failed = 1;
					err = fz_caught_message(ctx);
				}
				if (failed) return false;
				fontObj = pdf_dict_gets(ctx, pa.fonts, chosenName.c_str());
				return fontObj != nullptr;
			};
			if (resolved.embedPage >= 0 && resolved.embedPage != page &&
				resolved.embedPage < pageCount && !fontObj) {
				copyFromPage(resolved.embedPage);
			}
			for (int p = 0; p < pageCount && !fontObj; ++p) {
				if (p == page || p == resolved.embedPage) continue;
				copyFromPage(p);
			}
		}
		if (!fontObj) {
			err = "文档内未找到可复用的嵌入字体资源: " + resolved.embedResource;
			return false;
		}

		int failed = 0;
		std::string msg;
		fz_try(ctx) {
			df.fd = pdf_load_font(ctx, doc, nullptr, fontObj);
		}
		fz_catch(ctx) {
			failed = 1;
			msg = fz_caught_message(ctx);
		}
		if (failed || !df.fd) {
			err = "加载嵌入字体失败: " + (msg.empty() ? resolved.embedResource : msg);
			return false;
		}
		df.mode = DrawFont::Embedded;
		df.resName = chosenName;
		df.bold = false;   // 复用嵌入字体不做描边伪粗，避免破坏原字形

		// 按 ToUnicode 建 U+→CID 反查；逐个实际字符确认字形轮廓非空
		int lookupFailed = 0;
		fz_try(ctx) {
			if (!df.fd->to_unicode) lookupFailed = 2;
			for (int cid = 0; cid <= 0xFFFF; ++cid) {
				const int u = pdf_lookup_cmap(df.fd->to_unicode, cid);
				if (u >= 0 && u <= 0x10FFFF) df.rev.emplace(static_cast<unsigned int>(u), cid);
			}
		}
		fz_catch(ctx) {
			lookupFailed = 1;
		}
		bool missing = (lookupFailed != 0);
		if (!missing) {
			for (unsigned int cp : cps) {
				if (cp == '\n' || cp == '\r') continue;
				unsigned int need = isSpaceCp(cp) ? ' ' : cp;
				auto it = df.rev.find(need);
				if (need == ' ' && it == df.rev.end()) it = df.rev.find(0xA0);
				if (it == df.rev.end()) {
					missing = true;
					break;
				}
				if (!isSpaceCp(cp)) {
					const int cid = it->second;
					int gid = 0;
					fz_rect gb = geom::emptyRect();
					int bfail = 0;
					fz_try(ctx) {
						gid = pdf_font_cid_to_gid(ctx, df.fd, cid);
						if (gid != 0) gb = fz_bound_glyph(ctx, df.fd->font, gid, geom::identityMatrix());
					}
					fz_catch(ctx) {
						bfail = 1;
					}
					if (bfail || gid == 0 || (gb.x1 - gb.x0) <= 1e-4f || (gb.y1 - gb.y0) <= 1e-4f) {
						missing = true;
						break;
					}
				}
			}
		}
		if (missing) {
			// 绘制期才发现缺字（例如令牌解析后文字变了）：整段切内置黑体兜底
			releaseDrawFont(ctx, df);
			PdfEditResolvedFont fb;
			std::string fbErr;
			if (!fonts.resolveForDraw(ctx, doc, page, nullptr, "", utf8Text, fb, fbErr)) {
				err = "嵌入字体缺字，且内置兜底字体解析失败: " + fbErr;
				return false;
			}
			return prepareDrawFont(ctx, doc, page, pa, fb, utf8Text, fonts, df, err);
		}
		df.ascent = 0.88f;
		return true;
	}

	// 新建 CID 字体（内置/系统/自定义文件）
	if (!resolved.fileBacked || resolved.filePath.empty()) {
		err = "字体解析结果既不是嵌入复用也不是可用字体文件";
		return false;
	}
	fz_font *fzFont = nullptr;
	pdf_obj *fontObj = nullptr;
	std::string fontErr;
	if (!fonts.getFileFont(ctx, doc, resolved.filePath, resolved.alias, &fzFont, &fontObj, fontErr)) {
		err = fontErr;
		return false;
	}
	// pa.fonts 可能是 openPage() 只读挂接的原页字体字典，写入前必须克隆
	pa.fonts = ensureLocalSubdict(ctx, doc, pa, PDF_NAME(Font), err);
	if (!pa.fonts) return false;
	const std::string name = uniqueResName(ctx, pa.fonts, "FScM5_");
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		pdf_dict_puts(ctx, pa.fonts, name.c_str(), fontObj);
		df.fd = pdf_load_font(ctx, doc, nullptr, fontObj);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed || !df.fd) {
		err = "注册新建字体资源失败: " + (msg.empty() ? resolved.alias : msg);
		return false;
	}
	df.mode = DrawFont::File;
	df.resName = name;
	df.fzFont = fzFont;
	df.bold = false;
	const float asc = fz_font_ascender(ctx, fzFont);
	if (std::isfinite(asc) && asc > 0.65f && asc < 1.5f) {
		df.ascent = std::min(1.0f, asc);
	}
	return true;
}

bool glyphForDraw(fz_context *ctx, DrawFont &df, unsigned int cp, int &cid, double &widthEm)
{
	unsigned int need = cp;
	if (cp == '\t' || cp == '\r') return false;
	if (need == ' ') need = ' ';
	if (df.mode == DrawFont::Embedded) {
		auto it = df.rev.find(need);
		if (it == df.rev.end() && need == ' ') it = df.rev.find(0xA0);
		if (it == df.rev.end()) return false;
		cid = it->second;
		const pdf_hmtx h = pdf_lookup_hmtx(ctx, df.fd, cid);
		widthEm = h.w > 0 ? static_cast<double>(h.w) / 1000.0 : 0.5;
		return true;
	}
	int gid = 0;
	int failed = 0;
	fz_try(ctx) {
		gid = fz_encode_character(ctx, df.fzFont, static_cast<int>(need));
	}
	fz_catch(ctx) {
		failed = 1;
	}
	if (failed || gid <= 0) return false;
	cid = gid;
	const pdf_hmtx h = pdf_lookup_hmtx(ctx, df.fd, cid);
	widthEm = h.w > 0 ? static_cast<double>(h.w) / 1000.0 : 0.5;
	return true;
}

// 把一段 UTF-8 排成多行（每行是 codepoint 列表）
std::vector<std::vector<unsigned int>> layoutLines(fz_context *ctx, DrawFont &df,
												   const std::string &utf8Text,
												   double fontSize, double lineHeight,
												   double maxWidth, bool autoWrap)
{
	std::vector<std::vector<unsigned int>> lines;
	const std::vector<unsigned int> cps = decodeUtf8(utf8Text);
	std::vector<std::vector<unsigned int>> paragraphs(1);
	for (unsigned int cp : cps) {
		if (cp == '\r') continue;
		if (cp == '\n') {
			paragraphs.emplace_back();
			continue;
		}
		paragraphs.back().push_back(cp);
	}
	(void)lineHeight;
	const double maxW = maxWidth > 0.0 ? maxWidth : 1e9;
	for (const std::vector<unsigned int> &para : paragraphs) {
		if (!autoWrap) {
			lines.push_back(para);
			continue;
		}
		std::vector<unsigned int> cur;
		double curW = 0.0;
		auto measureCp = [&](unsigned int cp) -> double {
			int cid = 0;
			double wEm = 0.5;
			if (!glyphForDraw(ctx, df, cp, cid, wEm)) wEm = 0.5;
			return wEm * fontSize;
		};
		for (unsigned int cp : para) {
			const unsigned int layoutCp = (cp == '\t') ? ' ' : cp;
			const double cw = measureCp(layoutCp);
			if (!cur.empty() && curW + cw > maxW + 1e-6) {
				// 词边界优先：回退到本行最后一个空格处断开；行内没有空格（CJK/超长单词）再按字硬断
				std::size_t brk = 0;
				for (std::size_t k = cur.size(); k > 0; --k) {
					if (isSpaceCp(cur[k - 1])) {
						brk = k - 1;
						break;
					}
				}
				if (brk == 0) {
					lines.push_back(cur);
					cur.clear();
					curW = 0.0;
					if (isSpaceCp(layoutCp)) continue;   // 行首吞掉折行空格
				} else {
					std::vector<unsigned int> rest(cur.begin() + static_cast<std::ptrdiff_t>(brk) + 1, cur.end());
					cur.resize(brk);
					while (!cur.empty() && isSpaceCp(cur.back())) cur.pop_back();   // 行尾不留空格
					lines.push_back(cur);
					cur = rest;
					curW = 0.0;
					for (unsigned int r : cur) curW += measureCp(r);
					// 注意：这里的断行空格在 cur 内部（rest 开头没有空格），不能吞掉；
					// 触发溢出的当前字符若本身是空格，它正是 rest 与后续字符之间的分隔，
					// 必须落到下一行开头临时占位，再由行尾可见空格规则处理，否则会出现 "textand"。
				}
			}
			cur.push_back(layoutCp);
			curW += cw;
		}
		lines.push_back(cur);
	}
	if (lines.empty()) lines.emplace_back();
	return lines;
}

std::string buildTextRunOps(fz_context *ctx, DrawFont &df, const std::vector<unsigned int> &cps,
							double fontSize)
{
	(void)fontSize;
	std::ostringstream hex;
	for (unsigned int cp : cps) {
		int cid = 0;
		double wEm = 0.5;
		if (!glyphForDraw(ctx, df, cp, cid, wEm)) cid = 0;   // .notdef 占位
		hex << hex4(cid);
	}
	return hex.str();
}

double measureLineWidth(fz_context *ctx, DrawFont &df, const std::vector<unsigned int> &cps, double fontSize)
{
	double total = 0.0;
	for (unsigned int cp : cps) {
		int cid = 0;
		double wEm = 0.5;
		if (glyphForDraw(ctx, df, (cp == '\t') ? ' ' : cp, cid, wEm)) total += wEm * fontSize;
		else total += 0.5 * fontSize;
	}
	return total;
}

// ---------------------------------------------------------------------------
// 图片
// ---------------------------------------------------------------------------

bool loadImageFromBytes(fz_context *ctx, const std::string &bytes, fz_image **out, std::string &err)
{
	*out = nullptr;
	fz_buffer *buf = nullptr;
	fz_image *img = nullptr;
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		buf = fz_new_buffer_from_copied_data(ctx,
											 reinterpret_cast<const unsigned char *>(bytes.data()),
											 bytes.size());
		img = fz_new_image_from_buffer(ctx, buf);
	}
	fz_always(ctx) {
		if (buf) fz_drop_buffer(ctx, buf);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed || !img) {
		err = "图片解码失败: " + (msg.empty() ? std::string("不支持的图片格式") : msg);
		return false;
	}
	*out = img;
	return true;
}

bool addImageResource(fz_context *ctx, pdf_document *doc, PageAccess &pa, pdf_obj *imObj,
					  std::string &resName, std::string &err)
{
	if (!pa.xobjects) pa.xobjects = ensureLocalSubdict(ctx, doc, pa, PDF_NAME(XObject), err);
	if (!pa.xobjects) return false;
	resName = uniqueResName(ctx, pa.xobjects, "ImScM5_");
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		pdf_dict_puts(ctx, pa.xobjects, resName.c_str(), imObj);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed) {
		err = msg.empty() ? "写入图片 XObject 资源失败" : msg;
		return false;
	}
	return true;
}

std::string imageDrawOps(PageAccess &pa, const Mat &imgMatrix, const std::string &imgResName,
						 const std::string &gsName)
{
	std::string ops = "q\n";
	ops += matStr(pa.top) + " cm\n";
	if (!gsName.empty()) ops += "/" + gsName + " gs\n";
	ops += matStr(imgMatrix) + " cm\n";
	ops += "/" + imgResName + " Do\nQ\n";
	return ops;
}

void fitImageRect(double imgW, double imgH, const OverlayRect &rect, bool keepAspect,
				  double &x, double &y, double &w, double &h)
{
	if (imgW <= 0.0 || imgH <= 0.0) {
		x = rect.x; y = rect.y; w = rect.w; h = rect.h;
		return;
	}
	if (!keepAspect) {
		x = rect.x; y = rect.y; w = rect.w; h = rect.h;
		return;
	}
	const double s = std::min(rect.w / imgW, rect.h / imgH);
	w = imgW * s;
	h = imgH * s;
	x = rect.x + (rect.w - w) * 0.5;
	y = rect.y + (rect.h - h) * 0.5;
}

} // namespace

bool overlayFillPolygons(fz_context *ctx, pdf_document *doc, int page, const std::vector<OverlayPolygon> &polys, unsigned int rgb, std::string &err)
{
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (polys.empty()) return true;
	PageAccess pa;
	if (!openPage(ctx, doc, page, pa, err)) return false;

	const double r = ((rgb >> 16) & 0xFF) / 255.0;
	const double g = ((rgb >> 8) & 0xFF) / 255.0;
	const double b = (rgb & 0xFF) / 255.0;
	std::string ops = "q\n" + matStr(pa.top) + " cm\n";
	ops += fmtNum(r) + " " + fmtNum(g) + " " + fmtNum(b) + " rg\n";
	for (const OverlayPolygon &poly : polys) {
		const std::vector<double> &xy = poly.xy;
		if (xy.size() < 6 || (xy.size() & 1u)) continue;
		ops += fmtNum(xy[0]) + " " + fmtNum(xy[1]) + " m\n";
		for (size_t i = 2; i + 1 < xy.size(); i += 2) {
			ops += fmtNum(xy[i]) + " " + fmtNum(xy[i + 1]) + " l\n";
		}
		ops += "h f\n";
	}
	ops += "Q\n";
	return appendPageContent(ctx, doc, pa.pageObj, ops, false, err);
}

bool overlayAddTextBox(fz_context *ctx, pdf_document *doc, int page, const OverlayRect &rect, const std::string &utf8Text, const OverlayTextStyle &styleIn, PdfEditFontProvider &fonts, std::string &err, int *outLineCount)
{
	if (outLineCount) *outLineCount = 0;
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (!std::isfinite(rect.x) || !std::isfinite(rect.y) ||
		!std::isfinite(rect.w) || !std::isfinite(rect.h) || rect.w <= 0.0 || rect.h <= 0.0) {
		err = "文本框矩形非法（宽高必须 > 0）";
		return false;
	}
	if (utf8Text.empty()) {
		err = "文本框内容为空";
		return false;
	}

	OverlayTextStyle style = styleIn;
	if (!std::isfinite(style.fontSizePt) || style.fontSizePt <= 0.0) style.fontSizePt = 12.0;
	style.fontSizePt = std::max(4.0, std::min(300.0, style.fontSizePt));
	if (!std::isfinite(style.lineHeight) || style.lineHeight <= 0.0) style.lineHeight = 1.2;
	style.lineHeight = std::max(0.8, std::min(5.0, style.lineHeight));
	if (!std::isfinite(style.opacity) || style.opacity <= 0.0) style.opacity = 1.0;
	style.opacity = std::max(0.01, std::min(1.0, style.opacity));
	if (style.alignment < 0) style.alignment = 0;
	if (style.alignment > 2) style.alignment = 2;
	if (style.fitMode == 1) {
		if (!std::isfinite(style.fitMinScale) || style.fitMinScale <= 0.0) style.fitMinScale = 0.5;
		if (style.fitMinScale > 1.0) style.fitMinScale = 1.0;
	} else {
		style.fitMode = 0;
	}

	PageAccess pa;
	if (!openPage(ctx, doc, page, pa, err)) return false;

	const double area[4] = {rect.x, rect.y, rect.w, rect.h};
	PdfEditResolvedFont resolved;
	if (!fonts.resolveForDraw(ctx, doc, page, area, style.fontRequest.c_str(), utf8Text, resolved, err)) {
		return false;
	}

	DrawFont df;
	if (!prepareDrawFont(ctx, doc, page, pa, resolved, utf8Text, fonts, df, err)) {
		return false;
	}

	double fontSize = style.fontSizePt;
	const double lineHeight = style.lineHeight;
	const double pad = 2.0;
	const bool rotated = std::isfinite(style.rotationDeg) && std::fabs(style.rotationDeg) > 0.01;
	// 旋转排版：文本沿旋转方向延伸，可用宽度取 rect 在文本方向上的投影（±90° 时即 rect.h），
	// 否则竖排文字的 rect.w 只有字高，会把整行挤成逐字一列。
	double maxWidth = std::max(1.0, rect.w - pad * 2.0);
	if (rotated) {
		const double rad = style.rotationDeg * 3.14159265358979323846 / 180.0;
		const double projW = std::fabs(rect.w * std::cos(rad)) + std::fabs(rect.h * std::sin(rad));
		maxWidth = std::max(1.0, projW - pad * 2.0);
	}
	std::vector<std::vector<unsigned int>> lines =
		layoutLines(ctx, df, utf8Text, fontSize, lineHeight, maxWidth, style.autoWrap != 0);
	// fitMode=1：最宽行超过可用宽度时按比例缩字号，下限 fitMinScale 倍；仍超宽交给下方裁剪兜底
	if (style.fitMode == 1) {
		double widest = 0.0;
		for (const std::vector<unsigned int> &ln : lines) {
			widest = std::max(widest, measureLineWidth(ctx, df, ln, fontSize));
		}
		if (widest > maxWidth + 1e-6) {
			fontSize *= std::max(style.fitMinScale, maxWidth / widest);
		}
	}

	const std::string gsName = ensureExtGState(ctx, doc, pa, style.opacity, err);
	if (style.opacity < 0.999 && gsName.empty()) {
		releaseDrawFont(ctx, df);
		return false;
	}
	if (outLineCount) *outLineCount = static_cast<int>(lines.size());

	// 自动换行时矩形高度可能装不下实际行数（宿主只能估算）：裁剪框按排版结果撑高，
	// 横向仍受 rect.w 约束（不扩宽），避免最后几行被裁掉
	double clipH = rect.h;
	if (style.autoWrap != 0 && style.fitMode == 0) {
		const double contentH = static_cast<double>(lines.size() - 1) * fontSize * lineHeight +
								fontSize * 1.2 + pad * 2.0;
		clipH = std::max(rect.h, contentH);
	}

	std::string ops;
	const double cr = style.hasColor ? style.colorR / 255.0 : 0.0;
	const double cg = style.hasColor ? style.colorG / 255.0 : 0.0;
	const double cb = style.hasColor ? style.colorB / 255.0 : 0.0;

	// 背景色块（可选）
	if (style.backgroundRgb >= 0) {
		const double br = ((style.backgroundRgb >> 16) & 0xFF) / 255.0;
		const double bg = ((style.backgroundRgb >> 8) & 0xFF) / 255.0;
		const double bb = (style.backgroundRgb & 0xFF) / 255.0;
		ops += "q\n" + matStr(pa.top) + " cm\n";
		if (!gsName.empty()) ops += "/" + gsName + " gs\n";
		ops += fmtNum(br) + " " + fmtNum(bg) + " " + fmtNum(bb) + " rg\n";
		ops += fmtNum(rect.x) + " " + fmtNum(rect.y) + " " + fmtNum(rect.w) + " " + fmtNum(rect.h) + " re f\nQ\n";
	}

	// 文本（裁剪到文本框矩形）
	ops += "q\n" + matStr(pa.top) + " cm\n";
	if (!gsName.empty()) ops += "/" + gsName + " gs\n";
	ops += fmtNum(cr) + " " + fmtNum(cg) + " " + fmtNum(cb) + " rg\n";
	if (style.bold && df.mode == DrawFont::File) {
		ops += fmtNum(cr) + " " + fmtNum(cg) + " " + fmtNum(cb) + " RG\n";
		ops += fmtNum(std::max(0.2, fontSize * 0.025)) + " w\n";
	}
	if (!rotated) ops += fmtNum(rect.x) + " " + fmtNum(rect.y) + " " + fmtNum(rect.w) + " " + fmtNum(clipH) + " re W n\n";
	ops += "BT\n";
	ops += "/" + df.resName + " " + fmtNum(fontSize) + " Tf\n";
	if (style.bold && df.mode == DrawFont::File) ops += "2 Tr\n";
	if (rotated) {
		// 以 rect 中心为旋转锚点，多行沿文本垂直方向居中堆叠、逐行沿文本方向居中
		const double cx = rect.x + rect.w * 0.5;
		const double cy = rect.y + rect.h * 0.5;
		const double lineStep = fontSize * lineHeight;
		const Mat base = matMul(matTranslate(cx, cy), matRotateDeg(style.rotationDeg));
		const double n = static_cast<double>(lines.size());
		for (size_t i = 0; i < lines.size(); ++i) {
			const double lineW = measureLineWidth(ctx, df, lines[i], fontSize);
			const double dy = (static_cast<double>(i) - (n - 1.0) * 0.5) * lineStep;
			Mat m = matMul(base, matTranslate(0.0, dy));
			m = matMul(m, matScale(1.0, -1.0));
			m = matMul(m, matTranslate(-lineW * 0.5, -fontSize * 0.30));
			ops += matStr(m) + " Tm <" + buildTextRunOps(ctx, df, lines[i], fontSize) + "> Tj\n";
		}
	} else {
		const double ascent = kOverlayTextBaselineAscent;
		for (size_t i = 0; i < lines.size(); ++i) {
			const double lineW = measureLineWidth(ctx, df, lines[i], fontSize);
			double x = rect.x + pad;
			if (style.alignment == 1) x = rect.x + (rect.w - lineW) * 0.5;
			else if (style.alignment == 2) x = rect.x + rect.w - pad - lineW;
			if (x < rect.x + pad) x = rect.x + pad;
			const double baseline = rect.y + fontSize * ascent + static_cast<double>(i) * fontSize * lineHeight;
			const Mat tm = matMul(matTranslate(x, baseline), matScale(1.0, -1.0));
			ops += matStr(tm) + " Tm <" + buildTextRunOps(ctx, df, lines[i], fontSize) + "> Tj\n";
		}
	}
	ops += "ET\nQ\n";

	releaseDrawFont(ctx, df);
	if (!appendPageContent(ctx, doc, pa.pageObj, ops, false, err)) return false;
	return true;
}

// 度量文本框视觉行数：与 overlayAddTextBox 完全同一套排版规则，但不追加内容流，
// 只可能向页面补充字体资源（Embedded 复用为同一资源名；File 模式仅多一个别名）。
bool overlayMeasureTextBoxLines(fz_context *ctx, pdf_document *doc, int page,
								const OverlayRect &rect, const std::string &utf8Text,
								const OverlayTextStyle &styleIn, PdfEditFontProvider &fonts,
								int &lineCount, std::string &err, double *outMaxLineWidth)
{
	lineCount = 0;
	if (outMaxLineWidth) *outMaxLineWidth = 0.0;
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (utf8Text.empty()) return true;
	if (!std::isfinite(rect.x) || !std::isfinite(rect.y) ||
		!std::isfinite(rect.w) || !std::isfinite(rect.h) || rect.w <= 0.0 || rect.h <= 0.0) {
		err = "文本框矩形非法（宽高必须 > 0）";
		return false;
	}

	OverlayTextStyle style = styleIn;
	if (!std::isfinite(style.fontSizePt) || style.fontSizePt <= 0.0) style.fontSizePt = 12.0;
	style.fontSizePt = std::max(4.0, std::min(300.0, style.fontSizePt));
	if (!std::isfinite(style.lineHeight) || style.lineHeight <= 0.0) style.lineHeight = 1.2;
	style.lineHeight = std::max(0.8, std::min(5.0, style.lineHeight));
	if (style.fitMode == 1) {
		if (!std::isfinite(style.fitMinScale) || style.fitMinScale <= 0.0) style.fitMinScale = 0.5;
		if (style.fitMinScale > 1.0) style.fitMinScale = 1.0;
	} else {
		style.fitMode = 0;
	}

	PageAccess pa;
	if (!openPage(ctx, doc, page, pa, err)) return false;

	const double area[4] = {rect.x, rect.y, rect.w, rect.h};
	PdfEditResolvedFont resolved;
	if (!fonts.resolveForDraw(ctx, doc, page, area, style.fontRequest.c_str(), utf8Text, resolved, err))
		return false;
	DrawFont df;
	if (!prepareDrawFont(ctx, doc, page, pa, resolved, utf8Text, fonts, df, err)) return false;

	double fontSize = style.fontSizePt;
	const double pad = 2.0;
	const bool rotated = std::isfinite(style.rotationDeg) && std::fabs(style.rotationDeg) > 0.01;
	// 与 overlayAddTextBox 保持同一套旋转/水平投影排版规则，否则旋转文本的度量与绘制会不一致
	double maxWidth = std::max(1.0, rect.w - pad * 2.0);
	if (rotated) {
		const double rad = style.rotationDeg * 3.14159265358979323846 / 180.0;
		const double projW = std::fabs(rect.w * std::cos(rad)) + std::fabs(rect.h * std::sin(rad));
		maxWidth = std::max(1.0, projW - pad * 2.0);
	}
	std::vector<std::vector<unsigned int>> lines =
		layoutLines(ctx, df, utf8Text, fontSize, style.lineHeight, maxWidth, style.autoWrap != 0);
	double widest = 0.0;
	for (const std::vector<unsigned int> &ln : lines) {
		widest = std::max(widest, measureLineWidth(ctx, df, ln, fontSize));
	}
	if (style.fitMode == 1) {
		if (widest > maxWidth + 1e-6) fontSize *= std::max(style.fitMinScale, maxWidth / widest);
	}
	lineCount = static_cast<int>(lines.size());
	if (outMaxLineWidth) *outMaxLineWidth = widest;
	releaseDrawFont(ctx, df);
	return true;
}

bool overlaySetFreeTextAppearance(fz_context *ctx, pdf_document *doc, int page,
								  struct pdf_annot *annot, const OverlayRect &rect,
								  const std::string &utf8Text,
								  const OverlayFreeTextStyle &styleIn,
								  PdfEditFontProvider &fonts, std::string &err)
{
	if (!ctx || !doc || !annot) {
		err = "FreeText 参数为空";
		return false;
	}
	if (utf8Text.empty()) {
		err = "FreeText 内容为空";
		return false;
	}
	OverlayFreeTextStyle style = styleIn;
	if (!std::isfinite(style.fontSizePt) || style.fontSizePt <= 0.0) style.fontSizePt = 12.0;
	style.fontSizePt = std::max(4.0, std::min(300.0, style.fontSizePt));
	if (!std::isfinite(style.lineHeight) || style.lineHeight <= 0.0) style.lineHeight = 1.2;
	style.lineHeight = std::max(0.8, std::min(5.0, style.lineHeight));
	if (style.alignment < 0) style.alignment = 0;
	if (style.alignment > 2) style.alignment = 2;
	if (!std::isfinite(style.strokeWidth) || style.strokeWidth < 0.0) style.strokeWidth = 0.0;
	style.strokeWidth = std::max(0.0, std::min(20.0, style.strokeWidth));

	PageAccess pa;
	if (!openPage(ctx, doc, page, pa, err)) return false;

	const double area[4] = {rect.x, rect.y, rect.w, rect.h};
	PdfEditResolvedFont resolved;
	if (!fonts.resolveForDraw(ctx, doc, page, area, "@document", utf8Text, resolved, err)) return false;
	DrawFont df;
	if (!prepareDrawFont(ctx, doc, page, pa, resolved, utf8Text, fonts, df, err)) return false;
	if (!pa.fonts) {
		releaseDrawFont(ctx, df);
		err = "FreeText 字体资源未写入页面";
		return false;
	}
	pdf_obj *fontObj = pdf_dict_gets(ctx, pa.fonts, df.resName.c_str());
	if (!fontObj) {
		releaseDrawFont(ctx, df);
		err = "FreeText 字体资源查找失败: " + df.resName;
		return false;
	}

	// FreeText /Rect 为页面用户空间坐标，作为 AP /BBox；外观流内容需按页面显示坐标
	// 排版后用 pa.top 映回页面用户空间（与 AddTextBox 共用同一套旋转/CropBox 坐标变换）。
	// 否则在 /Rotate 90/270 或裁剪页上，直接把 /Rect 当普通横向矩形会得到竖排/错位外观。
	pdf_obj *rectObj = pdf_dict_get(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(Rect));
	if (!pdf_is_array(ctx, rectObj) || pdf_array_len(ctx, rectObj) < 4) {
		releaseDrawFont(ctx, df);
		err = "FreeText 注解缺少有效 /Rect";
		return false;
	}
	const double x0 = pdf_to_real(ctx, pdf_array_get(ctx, rectObj, 0));
	const double y0 = pdf_to_real(ctx, pdf_array_get(ctx, rectObj, 1));
	const double x1 = pdf_to_real(ctx, pdf_array_get(ctx, rectObj, 2));
	const double y1 = pdf_to_real(ctx, pdf_array_get(ctx, rectObj, 3));
	if (!(x1 > x0) || !(y1 > y0)) {
		releaseDrawFont(ctx, df);
		err = "FreeText 注解 /Rect 非法";
		return false;
	}
	fz_rect dispBox = pdf_annot_rect(ctx, annot);
	if (!(dispBox.x1 > dispBox.x0) || !(dispBox.y1 > dispBox.y0)) {
		dispBox = fz_make_rect(static_cast<float>(rect.x), static_cast<float>(rect.y), static_cast<float>(rect.x + rect.w), static_cast<float>(rect.y + rect.h));
	}
	const double dx0 = dispBox.x0;
	const double dy0 = dispBox.y0;
	const double bw = dispBox.x1 - dispBox.x0;
	const double bh = dispBox.y1 - dispBox.y0;
	if (!(bw > 0.0) || !(bh > 0.0)) {
		releaseDrawFont(ctx, df);
		err = "FreeText 显示矩形非法";
		return false;
	}
	const double fontSize = style.fontSizePt;
	const double lineHeight = style.lineHeight;
	const double pad = 4.0;
	// FreeText 旋转语义：按 90° 步进归一化，将文本排版在交换宽高后的局部空间，
	// 再整体旋转回显示矩形中心，保证 /Rotate 有实际视觉效果且不超出文本框。
	int rotDeg = style.rotateDeg;
	rotDeg = ((rotDeg % 360) + 360) % 360;
	rotDeg = (static_cast<int>(std::lround(rotDeg / 90.0)) * 90) % 360;
	const bool swapDim = (rotDeg == 90 || rotDeg == 270);
	const double layoutW = swapDim ? bh : bw;
	const double layoutH = swapDim ? bw : bh;
	const double maxWidth = std::max(1.0, layoutW - pad * 2.0);
	const std::vector<std::vector<unsigned int>> lines = layoutLines(ctx, df, utf8Text, fontSize, lineHeight, maxWidth, true);
	const Mat textToDisplay = matMul(matTranslate(dx0 + bw * 0.5, dy0 + bh * 0.5), matMul(matRotateDeg(rotDeg), matTranslate(-layoutW * 0.5, -layoutH * 0.5)));

	const double cr = style.hasColor ? style.colorR / 255.0 : 0.0;
	const double cg = style.hasColor ? style.colorG / 255.0 : 0.0;
	const double cb = style.hasColor ? style.colorB / 255.0 : 0.0;
	const double ir = style.interiorR / 255.0;
	const double ig = style.interiorG / 255.0;
	const double ib = style.interiorB / 255.0;

	std::string ops = "q\n";
	ops += matStr(pa.top) + " cm\n";
	ops += fmtNum(dx0) + " " + fmtNum(dy0) + " " + fmtNum(bw) + " " + fmtNum(bh) + " re W n\n";
	if (style.hasInterior) {
		ops += fmtNum(ir) + " " + fmtNum(ig) + " " + fmtNum(ib) + " rg\n";
		ops += fmtNum(dx0) + " " + fmtNum(dy0) + " " + fmtNum(bw) + " " + fmtNum(bh) + " re f\n";
	}
	if (style.strokeWidth > 0.0) {
		const double sw = style.strokeWidth;
		const double inset = sw * 0.5;
		ops += "q\n" + fmtNum(cr) + " " + fmtNum(cg) + " " + fmtNum(cb) + " RG\n" +
			   fmtNum(sw) + " w\n";
		if (style.dash) ops += "[3 2] 0 d\n";
		ops += fmtNum(dx0 + inset) + " " + fmtNum(dy0 + inset) + " " +
			   fmtNum(std::max(0.0, bw - sw)) + " " + fmtNum(std::max(0.0, bh - sw)) + " re S\nQ\n";
	}
	ops += "q\n";
	ops += matStr(textToDisplay) + " cm\n";
	ops += "BT\n";
	ops += fmtNum(cr) + " " + fmtNum(cg) + " " + fmtNum(cb) + " rg\n";
	ops += "/" + df.resName + " " + fmtNum(fontSize) + " Tf\n";
	const double ascent = kOverlayTextBaselineAscent;
	for (size_t i = 0; i < lines.size(); ++i) {
		const double lineW = measureLineWidth(ctx, df, lines[i], fontSize);
		double x = pad;
		if (style.alignment == 1) x = (layoutW - lineW) * 0.5;
		else if (style.alignment == 2) x = layoutW - pad - lineW;
		if (x < pad) x = pad;
		const double baseline = pad + fontSize * ascent +
								static_cast<double>(i) * fontSize * lineHeight;
		const Mat tm = matMul(matTranslate(x, baseline), matScale(1.0, -1.0));
		ops += matStr(tm) + " Tm <" + buildTextRunOps(ctx, df, lines[i], fontSize) + "> Tj\n";
	}
	ops += "ET\nQ\nQ\n";

	pdf_obj *res = nullptr;
	pdf_obj *fontDict = nullptr;
	fz_buffer *buf = nullptr;
	fz_var(res);
	fz_var(fontDict);
	fz_var(buf);
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		buf = fz_new_buffer_from_copied_data(ctx, reinterpret_cast<const unsigned char *>(ops.data()), ops.size());
		res = pdf_new_dict(ctx, doc, 2);
		fontDict = pdf_new_dict(ctx, doc, 2);
		pdf_dict_puts(ctx, fontDict, df.resName.c_str(), fontObj);
		pdf_dict_put(ctx, res, PDF_NAME(Font), fontDict);
		pdf_drop_obj(ctx, fontDict);
		fontDict = nullptr;
		const fz_rect bbox = fz_make_rect(static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x1), static_cast<float>(y1));
		pdf_set_annot_appearance(ctx, annot, "N", nullptr, geom::identityMatrix(), bbox, res, buf);
		// /DA 也指向页面已注册的字体资源，外部编辑器重新生成外观时不会退回未嵌入的 ChinaS/Helv
		std::string da = "/" + df.resName + " " + fmtNum(fontSize) + " Tf " + fmtNum(cr) + " " + fmtNum(cg) + " " + fmtNum(cb) + " rg";
		pdf_dict_put_text_string(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(DA), da.c_str());
		if (rotDeg != 0) pdf_dict_put_int(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(Rotate), rotDeg);
	}
	fz_always(ctx) {
		if (fontDict) pdf_drop_obj(ctx, fontDict);
		if (res) pdf_drop_obj(ctx, res);
		if (buf) fz_drop_buffer(ctx, buf);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	releaseDrawFont(ctx, df);
	if (failed) {
		err = msg.empty() ? "生成 FreeText 外观流失败" : msg;
		return false;
	}
	return true;
}

bool overlayAddImage(fz_context *ctx, pdf_document *doc, int page, const OverlayRect &rect, const std::string &imgBytes, double opacity, int keepAspect, std::string &err)
{
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.w) || !std::isfinite(rect.h) || rect.w <= 0.0 || rect.h <= 0.0) {
		err = "图片矩形非法（宽高必须 > 0）";
		return false;
	}
	if (imgBytes.empty()) {
		err = "图片数据为空";
		return false;
	}
	if (!std::isfinite(opacity) || opacity <= 0.0) opacity = 1.0;
	opacity = std::max(0.01, std::min(1.0, opacity));

	PageAccess pa;
	if (!openPage(ctx, doc, page, pa, err)) return false;

	fz_image *image = nullptr;
	if (!loadImageFromBytes(ctx, imgBytes, &image, err)) return false;

	pdf_obj *imObj = nullptr;
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		imObj = pdf_add_image(ctx, doc, image);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed || !imObj) {
		if (image) fz_drop_image(ctx, image);
		err = "图片写入 PDF 失败: " + (msg.empty() ? std::string("pdf_add_image") : msg);
		return false;
	}
	const double imgW = static_cast<double>(image->w);
	const double imgH = static_cast<double>(image->h);
	fz_drop_image(ctx, image);

	std::string resName;
	bool ok = addImageResource(ctx, doc, pa, imObj, resName, err);
	pdf_drop_obj(ctx, imObj);
	if (!ok) return false;

	double x = rect.x, y = rect.y, w = rect.w, h = rect.h;
	fitImageRect(imgW, imgH, rect, keepAspect != 0, x, y, w, h);

	const std::string gsName = ensureExtGState(ctx, doc, pa, opacity, err);
	if (opacity < 0.999 && gsName.empty()) return false;

	// 图片单位方块 y 向上：在显示坐标里用 [w 0 0 -h x y+h] 定位到左上 (x,y)
	const Mat imgMat = matMul(matTranslate(x, y + h), matScale(w, -h));
	const std::string ops = imageDrawOps(pa, imgMat, resName, gsName);
	return appendPageContent(ctx, doc, pa.pageObj, ops, false, err);
}

bool overlayAddWatermark(fz_context *ctx, pdf_document *doc, const OverlayWatermarkStyle &styleIn, const std::vector<int> &pagesIn, const std::string &imgBytes, PdfEditFontProvider &fonts, std::string &err)
{
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	const bool hasText = !styleIn.text.empty();
	const bool hasImage = !imgBytes.empty();
	if (hasText == hasImage) {
		err = "文字水印与图片水印必须二选一";
		return false;
	}
	const int pageCount = pdf_count_pages(ctx, doc);
	std::vector<int> pages = pagesIn;
	if (pages.empty()) {
		for (int p = 0; p < pageCount; ++p) pages.push_back(p);
	}
	for (int p : pages) {
		if (p < 0 || p >= pageCount) {
			err = "水印页码越界: " + std::to_string(p);
			return false;
		}
	}

	OverlayWatermarkStyle style = styleIn;
	if (!std::isfinite(style.opacity) || style.opacity <= 0.0) style.opacity = 0.3;
	style.opacity = std::max(0.01, std::min(1.0, style.opacity));
	if (!std::isfinite(style.rotationDeg)) style.rotationDeg = -45.0;
	if (!std::isfinite(style.scale) || style.scale <= 0.0) style.scale = 0.35;
	style.scale = std::max(0.02, std::min(5.0, style.scale));
	if (!std::isfinite(style.fontSizePt) || style.fontSizePt <= 0.0) style.fontSizePt = 36.0;
	style.fontSizePt = std::max(4.0, std::min(300.0, style.fontSizePt));

	if (hasImage) {
		fz_image *image = nullptr;
		if (!loadImageFromBytes(ctx, imgBytes, &image, err)) return false;
		pdf_obj *imObj = nullptr;
		int failed = 0;
		std::string msg;
		fz_try(ctx) {
			imObj = pdf_add_image(ctx, doc, image);
		}
		fz_catch(ctx) {
			failed = 1;
			msg = fz_caught_message(ctx);
		}
		const double imgW = image ? static_cast<double>(image->w) : 0.0;
		const double imgH = image ? static_cast<double>(image->h) : 0.0;
		if (image) fz_drop_image(ctx, image);
		if (failed || !imObj) {
			err = "水印图片写入 PDF 失败: " + (msg.empty() ? std::string("pdf_add_image") : msg);
			return false;
		}

		bool okAll = true;
		for (int page : pages) {
			PageAccess pa;
			if (!openPage(ctx, doc, page, pa, err)) { okAll = false; break; }
			std::string resName;
			if (!addImageResource(ctx, doc, pa, imObj, resName, err)) { okAll = false; break; }
			const std::string gsName = ensureExtGState(ctx, doc, pa, style.opacity, err);
			if (style.opacity < 0.999 && gsName.empty()) { okAll = false; break; }

			const double pageW = pa.displayRect.x1 - pa.displayRect.x0;
			const double pageH = pa.displayRect.y1 - pa.displayRect.y0;
			const double aspect = (imgW > 0.0) ? (imgH / imgW) : 1.0;
			const double wmW = pageW * style.scale;
			const double wmH = wmW * aspect;

			std::string ops = "q\n" + matStr(pa.top) + " cm\n";
			if (!gsName.empty()) ops += "/" + gsName + " gs\n";
			if (style.tile != 0) {
				const double stepX = std::max(wmW * 1.6, 60.0);
				const double stepY = std::max(wmH * 1.8, 60.0);
				for (double cy = stepY * 0.5; cy < pageH + stepY; cy += stepY) {
					for (double cx = stepX * 0.5; cx < pageW + stepX; cx += stepX) {
						const Mat unit = matMul(matTranslate(-wmW * 0.5, wmH * 0.5), matScale(wmW, -wmH));
						const Mat m = matMul(matTranslate(cx, cy),
											 matMul(matRotateDeg(style.rotationDeg), unit));
						// 每个瓦片独立 q/Q，避免 cm 变换跨瓦片连乘
						ops += "q\n" + matStr(m) + " cm\n/" + resName + " Do\nQ\n";
					}
				}
			} else {
				const double cx = pageW * 0.5;
				const double cy = pageH * 0.5;
				const Mat unit = matMul(matTranslate(-wmW * 0.5, wmH * 0.5), matScale(wmW, -wmH));
				const Mat m = matMul(matTranslate(cx, cy),
									 matMul(matRotateDeg(style.rotationDeg), unit));
				ops += matStr(m) + " cm\n/" + resName + " Do\n";
			}
			ops += "Q\n";
			if (!appendPageContent(ctx, doc, pa.pageObj, ops, style.behindContent != 0, err)) {
				okAll = false;
				break;
			}
		}
		pdf_drop_obj(ctx, imObj);
		return okAll;
	}

	// 文字水印：内置字体（黑体），多页分别注册资源
	const double cr = style.hasColor ? style.colorR / 255.0 : 0.6;
	const double cg = style.hasColor ? style.colorG / 255.0 : 0.6;
	const double cb = style.hasColor ? style.colorB / 255.0 : 0.6;
	const int firstPage = pages.empty() ? 0 : pages.front();
	PdfEditResolvedFont resolved;
	if (!fonts.resolveForDraw(ctx, doc, firstPage, nullptr, "", style.text, resolved, err)) return false;

	for (int page : pages) {
		PageAccess pa;
		if (!openPage(ctx, doc, page, pa, err)) return false;
		DrawFont df;
		if (!prepareDrawFont(ctx, doc, page, pa, resolved, style.text, fonts, df, err)) return false;
		const std::string gsName = ensureExtGState(ctx, doc, pa, style.opacity, err);
		if (style.opacity < 0.999 && gsName.empty()) {
			releaseDrawFont(ctx, df);
			return false;
		}
		const double pageW = pa.displayRect.x1 - pa.displayRect.x0;
		const double pageH = pa.displayRect.y1 - pa.displayRect.y0;
		const double fontSize = style.fontSizePt;
		// 水印文字支持 \n 多行：按行拆分、逐行居中，整体绕中心旋转
		const std::vector<std::vector<unsigned int>> wmLines =
			layoutLines(ctx, df, style.text, fontSize, 1.0, 0.0, false);
		std::vector<double> wmLineWidths;
		wmLineWidths.reserve(wmLines.size());
		double textW = 1.0;
		for (const std::vector<unsigned int> &ln : wmLines) {
			const double lw = measureLineWidth(ctx, df, ln, fontSize);
			wmLineWidths.push_back(lw);
			textW = std::max(textW, lw);
		}
		const double wmLineStep = fontSize * 1.25;
		const double wmBlockH = std::max(fontSize, wmLineStep * static_cast<double>(wmLines.size()));

		std::string ops = "q\n" + matStr(pa.top) + " cm\n";
		if (!gsName.empty()) ops += "/" + gsName + " gs\n";
		ops += fmtNum(cr) + " " + fmtNum(cg) + " " + fmtNum(cb) + " rg\nBT\n/" + df.resName + " " +
			   fmtNum(fontSize) + " Tf\n";

		auto emitAt = [&](double cx, double cy) {
			// 以 (cx,cy) 为中心：T(cx,cy) * R * [逐行平移] * F * T(-行宽/2, -0.35*size)
			const Mat base = matMul(matTranslate(cx, cy), matRotateDeg(style.rotationDeg));
			for (size_t i = 0; i < wmLines.size(); ++i) {
				const double dy = (static_cast<double>(i) - (wmLines.size() - 1) * 0.5) * wmLineStep;
				Mat m = matMul(base, matTranslate(0.0, dy));
				m = matMul(m, matScale(1.0, -1.0));
				m = matMul(m, matTranslate(-wmLineWidths[i] * 0.5, -fontSize * 0.35));
				ops += matStr(m) + " Tm <" + buildTextRunOps(ctx, df, wmLines[i], fontSize) + "> Tj\n";
			}
		};

		if (style.tile != 0) {
			const double stepX = std::max(textW + 60.0, 120.0);
			const double stepY = std::max(wmBlockH + fontSize * 1.4, 64.0);
			for (double cy = stepY * 0.5; cy < pageH + stepY; cy += stepY) {
				for (double cx = stepX * 0.5; cx < pageW + stepX; cx += stepX) {
					emitAt(cx, cy);
				}
			}
		} else {
			emitAt(pageW * 0.5, pageH * 0.5);
		}
		ops += "ET\nQ\n";
		releaseDrawFont(ctx, df);
		if (!appendPageContent(ctx, doc, pa.pageObj, ops, style.behindContent != 0, err)) return false;
	}
	return true;
}

namespace {

// 取注解 /AP 外观流：/AP /N 直接是流，或 /N 为状态字典时按 /AS 取对应流（缺 /AS 取首个流）
pdf_obj *resolveAppearanceStream(fz_context *ctx, pdf_obj *annotObj)
{
	pdf_obj *ap = pdf_dict_get(ctx, annotObj, PDF_NAME(AP));
	if (!pdf_is_dict(ctx, ap)) return nullptr;
	pdf_obj *n = pdf_dict_get(ctx, ap, PDF_NAME(N));
	if (pdf_is_stream(ctx, n)) return n;
	if (pdf_is_dict(ctx, n) && !pdf_is_stream(ctx, n)) {
		pdf_obj *as = pdf_dict_get(ctx, annotObj, PDF_NAME(AS));
		if (pdf_is_name(ctx, as)) {
			pdf_obj *s = pdf_dict_get(ctx, n, as);
			if (pdf_is_stream(ctx, s)) return s;
		}
		const int len = pdf_dict_len(ctx, n);
		for (int i = 0; i < len; ++i) {
			pdf_obj *v = pdf_dict_get_val(ctx, n, i);
			if (pdf_is_stream(ctx, v)) return v;
		}
	}
	return nullptr;
}

// 矢量烘焙单页：把每个注解的 /AP 外观流作为页面 Form XObject 按 /Rect 映射写入内容流
bool flattenPageVector(fz_context *ctx, pdf_document *doc, int page, std::string &err)
{
	// 先刷新注解外观（新建/修改过的注解补齐 /AP）
	{
		pdf_page *pg = nullptr;
		int failed = 0;
		std::string msg;
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, page);
			if (pg) pdf_update_page(ctx, pg);
		}
		fz_always(ctx) {
			if (pg) pdf_drop_page(ctx, pg);
		}
		fz_catch(ctx) {
			failed = 1;
			const char *m = fz_caught_message(ctx);
			if (m) msg = m;
		}
		if (failed) {
			err = msg.empty() ? "刷新注解外观失败" : msg;
			return false;
		}
	}

	PageAccess pa;
	if (!openPage(ctx, doc, page, pa, err)) return false;
	pdf_obj *annots = pdf_dict_get(ctx, pa.pageObj, PDF_NAME(Annots));
	if (!pdf_is_array(ctx, annots) || pdf_array_len(ctx, annots) <= 0) return true;

	std::string ops;
	std::string loopErr;
	int loopFailed = 0;
	const int n = pdf_array_len(ctx, annots);
	fz_try(ctx) {
		for (int i = 0; i < n; ++i) {
			pdf_obj *a = pdf_array_get(ctx, annots, i);
			if (!pdf_is_dict(ctx, a)) continue;
			pdf_obj *sub = pdf_dict_get(ctx, a, PDF_NAME(Subtype));
			if (pdf_name_eq(ctx, sub, PDF_NAME(Widget))) {
				loopFailed = 2;
				loopErr = "该页含表单控件，FlattenAnnotations 暂不支持；请先使用 FlattenForm";
				break;
			}
			const int aflags = pdf_dict_get_int(ctx, a, PDF_NAME(F));
			if (aflags & (2 | 32)) continue;   // Hidden / NoView：渲染本就不画，仅移除
			if (pdf_name_eq(ctx, sub, PDF_NAME(Popup)) || pdf_name_eq(ctx, sub, PDF_NAME(Link))) continue;
			const fz_rect rect = pdf_dict_get_rect(ctx, a, PDF_NAME(Rect));
			if (!(rect.x1 > rect.x0) || !(rect.y1 > rect.y0)) continue;
			pdf_obj *ap = resolveAppearanceStream(ctx, a);
			if (!ap) continue;
			const fz_rect bbox = pdf_dict_get_rect(ctx, ap, PDF_NAME(BBox));
			if (!(bbox.x1 > bbox.x0) || !(bbox.y1 > bbox.y0)) continue;
			fz_matrix mat = geom::identityMatrix();
			if (pdf_is_array(ctx, pdf_dict_get(ctx, ap, PDF_NAME(Matrix))))
				mat = pdf_dict_get_matrix(ctx, ap, PDF_NAME(Matrix));
			const fz_rect tb = fz_transform_rect(bbox, mat);
			const double tw = tb.x1 - tb.x0;
			const double th = tb.y1 - tb.y0;
			const double rw = rect.x1 - rect.x0;
			const double rh = rect.y1 - rect.y0;
			if (!(tw > 0) || !(th > 0) || !(rw > 0) || !(rh > 0)) continue;

			if (!pa.xobjects) pa.xobjects = ensureLocalSubdict(ctx, doc, pa, PDF_NAME(XObject), err);
			if (!pa.xobjects) {
				loopFailed = 1;
				loopErr = err;
				break;
			}
			const std::string resName = uniqueResName(ctx, pa.xobjects, "ApScFlt_");
			// 外观流必须是 Form XObject 才能被 Do 引用
			pdf_dict_put(ctx, ap, PDF_NAME(Type), PDF_NAME(XObject));
			pdf_dict_put(ctx, ap, PDF_NAME(Subtype), PDF_NAME(Form));
			pdf_dict_puts(ctx, pa.xobjects, resName.c_str(), ap);

			// F 只做「Matrix 作用后的外观 BBox -> /Rect」映射；外观流自身 /Matrix 由 Do 执行时自动应用
			const Mat F = matMul(matTranslate(rect.x0, rect.y0),
								 matMul(matScale(rw / tw, rh / th), matTranslate(-tb.x0, -tb.y0)));
			ops += "q\n";
			ops += fmtNum(rect.x0) + " " + fmtNum(rect.y0) + " " +
				   fmtNum(rw) + " " + fmtNum(rh) + " re W n\n";
			ops += matStr(F) + " cm\n/" + resName + " Do\nQ\n";
		}
	}
	fz_catch(ctx) {
		loopFailed = 1;
		const char *m = fz_caught_message(ctx);
		loopErr = m ? m : "烘焙注解外观失败";
	}
	if (loopFailed) {
		err = loopErr.empty() ? "烘焙注解外观失败" : loopErr;
		return false;
	}
	if (!ops.empty() && !appendPageContent(ctx, doc, pa.pageObj, ops, false, err)) return false;

	int delFailed = 0;
	std::string delMsg;
	fz_try(ctx) {
		pdf_dict_del(ctx, pa.pageObj, PDF_NAME(Annots));
	}
	fz_catch(ctx) {
		delFailed = 1;
		const char *m = fz_caught_message(ctx);
		if (m) delMsg = m;
	}
	if (delFailed) {
		err = delMsg.empty() ? "移除已展平注解失败" : delMsg;
		return false;
	}
	return true;
}

// 整页 2x 栅格化（兼容旧 POC 行为）
bool flattenPageRaster(fz_context *ctx, pdf_document *doc, int page, std::string &err)
{
	const float scale = 2.0f;
	const double maxSidePx = 8192.0;
	const double maxPixels = 64.0 * 1024.0 * 1024.0;

	PageAccess pa;
	if (!openPage(ctx, doc, page, pa, err)) return false;
	const double outW = (pa.displayRect.x1 - pa.displayRect.x0) * scale;
	const double outH = (pa.displayRect.y1 - pa.displayRect.y0) * scale;
	if (!(outW > 0.0) || !(outH > 0.0) || outW > maxSidePx || outH > maxSidePx ||
		outW * outH > maxPixels) {
		err = "展平栅格尺寸超限（单边上限 8192px、总像素上限 64M）";
		return false;
	}
	pdf_obj *annots = pdf_dict_get(ctx, pa.pageObj, PDF_NAME(Annots));
	if (!pdf_is_array(ctx, annots) || pdf_array_len(ctx, annots) <= 0) return true;
	for (int i = 0; i < pdf_array_len(ctx, annots); ++i) {
		pdf_obj *a = pdf_array_get(ctx, annots, i);
		if (pdf_name_eq(ctx, pdf_dict_get(ctx, a, PDF_NAME(Subtype)), PDF_NAME(Widget))) {
			err = "该页含表单控件，FlattenAnnotations 暂不支持；请先使用 FlattenForm";
			return false;
		}
	}

	fz_pixmap *pix = nullptr;
	pdf_page *pg = nullptr;
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		pg = pdf_load_page(ctx, doc, page);
		if (pg) {
			pdf_update_page(ctx, pg);
			pix = fz_new_pixmap_from_page(ctx, reinterpret_cast<fz_page *>(pg),
										  fz_scale(scale, scale), fz_device_rgb(ctx), 0);
		}
	}
	fz_always(ctx) {
		if (pg) pdf_drop_page(ctx, pg);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed || !pix) {
		if (pix) fz_drop_pixmap(ctx, pix);
		err = "渲染页面（含注解）失败: " + msg;
		return false;
	}

	fz_image *img = nullptr;
	pdf_obj *imObj = nullptr;
	failed = 0;
	msg.clear();
	fz_try(ctx) {
		img = fz_new_image_from_pixmap(ctx, pix, nullptr);
		imObj = pdf_add_image(ctx, doc, img);
	}
	fz_always(ctx) {
		if (img) fz_drop_image(ctx, img);
		if (pix) fz_drop_pixmap(ctx, pix);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed || !imObj) {
		if (imObj) pdf_drop_obj(ctx, imObj);
		err = "展平位图写入 PDF 失败: " + msg;
		return false;
	}

	std::string resName;
	const bool ok = addImageResource(ctx, doc, pa, imObj, resName, err);
	pdf_drop_obj(ctx, imObj);
	if (!ok) return false;
	const double w = pa.displayRect.x1 - pa.displayRect.x0;
	const double h = pa.displayRect.y1 - pa.displayRect.y0;
	const Mat imgMat = matMul(matTranslate(0.0, h), matScale(w, -h));
	const std::string ops = imageDrawOps(pa, imgMat, resName, std::string());
	if (!appendPageContent(ctx, doc, pa.pageObj, ops, false, err)) return false;

	int delFailed = 0;
	msg.clear();
	fz_try(ctx) {
		pdf_dict_del(ctx, pa.pageObj, PDF_NAME(Annots));
	}
	fz_catch(ctx) {
		delFailed = 1;
		msg = fz_caught_message(ctx);
	}
	if (delFailed) {
		err = "删除已展平注解失败: " + msg;
		return false;
	}
	return true;
}

} // namespace

bool overlayFlattenAnnotations(fz_context *ctx, pdf_document *doc,
							   const std::vector<int> &pagesIn, int flags,
							   std::string &err,
							   const std::function<int(int, int, const char *)> &progress,
							   bool *cancelled)
{
	if (cancelled) *cancelled = false;
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (flags & ~PDF_EDIT_FLATTEN_RASTER) {
		err = "FlattenAnnotations 的 flags 仅支持 0（矢量烘焙）或 1（整页栅格）";
		return false;
	}
	const int pageCount = pdf_count_pages(ctx, doc);
	std::vector<int> pages = pagesIn;
	if (pages.empty()) {
		for (int p = 0; p < pageCount; ++p) pages.push_back(p);
	}
	for (int p : pages) {
		if (p < 0 || p >= pageCount) {
			err = "展平页码越界: " + std::to_string(p);
			return false;
		}
	}

	const bool raster = (flags & PDF_EDIT_FLATTEN_RASTER) != 0;
	const int total = static_cast<int>(pages.size());
	for (size_t idx = 0; idx < pages.size(); ++idx) {
		const int page = pages[idx];
		const bool ok = raster ? flattenPageRaster(ctx, doc, page, err)
							   : flattenPageVector(ctx, doc, page, err);
		if (!ok) return false;
		if (progress && progress(static_cast<int>(idx) + 1, total, "flatten-annotations") != 0) {
			if (cancelled) *cancelled = true;
			err = "已取消";
			return false;
		}
	}
	return true;
}

} // namespace scpdf
