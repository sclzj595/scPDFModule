#include "PdfEditRedactDeep.h"
#include "PdfEditRedactOps.h"
#include "PdfEditGeometry.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#include <mupdf/pdf/parse.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace scpdf {

namespace {

bool rectValid(const fz_rect &r)
{
	return (r.x1 > r.x0) && (r.y1 > r.y0);
}

fz_rect rectIntersect(fz_rect a, const fz_rect &b)
{
	a.x0 = std::max(a.x0, b.x0);
	a.y0 = std::max(a.y0, b.y0);
	a.x1 = std::min(a.x1, b.x1);
	a.y1 = std::min(a.y1, b.y1);
	return a;
}

std::vector<fz_rect> transformRects(const std::vector<fz_rect> &in, fz_matrix m)
{
	std::vector<fz_rect> out;
	out.reserve(in.size());
	for (const fz_rect &r : in) {
		if (!rectValid(r)) continue;
		const fz_rect t = fz_transform_rect(r, m);
		if (rectValid(t)) out.push_back(t);
	}
	return out;
}

// 把页面空间脱敏矩形集合映射到 Tiling Pattern cell 空间：
// 平铺单元位于 bbox + k*(XStep,YStep)，取所有与脱敏区相交的单元交集并平移回 cell 空间。
// 平铺数量过多时返回 false（调用方回退整 cell 脱敏，保证不漏）。
bool tileCellPreimage(const std::vector<fz_rect> &patRects, const fz_rect &bbox,
					  double xstep, double ystep, std::vector<fz_rect> &out)
{
	if (!(xstep > 1e-6) || !(ystep > 1e-6) || !rectValid(bbox)) return false;
	const double maxTiles = 512.0;
	for (const fz_rect &pr : patRects) {
		if (!rectValid(pr)) continue;
		const double kx0 = std::floor((pr.x0 - bbox.x1) / xstep) - 1.0;
		const double kx1 = std::ceil((pr.x1 - bbox.x0) / xstep) + 1.0;
		const double ky0 = std::floor((pr.y0 - bbox.y1) / ystep) - 1.0;
		const double ky1 = std::ceil((pr.y1 - bbox.y0) / ystep) + 1.0;
		const double nx = kx1 - kx0 + 1.0;
		const double ny = ky1 - ky0 + 1.0;
		if (nx <= 0.0 || ny <= 0.0 || nx * ny > maxTiles) return false;
		for (double ky = ky0; ky <= ky1; ky += 1.0) {
			for (double kx = kx0; kx <= kx1; kx += 1.0) {
				const double ox = kx * xstep;
				const double oy = ky * ystep;
				const fz_rect cell = { static_cast<float>(bbox.x0 + ox), static_cast<float>(bbox.y0 + oy),
									   static_cast<float>(bbox.x1 + ox), static_cast<float>(bbox.y1 + oy) };
				fz_rect is = rectIntersect(pr, cell);
				if (!rectValid(is)) continue;
				is.x0 -= static_cast<float>(ox);
				is.x1 -= static_cast<float>(ox);
				is.y0 -= static_cast<float>(oy);
				is.y1 -= static_cast<float>(oy);
				out.push_back(is);
				if (out.size() > 1024) return false;
			}
		}
	}
	return !out.empty();
}

// 用临时 scratch 页复用 MuPDF 脱敏过滤器过滤任意内容流（Form/Pattern）并写回原流。
// bbox 为内容自身坐标空间的可见范围（作为 scratch 页 MediaBox）；rects 为已映射到内容空间的脱敏区。
bool redactStreamContent(fz_context *ctx, pdf_document *doc, pdf_obj *streamObj,
						 const fz_rect &bbox, const std::vector<fz_rect> &rects, std::string &err)
{
	if (!streamObj || !pdf_is_stream(ctx, streamObj) || rects.empty()) return true;
	if (!rectValid(bbox)) return true;
	if (!pdf_is_indirect(ctx, streamObj)) return true;

	int failed = 0;
	std::string msg;
	fz_buffer *content = nullptr;
	pdf_document *scratch = nullptr;
	pdf_obj *graftedRes = nullptr;
	pdf_obj *pageObj = nullptr;
	pdf_page *pg = nullptr;
	fz_buffer *outBuf = nullptr;
	fz_var(content);
	fz_var(scratch);
	fz_var(graftedRes);
	fz_var(pageObj);
	fz_var(pg);
	fz_var(outBuf);
	fz_try(ctx) {
		content = pdf_load_stream(ctx, streamObj);
		scratch = pdf_create_document(ctx);
		pdf_obj *srcRes = pdf_dict_get(ctx, streamObj, PDF_NAME(Resources));
		if (pdf_is_dict(ctx, srcRes)) graftedRes = pdf_graft_object(ctx, scratch, srcRes);
		pageObj = pdf_add_page(ctx, scratch, bbox, 0, graftedRes, content);
		if (graftedRes) {
			pdf_drop_obj(ctx, graftedRes);
			graftedRes = nullptr;
		}
		pdf_insert_page(ctx, scratch, 0, pageObj);
		pg = pdf_load_page(ctx, scratch, 0);
		if (!pg) fz_throw(ctx, FZ_ERROR_FORMAT, "scratch 页加载失败");
		fz_rect mb;
		fz_matrix ctm = geom::identityMatrix();
		pdf_page_transform(ctx, pg, &mb, &ctm);
		for (const fz_rect &r : rects) {
			if (!rectValid(r)) continue;
			const fz_rect dr = fz_transform_rect(r, ctm);
			pdf_annot *annot = pdf_create_annot(ctx, pg, PDF_ANNOT_REDACT);
			if (!annot) continue;
			pdf_set_annot_rect(ctx, annot, dr);
			pdf_redact_options ropt = { 0, PDF_REDACT_IMAGE_PIXELS,
										PDF_REDACT_LINE_ART_REMOVE_IF_COVERED,
										PDF_REDACT_TEXT_REMOVE };
			pdf_apply_redaction(ctx, annot, &ropt);
			pdf_drop_annot(ctx, annot);
		}
		pdf_drop_page(ctx, pg);
		pg = nullptr;

		pdf_obj *contents = pdf_dict_get(ctx, pageObj, PDF_NAME(Contents));
		if (pdf_is_array(ctx, contents)) {
			outBuf = fz_new_buffer(ctx, 256);
			const int n = pdf_array_len(ctx, contents);
			for (int i = 0; i < n; ++i) {
				fz_buffer *b = pdf_load_stream(ctx, pdf_array_get(ctx, contents, i));
				if (!b) continue;
				fz_append_buffer(ctx, outBuf, b);
				fz_drop_buffer(ctx, b);
			}
		} else {
			outBuf = pdf_load_stream(ctx, contents);
		}
		if (!outBuf) outBuf = fz_new_buffer(ctx, 0);
		pdf_update_stream(ctx, doc, streamObj, outBuf, 1);
	}
	fz_always(ctx) {
		if (pg) pdf_drop_page(ctx, pg);
		if (outBuf) fz_drop_buffer(ctx, outBuf);
		if (graftedRes) pdf_drop_obj(ctx, graftedRes);
		if (pageObj) pdf_drop_obj(ctx, pageObj);
		if (content) fz_drop_buffer(ctx, content);
		if (scratch) pdf_drop_document(ctx, scratch);
	}
	fz_catch(ctx) {
		failed = 1;
		const char *m = fz_caught_message(ctx);
		if (m) msg = m;
	}
	if (failed) {
		err = msg.empty() ? "深层资源脱敏失败" : msg;
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// 内容流扫描：跟踪 CTM / 字体 / 资源使用，收集 Pattern、SMask、Type3 信息
// ---------------------------------------------------------------------------

struct TargetStream {
	pdf_obj *obj = nullptr;       // 借用引用（文档存活期间有效）
	fz_rect bbox = { 0, 0, 0, 0 };   // 流自身坐标空间的可视范围
	std::vector<fz_rect> rects;   // 已映射到流空间、待脱敏的矩形
};

// 待脱敏矩形过多时退化为整块脱敏（保守，避免构造大量注解）
void appendTargetRects(TargetStream &t, const std::vector<fz_rect> &extra)
{
	t.rects.insert(t.rects.end(), extra.begin(), extra.end());
	if (t.rects.size() > 2048) {
		t.rects.clear();
		t.rects.push_back(t.bbox);
	}
}

struct ScanTask {
	pdf_obj *stream = nullptr;
	pdf_obj *resources = nullptr;
	fz_matrix toPage = { 1, 0, 0, 1, 0, 0 };   // 流起始坐标空间 -> 页面用户空间
	int depth = 0;
};

struct ScanResult {
	std::map<int, TargetStream> masks;              // SMask Form xref -> 待脱敏区
	std::map<int, TargetStream> patterns;           // Tiling Pattern xref -> 待脱敏区
	std::map<int, pdf_obj *> type3Fonts;            // Type3 字体 xref -> 字体对象（借用）
	std::map<int, std::set<int>> type3Used;         // Type3 字体 xref -> 实际显示用到的字符码
	std::map<int, int> visitCount;                  // 流 xref -> 已扫描次数（防环/防爆炸）
};

const int kMaxScanDepth = 12;
const int kMaxVisitsPerStream = 64;
const int kMaxScanTasks = 4096;

fz_matrix dictMatrixOrIdentity(fz_context *ctx, pdf_obj *dict, pdf_obj *key)
{
	if (pdf_is_array(ctx, pdf_dict_get(ctx, dict, key)))
		return pdf_dict_get_matrix(ctx, dict, key);
	return geom::identityMatrix();
}

// 在资源字典的分类子字典（Font/XObject/Pattern/ExtGState）里按名字取条目
bool lookupResource(fz_context *ctx, pdf_obj *resources, pdf_obj *category,
					const std::string &name, pdf_obj *&out)
{
	out = nullptr;
	if (name.empty() || !resources || !pdf_is_dict(ctx, resources)) return false;
	pdf_obj *sub = pdf_dict_get(ctx, resources, category);
	if (!sub || pdf_is_null(ctx, sub)) return false;
	if (pdf_is_indirect(ctx, sub)) sub = pdf_resolve_indirect(ctx, sub);
	if (!sub || pdf_is_null(ctx, sub)) return false;
	pdf_obj *v = pdf_dict_gets(ctx, sub, name.c_str());
	if (!v || pdf_is_null(ctx, v)) return false;
	out = v;
	return true;
}

// 扫描单个内容流（页面 Contents / Form XObject / Pattern），子流压入 queue 迭代处理
bool scanOneStream(fz_context *ctx, pdf_document *doc, ScanResult &sc, const std::vector<fz_rect> &userRects,
				   const ScanTask &task, std::vector<ScanTask> &queue, std::string &err)
{
	(void)doc;
	pdf_obj *streamObj = task.stream;
	pdf_obj *resources = task.resources;
	if (!streamObj || !pdf_is_stream(ctx, streamObj)) return true;

	int failed = 0;
	std::string msg;
	fz_buffer *buf = nullptr;
	fz_stream *stm = nullptr;
	bool lexInit = false;
	pdf_lexbuf lex;
	std::memset(&lex, 0, sizeof(lex));

	// 词法状态（在 fz_try 外声明，避免 longjmp 跳过析构）
	fz_matrix C = task.toPage;
	struct GState {
		fz_matrix C;
		int font;
	};
	std::vector<GState> gstack;
	int curFont = 0;                 // 当前 Type3 字体 xref（0 = 非 Type3/未设置）
	std::string lastName;
	std::vector<unsigned char> pending;
	std::vector<float> nums;

	fz_var(buf);
	fz_var(stm);
	fz_try(ctx) {
		buf = pdf_load_stream(ctx, streamObj);
		stm = fz_open_buffer(ctx, buf);
		pdf_lexbuf_init(ctx, &lex, PDF_LEXBUF_SMALL);
		lexInit = true;
		for (;;) {
			const pdf_token tok = pdf_lex(ctx, stm, &lex);
			if (tok == PDF_TOK_EOF || tok == PDF_TOK_ERROR) break;
			if (tok == PDF_TOK_NAME) {
				lastName.assign(lex.scratch, lex.len);
				nums.clear();
				continue;
			}
			if (tok == PDF_TOK_INT) {
				if (nums.size() < 32) nums.push_back(static_cast<float>(lex.i));
				continue;
			}
			if (tok == PDF_TOK_REAL) {
				if (nums.size() < 32) nums.push_back(lex.f);
				continue;
			}
			if (tok == PDF_TOK_STRING) {
				for (size_t k = 0; k < lex.len; ++k)
					pending.push_back(static_cast<unsigned char>(lex.scratch[k]));
				continue;
			}
			if (tok != PDF_TOK_KEYWORD) continue;   // 数组/字典定界符：保留 pending（TJ 数组内字符串）
			const std::string kw(lex.scratch, lex.len);

			if (kw == "cm") {
				if (nums.size() >= 6) {
					fz_matrix m;
					const size_t b = nums.size() - 6;
					m.a = nums[b + 0];
					m.b = nums[b + 1];
					m.c = nums[b + 2];
					m.d = nums[b + 3];
					m.e = nums[b + 4];
					m.f = nums[b + 5];
					C = fz_concat(m, C);
				}
				nums.clear();
				lastName.clear();
				pending.clear();
				continue;
			}
			if (kw == "q") {
				gstack.push_back(GState{ C, curFont });
				nums.clear();
				lastName.clear();
				pending.clear();
				continue;
			}
			if (kw == "Q") {
				if (!gstack.empty()) {
					C = gstack.back().C;
					curFont = gstack.back().font;
					gstack.pop_back();
				}
				nums.clear();
				lastName.clear();
				pending.clear();
				continue;
			}
			if (kw == "Tf") {
				const std::string fontName = lastName;
				nums.clear();
				lastName.clear();
				pending.clear();
				curFont = 0;
				pdf_obj *f = nullptr;
				if (lookupResource(ctx, resources, PDF_NAME(Font), fontName, f) &&
					pdf_name_eq(ctx, pdf_dict_get(ctx, f, PDF_NAME(Subtype)), PDF_NAME(Type3))) {
					const int num = pdf_is_indirect(ctx, f) ? pdf_to_num(ctx, f) : 0;
					if (num > 0) {
						sc.type3Fonts[num] = f;
						curFont = num;
					}
				}
				continue;
			}
			if (kw == "Tj" || kw == "TJ" || kw == "'" || kw == "\"") {
				if (curFont != 0 && !pending.empty()) {
					std::set<int> &codes = sc.type3Used[curFont];
					for (unsigned char c : pending) codes.insert(static_cast<int>(c));
				}
				nums.clear();
				lastName.clear();
				pending.clear();
				continue;
			}
			if (kw == "gs") {
				const std::string gsName = lastName;
				nums.clear();
				lastName.clear();
				pending.clear();
				pdf_obj *gs = nullptr;
				if (!lookupResource(ctx, resources, PDF_NAME(ExtGState), gsName, gs)) continue;
				pdf_obj *sm = pdf_dict_get(ctx, gs, PDF_NAME(SMask));
				if (!sm || pdf_is_null(ctx, sm)) continue;
				if (pdf_is_indirect(ctx, sm)) sm = pdf_resolve_indirect(ctx, sm);
				if (!sm || pdf_is_null(ctx, sm)) continue;
				pdf_obj *g = pdf_dict_get(ctx, sm, PDF_NAME(G));
				if (!g || !pdf_is_stream(ctx, g)) continue;
				if (!pdf_name_eq(ctx, pdf_dict_get(ctx, g, PDF_NAME(Subtype)), PDF_NAME(Form))) continue;
				const fz_rect bbox = pdf_dict_get_rect(ctx, g, PDF_NAME(BBox));
				if (!rectValid(bbox)) continue;
				const fz_matrix fm = dictMatrixOrIdentity(ctx, g, PDF_NAME(Matrix));
				const fz_matrix T = fz_concat(fm, C);      // 软蒙版 Form 空间 -> 页面用户空间
				const std::vector<fz_rect> mapped = transformRects(userRects, fz_invert_matrix(T));
				if (mapped.empty()) continue;
				const int num = pdf_to_num(ctx, g);
				if (num <= 0) continue;
				TargetStream &tg = sc.masks[num];
				if (!tg.obj) {
					tg.obj = g;
					tg.bbox = bbox;
				}
				appendTargetRects(tg, mapped);
				pdf_obj *subRes = pdf_dict_get(ctx, g, PDF_NAME(Resources));
				if (!pdf_is_dict(ctx, subRes)) subRes = resources;
				queue.push_back(ScanTask{ g, subRes, T, task.depth + 1 });
				continue;
			}
			if (kw == "Do") {
				const std::string xoName = lastName;
				nums.clear();
				lastName.clear();
				pending.clear();
				pdf_obj *xo = nullptr;
				if (!lookupResource(ctx, resources, PDF_NAME(XObject), xoName, xo)) continue;
				if (!pdf_is_stream(ctx, xo)) continue;
				if (!pdf_name_eq(ctx, pdf_dict_get(ctx, xo, PDF_NAME(Subtype)), PDF_NAME(Form))) continue;
				const fz_matrix fm = dictMatrixOrIdentity(ctx, xo, PDF_NAME(Matrix));
				const fz_matrix T = fz_concat(fm, C);
				pdf_obj *subRes = pdf_dict_get(ctx, xo, PDF_NAME(Resources));
				if (!pdf_is_dict(ctx, subRes)) subRes = resources;
				queue.push_back(ScanTask{ xo, subRes, T, task.depth + 1 });
				continue;
			}
			if (kw == "scn" || kw == "SCN") {
				const std::string patName = lastName;
				nums.clear();
				lastName.clear();
				pending.clear();
				pdf_obj *pat = nullptr;
				if (!lookupResource(ctx, resources, PDF_NAME(Pattern), patName, pat)) continue;
				if (!pdf_is_stream(ctx, pat)) continue;
				if (pdf_dict_get_int(ctx, pat, PDF_NAME(PatternType)) != 1) continue;
				const fz_rect bbox = pdf_dict_get_rect(ctx, pat, PDF_NAME(BBox));
				if (!rectValid(bbox)) continue;
				const fz_matrix pm = dictMatrixOrIdentity(ctx, pat, PDF_NAME(Matrix));
				const fz_matrix T = fz_concat(pm, C);      // pattern 空间 -> 页面用户空间
				const std::vector<fz_rect> patRects = transformRects(userRects, fz_invert_matrix(T));
				const double xstep = pdf_dict_get_real(ctx, pat, PDF_NAME(XStep));
				const double ystep = pdf_dict_get_real(ctx, pat, PDF_NAME(YStep));
				std::vector<fz_rect> cellRects;
				if (!patRects.empty() && tileCellPreimage(patRects, bbox, xstep, ystep, cellRects)) {
					const int num = pdf_to_num(ctx, pat);
					if (num > 0) {
						TargetStream &tg = sc.patterns[num];
						if (!tg.obj) {
							tg.obj = pat;
							tg.bbox = bbox;
						}
						appendTargetRects(tg, cellRects);
					}
				}
				pdf_obj *subRes = pdf_dict_get(ctx, pat, PDF_NAME(Resources));
				if (!pdf_is_dict(ctx, subRes)) subRes = resources;
				queue.push_back(ScanTask{ pat, subRes, T, task.depth + 1 });
				continue;
			}
			// 其它操作符：消费操作数
			nums.clear();
			lastName.clear();
			pending.clear();
		}
	}
	fz_always(ctx) {
		if (stm) fz_drop_stream(ctx, stm);
		if (buf) fz_drop_buffer(ctx, buf);
		if (lexInit) pdf_lexbuf_fin(ctx, &lex);
	}
	fz_catch(ctx) {
		failed = 1;
		const char *m = fz_caught_message(ctx);
		if (m) msg = m;
	}
	if (failed) {
		err = msg.empty() ? "扫描内容流失败" : msg;
		return false;
	}
	return true;
}

// 扫描页面（及其引用的 Form/Pattern/SMask）收集深层资源使用信息
bool scanPageDeep(fz_context *ctx, pdf_document *doc, pdf_obj *pageObj, pdf_obj *resources,
				  const std::vector<fz_rect> &userRects, ScanResult &sc, std::string &err)
{
	pdf_obj *contents = pdf_dict_get(ctx, pageObj, PDF_NAME(Contents));
	std::vector<ScanTask> tasks;
	const fz_matrix start = geom::identityMatrix();
	if (pdf_is_array(ctx, contents)) {
		const int n = pdf_array_len(ctx, contents);
		for (int i = 0; i < n; ++i) {
			pdf_obj *s = pdf_array_get(ctx, contents, i);
			if (s && pdf_is_stream(ctx, s)) tasks.push_back(ScanTask{ s, resources, start, 0 });
		}
	} else if (contents && pdf_is_stream(ctx, contents)) {
		tasks.push_back(ScanTask{ contents, resources, start, 0 });
	}

	int scanned = 0;
	while (!tasks.empty()) {
		const ScanTask t = tasks.back();
		tasks.pop_back();
		if (!t.stream || !pdf_is_stream(ctx, t.stream) || t.depth > kMaxScanDepth) continue;
		if (++scanned > kMaxScanTasks) break;
		const int num = pdf_is_indirect(ctx, t.stream) ? pdf_to_num(ctx, t.stream) : 0;
		if (num > 0) {
			int &vc = sc.visitCount[num];
			if (++vc > kMaxVisitsPerStream) continue;
		}
		if (!scanOneStream(ctx, doc, sc, userRects, t, tasks, err)) return false;
	}
	return true;
}

// 构建 Type3 字体「字符码 -> CharProc 名」映射（来自 /Encoding /Differences）
std::map<std::string, std::vector<int>> charProcNameToCodes(fz_context *ctx, pdf_obj *fontObj)
{
	std::map<std::string, std::vector<int>> out;
	pdf_obj *enc = pdf_dict_get(ctx, fontObj, PDF_NAME(Encoding));
	if (!enc || pdf_is_null(ctx, enc)) return out;
	if (pdf_is_indirect(ctx, enc)) enc = pdf_resolve_indirect(ctx, enc);
	if (!enc || pdf_is_null(ctx, enc)) return out;
	pdf_obj *diff = pdf_dict_get(ctx, enc, PDF_NAME(Differences));
	if (!pdf_is_array(ctx, diff)) return out;
	int cur = 0;
	const int n = pdf_array_len(ctx, diff);
	for (int i = 0; i < n; ++i) {
		pdf_obj *it = pdf_array_get(ctx, diff, i);
		if (pdf_is_int(ctx, it)) {
			cur = pdf_to_int(ctx, it);
		} else if (pdf_is_name(ctx, it)) {
			const char *nm = pdf_to_name(ctx, it);
			if (nm && cur >= 0 && cur <= 255) out[nm].push_back(cur);
			++cur;
		}
	}
	return out;
}

bool clearType3UnusedCharProcs(fz_context *ctx, pdf_document *doc,
							   const std::map<int, pdf_obj *> &fonts,
							   const std::map<int, std::set<int>> &usage, std::string &err)
{
	for (const auto &fk : fonts) {
		pdf_obj *font = fk.second;
		if (!font || !pdf_is_dict(ctx, font)) continue;
		pdf_obj *cp = pdf_dict_get(ctx, font, PDF_NAME(CharProcs));
		if (!cp || pdf_is_null(ctx, cp)) continue;
		if (pdf_is_indirect(ctx, cp)) cp = pdf_resolve_indirect(ctx, cp);
		if (!cp || pdf_is_null(ctx, cp)) continue;
		const std::map<std::string, std::vector<int>> nameToCodes = charProcNameToCodes(ctx, font);
		if (nameToCodes.empty()) continue;   // 无 Differences 无法可靠映射，保守跳过
		std::set<int> usedCodes;
		const auto it = usage.find(fk.first);
		if (it != usage.end()) usedCodes = it->second;

		// 先收集「仍在使用中」的字形所引用的流对象，避免共享流被误清空
		std::set<int> keepStreamNums;
		std::set<std::string> usedNames;
		for (const auto &kv : nameToCodes) {
			bool used = false;
			for (int code : kv.second) {
				if (usedCodes.count(code)) {
					used = true;
					break;
				}
			}
			if (!used) continue;
			usedNames.insert(kv.first);
			pdf_obj *s = pdf_dict_gets(ctx, cp, kv.first.c_str());
			if (s && pdf_is_indirect(ctx, s)) keepStreamNums.insert(pdf_to_num(ctx, s));
		}

		const int n = pdf_dict_len(ctx, cp);
		for (int i = 0; i < n; ++i) {
			pdf_obj *key = pdf_dict_get_key(ctx, cp, i);
			if (!key || !pdf_is_name(ctx, key)) continue;
			const char *nm = pdf_to_name(ctx, key);
			if (!nm) continue;
			if (usedNames.count(nm)) continue;
			pdf_obj *s = pdf_dict_get_val(ctx, cp, i);
			if (!s || !pdf_is_stream(ctx, s)) continue;
			if (pdf_is_indirect(ctx, s) && keepStreamNums.count(pdf_to_num(ctx, s))) continue;   // 共享流仍被已用字形引用

			int failed = 0;
			std::string msg;
			fz_buffer *empty = nullptr;
			fz_var(empty);
			fz_try(ctx) {
				empty = fz_new_buffer(ctx, 0);
				pdf_update_stream(ctx, doc, s, empty, 1);
			}
			fz_always(ctx) {
				if (empty) fz_drop_buffer(ctx, empty);
			}
			fz_catch(ctx) {
				failed = 1;
				const char *m = fz_caught_message(ctx);
				if (m) msg = m;
			}
			if (failed) {
				err = msg.empty() ? "清理 Type3 CharProcs 失败" : msg;
				return false;
			}
		}
	}
	return true;
}

// 页面显示坐标脱敏标记 -> 页面 PDF 用户空间矩形；同时取页面对象与资源字典
bool pageUserRects(fz_context *ctx, pdf_document *doc, int page, const std::vector<RedactMark> &marks,
				   std::vector<fz_rect> &userRects, pdf_obj *&pageObj, pdf_obj *&resources, std::string &err)
{
	userRects.clear();
	pageObj = nullptr;
	resources = nullptr;
	pdf_page *pg = nullptr;
	fz_rect pageMb = { 0, 0, 0, 0 };
	fz_matrix pageCtm = geom::identityMatrix();
	int failed = 0;
	std::string msg;
	fz_var(pg);
	fz_try(ctx) {
		pg = pdf_load_page(ctx, doc, page);
		if (!pg) fz_throw(ctx, FZ_ERROR_FORMAT, "加载脱敏页失败");
		pdf_page_transform(ctx, pg, &pageMb, &pageCtm);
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
		err = msg.empty() ? "加载脱敏页失败" : msg;
		return false;
	}

	const fz_matrix invPageCtm = fz_invert_matrix(pageCtm);
	userRects.reserve(marks.size());
	for (const RedactMark &m : marks) {
		fz_rect disp;
		if (m.isQuad) {
			disp = geom::quadBounds(geom::toFzQuad(m.quad));
		} else {
			disp.x0 = static_cast<float>(m.rect.x);
			disp.y0 = static_cast<float>(m.rect.y);
			disp.x1 = static_cast<float>(m.rect.x + m.rect.w);
			disp.y1 = static_cast<float>(m.rect.y + m.rect.h);
		}
		if (!rectValid(disp)) continue;
		const fz_rect ur = fz_transform_rect(disp, invPageCtm);
		if (rectValid(ur)) userRects.push_back(ur);
	}
	pageObj = pdf_lookup_page_obj(ctx, doc, page);
	if (pageObj) resources = pdf_dict_get(ctx, pageObj, PDF_NAME(Resources));
	return true;
}

} // namespace

bool redactDeepPre(fz_context *ctx, pdf_document *doc, int page,
				   const std::vector<RedactMark> &marks, std::string &err)
{
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (marks.empty()) return true;

	std::vector<fz_rect> userRects;
	pdf_obj *pageObj = nullptr;
	pdf_obj *resources = nullptr;
	if (!pageUserRects(ctx, doc, page, marks, userRects, pageObj, resources, err)) return false;
	if (!pageObj || userRects.empty()) return true;

	ScanResult sc;
	if (!scanPageDeep(ctx, doc, pageObj, resources, userRects, sc, err)) return false;
	for (const auto &kv : sc.patterns) {
		const TargetStream &tg = kv.second;
		if (!tg.obj || tg.rects.empty()) continue;
		if (!redactStreamContent(ctx, doc, tg.obj, tg.bbox, tg.rects, err)) return false;
	}
	for (const auto &kv : sc.masks) {
		const TargetStream &tg = kv.second;
		if (!tg.obj || tg.rects.empty()) continue;
		if (!redactStreamContent(ctx, doc, tg.obj, tg.bbox, tg.rects, err)) return false;
	}
	return true;
}

bool redactDeepPost(fz_context *ctx, pdf_document *doc, int page,
					const std::vector<RedactMark> &marks, std::string &err)
{
	if (!ctx || !doc) {
		err = "文档未打开";
		return false;
	}
	if (marks.empty()) return true;

	std::vector<fz_rect> userRects;
	pdf_obj *pageObj = nullptr;
	pdf_obj *resources = nullptr;
	if (!pageUserRects(ctx, doc, page, marks, userRects, pageObj, resources, err)) return false;
	if (!pageObj) return true;

	ScanResult sc;
	if (!scanPageDeep(ctx, doc, pageObj, resources, userRects, sc, err)) return false;
	if (sc.type3Fonts.empty()) return true;
	return clearType3UnusedCharProcs(ctx, doc, sc.type3Fonts, sc.type3Used, err);
}

} // namespace scpdf
