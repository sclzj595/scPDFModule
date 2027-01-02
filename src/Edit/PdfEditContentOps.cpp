#include "PdfEditSession.h"
#include "PdfEditGeometry.h"
#include "PdfEditOverlayOps.h"

#include "muPDF/MuPdfErrorMap.h"

#include <QPointF>
#include <QRectF>
#include <QVector>

#include <mupdf/fitz.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

/// 查找与文本几何（M4）
/// @author  lzj  2026-12-31
//
// 坐标口径：C API 的 PdfEditRect/PdfEditQuad 与 MuPDF fitz 页面显示坐标一致
// （左上原点、含 /Rotate 与 CropBox）；fz_match_page_cb / fz_stext_* 输出直接可用。

namespace scpdf {

namespace {

constexpr int kMaxFindHits = 4096;   // 与 v2 引擎搜索上限一致

struct FindHitSink {
	QVector<PdfEditSession::TextHit> *hits = nullptr;
	int page = 0;
};

int findHitCallback(fz_context *ctx, void *opaque, int numQuads, fz_quad *quads, int chapter, int page)
{
	(void)ctx;
	(void)chapter;
	(void)page;
	auto *sink = static_cast<FindHitSink *>(opaque);
	if (!sink || !sink->hits) return 1;
	if (sink->hits->size() >= kMaxFindHits) return 1;

	PdfEditSession::TextHit hit;
	hit.page = sink->page;
	if (numQuads > 0 && quads) hit.quads.reserve(numQuads);
	for (int i = 0; i < numQuads; ++i)
		hit.quads.push_back(geom::fromFzQuad(quads[i]));
	sink->hits->push_back(hit);
	return sink->hits->size() >= kMaxFindHits ? 1 : 0;
}

// 从渲染位图采样选区内文字的主色（0xRRGGBB）；-1 表示无法判定（空白/纯色/对比不足）
// 做法：先按 4bit/通道直方图求背景主色，再取与背景亮度差 >= 40 的像素按亮度排序，
// 取最"远离背景"的那 1/5 求均值——抗锯齿边缘混了背景色，必须只取字芯。
int sampleInkColor(const fz_pixmap *pix, const fz_rect &area, double scale)
{
	if (!pix || pix->n < 3 || !pix->samples) return -1;
	const int px0 = std::max(0, static_cast<int>(std::floor(area.x0 * scale)) - pix->x);
	const int px1 = std::min(pix->w, static_cast<int>(std::ceil(area.x1 * scale)) - pix->x);
	const int py0 = std::max(0, static_cast<int>(std::floor(area.y0 * scale)) - pix->y);
	const int py1 = std::min(pix->h, static_cast<int>(std::ceil(area.y1 * scale)) - pix->y);
	if (px1 - px0 < 2 || py1 - py0 < 2) return -1;

	struct Bucket {
		unsigned count = 0;
		unsigned long long r = 0, g = 0, b = 0;
	};
	std::vector<Bucket> hist(4096);
	for (int y = py0; y < py1; ++y) {
		const unsigned char *row = pix->samples + static_cast<std::ptrdiff_t>(y) * pix->stride;
		for (int x = px0; x < px1; ++x) {
			const unsigned char *p = row + static_cast<std::ptrdiff_t>(x) * pix->n;
			const int idx = ((p[0] >> 4) << 8) | ((p[1] >> 4) << 4) | (p[2] >> 4);
			Bucket &bk = hist[static_cast<std::size_t>(idx)];
			bk.count += 1;
			bk.r += p[0];
			bk.g += p[1];
			bk.b += p[2];
		}
	}
	const Bucket *bg = nullptr;
	for (const Bucket &bk : hist) {
		if (bk.count == 0) continue;
		if (!bg || bk.count > bg->count) bg = &bk;
	}
	if (!bg) return -1;
	const int bgR = static_cast<int>(bg->r / bg->count);
	const int bgG = static_cast<int>(bg->g / bg->count);
	const int bgB = static_cast<int>(bg->b / bg->count);
	const int bgLum = (bgR * 299 + bgG * 587 + bgB * 114) / 1000;

	std::vector<std::pair<int, int>> cand;   // (亮度, 0xRRGGBB)
	cand.reserve(static_cast<std::size_t>((px1 - px0) * (py1 - py0)) / 4 + 8);
	for (int y = py0; y < py1; ++y) {
		const unsigned char *row = pix->samples + static_cast<std::ptrdiff_t>(y) * pix->stride;
		for (int x = px0; x < px1; ++x) {
			const unsigned char *p = row + static_cast<std::ptrdiff_t>(x) * pix->n;
			const int lum = (p[0] * 299 + p[1] * 587 + p[2] * 114) / 1000;
			if (std::abs(lum - bgLum) < 40) continue;
			cand.emplace_back(lum, (p[0] << 16) | (p[1] << 8) | p[2]);
		}
	}
	if (cand.size() < 8) return -1;
	// 背景亮 → 字更暗（升序取前面）；背景暗 → 字更亮（降序）
	const bool bgBright = bgLum >= 128;
	std::sort(cand.begin(), cand.end(), [bgBright](const std::pair<int, int> &a, const std::pair<int, int> &b) {
		return bgBright ? a.first < b.first : a.first > b.first;
	});
	const std::size_t take = std::max<std::size_t>(4, cand.size() / 20);   // 只取最极端的 5%：避开抗锯齿混色
	unsigned long long sr = 0, sg = 0, sb = 0;
	for (std::size_t i = 0; i < take; ++i) {
		const int rgb = cand[i].second;
		sr += static_cast<unsigned>((rgb >> 16) & 0xFF);
		sg += static_cast<unsigned>((rgb >> 8) & 0xFF);
		sb += static_cast<unsigned>(rgb & 0xFF);
	}
	const int rr = static_cast<int>(sr / take);
	const int gg = static_cast<int>(sg / take);
	const int bb = static_cast<int>(sb / take);
	// 与背景几乎同色（噪声）时判为不可用
	if (std::abs(rr - bgR) < 8 && std::abs(gg - bgG) < 8 && std::abs(bb - bgB) < 8) return -1;
	return (rr << 16) | (gg << 8) | bb;
}

} // namespace

bool PdfEditSession::findText(const QString &query, int page, bool caseSensitive, QVector<TextHit> &hits, QString &err)
{
	hits.clear();
	if (!requireOpen(err)) return false;
	if (!requirePageOrAll(page, err)) return false;
	if (query.isEmpty()) {
		markOk();
		return true;                    // 空 query 不算错误：0 命中
	}

	const QByteArray needle = query.toUtf8();
	const fz_search_options opt = caseSensitive ? FZ_SEARCH_EXACT : FZ_SEARCH_IGNORE_CASE;
	fz_context *c = m_ctx.get();
	const int first = page < 0 ? 0 : page;
	const int last = page < 0 ? m_pageCount : page + 1;

	for (int p = first; p < last && hits.size() < kMaxFindHits; ++p) {
		fz_page *pg = nullptr;
		FindHitSink sink;
		sink.hits = &hits;
		sink.page = p;
		int failed = 0;
		QString msg;
		fz_var(pg);
		fz_try(c) {
			pg = fz_load_page(c, reinterpret_cast<fz_document *>(m_doc), p);
			if (!pg) {
				failed = 1;
				msg = QStringLiteral("加载页面失败");
			} else {
				fz_match_page_cb(c, pg, needle.constData(), findHitCallback, &sink, opt);
			}
		}
		fz_always(c) {
			if (pg) fz_drop_page(c, pg);
		}
		fz_catch(c) {
			failed = 1;
			msg = caughtMuPdfError(c, PdfErrorCode::Internal, "find-text").message;
		}
		if (failed) {
			hits.clear();
			return fail(PDF_EDIT_ERR_INTERNAL,
						msg.isEmpty() ? QStringLiteral("搜索失败（page=%1）").arg(p) : msg, err);
		}
	}
	markOk();
	return true;
}

bool PdfEditSession::textQuadsInRects(int page, const PdfEditRect *rects, int rectCount, QVector<PdfEditQuad> &outQuads, QString &err)
{
	outQuads.clear();
	if (!requireOpen(err)) return false;
	if (!requirePage(page, err)) return false;
	if (rectCount < 0 || (rectCount > 0 && !rects)) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rects 参数非法"), err);

	std::vector<fz_rect> selectors;
	selectors.reserve(static_cast<std::size_t>(rectCount));
	for (int i = 0; i < rectCount; ++i) {
		const PdfEditRect &r = rects[i];
		if (!geom::rectValid(r) || !(r.w > 0.0) || !(r.h > 0.0) ||
			!std::isfinite(r.x + r.w) || !std::isfinite(r.y + r.h))
			return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rect 非法（宽高必须大于 0，index=%1）").arg(i), err);
		selectors.push_back(geom::toFzRect(r));
	}

	fz_context *c = m_ctx.get();
	fz_page *pg = nullptr;
	fz_stext_page *stext = nullptr;
	bool failed = false;
	QString msg;
	QVector<PdfEditQuad> lineQuads;
	fz_var(pg);
	fz_var(stext);
	fz_var(lineQuads);

	fz_try(c) {
		pg = fz_load_page(c, reinterpret_cast<fz_document *>(m_doc), page);
		if (!pg) {
			failed = true;
			msg = QStringLiteral("加载页面失败");
		} else {
			stext = fz_new_stext_page_from_page(c, pg, nullptr);
			for (fz_stext_block *block = stext->first_block; block; block = block->next) {
				if (block->type != FZ_STEXT_BLOCK_TEXT) continue;
				for (fz_stext_line *line = block->u.t.first_line; line; line = line->next) {
					if (selectors.empty()) {
						// 整页模式：保持“一行一个定向四边形”，首字符 ul/ll + 末字符 ur/lr
						fz_stext_char *firstCh = line->first_char;
						fz_stext_char *lastCh = nullptr;
						for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) lastCh = ch;
						if (firstCh && lastCh) {
							PdfEditQuad q;
							q.ul = geom::fromFzPoint(firstCh->quad.ul);
							q.ur = geom::fromFzPoint(lastCh->quad.ur);
							q.ll = geom::fromFzPoint(firstCh->quad.ll);
							q.lr = geom::fromFzPoint(lastCh->quad.lr);
							lineQuads.append(q);
						}
						continue;
					}

					// 框选模式：按连续命中的字符游程分别生成四边形，选区中间的未命中字不会被连成整段
					bool inRun = false;
					fz_quad first{};
					fz_quad last{};
					auto flushRun = [&]() {
						if (!inRun) return;
						PdfEditQuad q;
						q.ul = geom::fromFzPoint(first.ul);
						q.ur = geom::fromFzPoint(last.ur);
						q.ll = geom::fromFzPoint(first.ll);
						q.lr = geom::fromFzPoint(last.lr);
						lineQuads.append(q);
						inRun = false;
					};
					for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) {
						const fz_rect cb = geom::quadBounds(ch->quad);
						bool hit = false;
						for (const fz_rect &sel : selectors) {
							if (cb.x0 < sel.x1 && cb.x1 > sel.x0 &&
								cb.y0 < sel.y1 && cb.y1 > sel.y0) {
								hit = true;
								break;
							}
						}
						if (!hit) {
							flushRun();
							continue;
						}
						if (!inRun) {
							first = ch->quad;
							inRun = true;
						}
						last = ch->quad;
					}
					flushRun();
				}
			}
		}
	}
	fz_always(c) {
		if (stext) fz_drop_stext_page(c, stext);
		if (pg) fz_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = true;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "text-quads").message;
	}
	if (failed) {
		outQuads.clear();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("文本几何提取失败") : msg, err);
	}

	outQuads = lineQuads;
	markOk();
	return true;
}

bool PdfEditSession::textInRect(int page, const PdfEditRect *rect, QString &outText, QString &err)
{
	outText.clear();
	if (!requireOpen(err)) return false;
	if (!requirePage(page, err)) return false;

	fz_rect selector{};
	bool wholePage = true;
	if (rect) {
		if (!geom::rectValid(*rect) || !(rect->w > 0.0) || !(rect->h > 0.0) ||
			!std::isfinite(rect->x + rect->w) || !std::isfinite(rect->y + rect->h))
			return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rect 非法（宽高必须大于 0）"), err);
		selector = geom::toFzRect(*rect);
		wholePage = false;
	}

	fz_context *c = m_ctx.get();
	fz_page *pg = nullptr;
	fz_stext_page *stext = nullptr;
	bool failed = false;
	QString msg;
	QString text;
	fz_var(pg);
	fz_var(stext);

	fz_try(c) {
		pg = fz_load_page(c, reinterpret_cast<fz_document *>(m_doc), page);
		if (!pg) {
			failed = true;
			msg = QStringLiteral("加载页面失败");
		} else {
			stext = fz_new_stext_page_from_page(c, pg, nullptr);
			for (fz_stext_block *block = stext->first_block; block; block = block->next) {
				if (block->type != FZ_STEXT_BLOCK_TEXT) continue;
				for (fz_stext_line *line = block->u.t.first_line; line; line = line->next) {
					QString lineText;
					for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) {
						if (!wholePage) {
							// 仅取字形框与选区相交的字符（与 textQuadsInRects 口径一致）
							const fz_rect cb = geom::quadBounds(ch->quad);
							if (!(cb.x0 < selector.x1 && cb.x1 > selector.x0 &&
								  cb.y0 < selector.y1 && cb.y1 > selector.y0))
								continue;
						}
						int cp = ch->c;
						if (cp < 0 || cp > 0x10FFFF) continue;
						if (cp <= 0xFFFF) {
							lineText.append(QChar(static_cast<ushort>(cp)));
						} else {
							cp -= 0x10000;
							lineText.append(QChar(static_cast<ushort>(0xD800 + (cp >> 10))));
							lineText.append(QChar(static_cast<ushort>(0xDC00 + (cp & 0x3FF))));
						}
					}
					if (lineText.isEmpty()) continue;
					if (!text.isEmpty()) text.append(QLatin1Char('\n'));
					text.append(lineText);
				}
			}
		}
	}
	fz_always(c) {
		if (stext) fz_drop_stext_page(c, stext);
		if (pg) fz_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = true;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "text-in-rect").message;
	}
	if (failed) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("文本提取失败") : msg, err);
	}

	outText = text;
	markOk();
	return true;
}

bool PdfEditSession::textMetricsInRect(int page, const PdfEditRect *rect, TextMetrics &out, QString &err)
{
	out = TextMetrics();
	if (!requireOpen(err)) return false;
	if (!requirePage(page, err)) return false;

	fz_rect selector{};
	bool wholePage = true;
	if (rect) {
		if (!geom::rectValid(*rect) || !(rect->w > 0.0) || !(rect->h > 0.0) ||
			!std::isfinite(rect->x + rect->w) || !std::isfinite(rect->y + rect->h))
			return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rect 非法（宽高必须大于 0）"), err);
		selector = geom::toFzRect(*rect);
		wholePage = false;
	}

	fz_context *c = m_ctx.get();
	fz_page *pg = nullptr;
	fz_stext_page *stext = nullptr;
	bool failed = false;
	QString msg;
	std::vector<double> charSizes;      // 命中字符的 fz_stext_char::size
	std::vector<double> lineTops;       // 命中行顶（用于相邻行距）
	std::vector<double> lineHeights;    // 命中行字框高度（用于单行行高）
	fz_rect inkBox{};
	bool anyHit = false;
	fz_var(pg);
	fz_var(stext);

	fz_try(c) {
		pg = fz_load_page(c, reinterpret_cast<fz_document *>(m_doc), page);
		if (!pg) {
			failed = true;
			msg = QStringLiteral("加载页面失败");
		} else {
			stext = fz_new_stext_page_from_page(c, pg, nullptr);
			for (fz_stext_block *block = stext->first_block; block; block = block->next) {
				if (block->type != FZ_STEXT_BLOCK_TEXT) continue;
				for (fz_stext_line *line = block->u.t.first_line; line; line = line->next) {
					bool lineHit = false;
					double top = 0.0, bottom = 0.0;
					for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) {
						if (!wholePage) {
							// 与 textInRect/textQuadsInRects 同一口径：字形框与选区相交才算命中
							const fz_rect cb = geom::quadBounds(ch->quad);
							if (!(cb.x0 < selector.x1 && cb.x1 > selector.x0 &&
								  cb.y0 < selector.y1 && cb.y1 > selector.y0))
								continue;
						}
						if (std::isfinite(ch->size) && ch->size > 0.0) charSizes.push_back(ch->size);
						const fz_rect cb = geom::quadBounds(ch->quad);
						if (!anyHit) {
							inkBox = cb;
							anyHit = true;
						} else {
							inkBox.x0 = std::min(inkBox.x0, cb.x0);
							inkBox.y0 = std::min(inkBox.y0, cb.y0);
							inkBox.x1 = std::max(inkBox.x1, cb.x1);
							inkBox.y1 = std::max(inkBox.y1, cb.y1);
						}
						if (!lineHit) {
							top = cb.y0;
							bottom = cb.y1;
							lineHit = true;
						} else {
							top = std::min(top, static_cast<double>(cb.y0));
							bottom = std::max(bottom, static_cast<double>(cb.y1));
						}
						out.charCount += 1;
					}
					if (!lineHit) continue;
					out.lineCount += 1;
					lineTops.push_back(top);
					lineHeights.push_back(bottom - top);
				}
			}
			// 原文字色采样（半分辨率整页渲一次，只取选区像素；失败不影响度量结果）
			if (!wholePage && anyHit && out.charCount > 0) {
				const double sampleScale = 1.0;   // 1x 足够取字芯色（0.5x 抗锯齿混色会把颜色冲淡）
				fz_pixmap *pix = nullptr;
				fz_var(pix);
				fz_try(c) {
					pix = fz_new_pixmap_from_page(c, pg, fz_scale(sampleScale, sampleScale),
												  fz_device_rgb(c), 0);
					out.colorRgb = sampleInkColor(pix, inkBox, sampleScale);
				}
				fz_always(c) {
					if (pix) fz_drop_pixmap(c, pix);
				}
				fz_catch(c) {
					out.colorRgb = -1;      // 采样是增强项：渲染失败保持未知
				}
			}
		}
	}
	fz_always(c) {
		if (stext) fz_drop_stext_page(c, stext);
		if (pg) fz_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = true;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "text-metrics").message;
	}
	if (failed) {
		out = TextMetrics();
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("文本度量提取失败") : msg, err);
	}

	auto median = [](std::vector<double> v) -> double {
		if (v.empty()) return 0.0;
		std::sort(v.begin(), v.end());
		const std::size_t n = v.size();
		return (n % 2 == 1) ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) * 0.5;
	};
	out.fontSizePt = median(charSizes);
	// 行高：多行优先用相邻行顶差（忽略非正差值），单行退回字框高度
	std::vector<double> gaps;
	for (std::size_t i = 1; i < lineTops.size(); ++i) {
		const double d = lineTops[i] - lineTops[i - 1];
		if (std::isfinite(d) && d > 0.1) gaps.push_back(d);
	}
	out.lineHeightPt = gaps.empty() ? median(lineHeights) : median(gaps);
	markOk();
	return true;
}

bool PdfEditSession::commitInlineText(int page, const PdfEditRect &rect, const QString &text, QString &err)
{
	if (!requireOpen(err)) return false;
	if (!requirePage(page, err)) return false;
	if (!geom::rectValid(rect) || !(rect.w > 0.0) || !(rect.h > 0.0))
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("就地编辑矩形非法（宽高必须大于 0）"), err);

	// ---- 1) 一次性收集页面文本几何（行 → 字符 quad），供命中行定位、差异比对与段落回流 ----
	struct StChar {
		fz_quad quad;
		double size;
		int cp;
	};
	struct StLine {
		std::vector<StChar> chars;
		fz_rect bbox = geom::emptyRect();
		int blockIndex = -1;
		int orderInBlock = 0;
		double fontSize = 0.0;
		double angleDeg = 0.0;
		double baseline = 0.0;   // 原行基线 y（页面显示坐标，top-down，取首字符 origin.y）
		int wmode = 0;
	};
	std::vector<StLine> lines;

	fz_context *c = m_ctx.get();
	fz_page *pg = nullptr;
	fz_stext_page *stext = nullptr;
	bool failed = false;
	QString msg;
	fz_var(pg);
	fz_var(stext);
	fz_try(c) {
		pg = fz_load_page(c, reinterpret_cast<fz_document *>(m_doc), page);
		if (!pg) {
			failed = true;
			msg = QStringLiteral("加载页面失败");
		} else {
			stext = fz_new_stext_page_from_page(c, pg, nullptr);
			int blockIndex = -1;
			for (fz_stext_block *block = stext->first_block; block; block = block->next) {
				if (block->type != FZ_STEXT_BLOCK_TEXT) continue;
				++blockIndex;
				int order = 0;
				for (fz_stext_line *line = block->u.t.first_line; line; line = line->next) {
					StLine sl;
					sl.blockIndex = blockIndex;
					sl.orderInBlock = order++;
					sl.wmode = line->wmode;
					std::vector<double> sizes;
					bool first = true;
					for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) {
						if (ch->c < 0 || ch->c > 0x10FFFF) continue;
						StChar sc;
						sc.quad = ch->quad;
						sc.size = ch->size;
						sc.cp = ch->c;
						sl.chars.push_back(sc);
						if (std::isfinite(ch->size) && ch->size > 0.0) sizes.push_back(ch->size);
						const fz_rect cb = geom::quadBounds(ch->quad);
						if (first) {
							sl.bbox = cb;
							sl.baseline = ch->origin.y;
							first = false;
						} else {
							sl.bbox.x0 = std::min(sl.bbox.x0, cb.x0);
							sl.bbox.y0 = std::min(sl.bbox.y0, cb.y0);
							sl.bbox.x1 = std::max(sl.bbox.x1, cb.x1);
							sl.bbox.y1 = std::max(sl.bbox.y1, cb.y1);
						}
					}
					if (sl.chars.empty()) continue;
					std::sort(sizes.begin(), sizes.end());
					sl.fontSize = sizes.empty() ? 0.0 : sizes[sizes.size() / 2];
					const fz_quad &q0 = sl.chars.front().quad;
					sl.angleDeg = std::atan2(static_cast<double>(q0.ur.y - q0.ul.y),
											 static_cast<double>(q0.ur.x - q0.ul.x)) *
								  180.0 / 3.14159265358979323846;
					if (sl.wmode == 1 && std::fabs(sl.angleDeg) < 45.0) sl.angleDeg = -90.0;   // 竖排近似
					lines.push_back(std::move(sl));
				}
			}
		}
	}
	fz_always(c) {
		if (stext) fz_drop_stext_page(c, stext);
		if (pg) fz_drop_page(c, pg);
	}
	fz_catch(c) {
		failed = true;
		msg = caughtMuPdfError(c, PdfErrorCode::Internal, "commit-inline").message;
	}
	if (failed)
		return fail(PDF_EDIT_ERR_INTERNAL,
					msg.isEmpty() ? QStringLiteral("文本几何提取失败") : msg, err);

	// ---- 2) 命中行：与 rect 重叠面积最大的文本行 ----
	const fz_rect sel = geom::toFzRect(rect);
	int hitIdx = -1;
	double bestArea = 0.0;
	for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
		const fz_rect &bb = lines[i].bbox;
		const double ox0 = std::max(static_cast<double>(bb.x0), static_cast<double>(sel.x0));
		const double ox1 = std::min(static_cast<double>(bb.x1), static_cast<double>(sel.x1));
		const double oy0 = std::max(static_cast<double>(bb.y0), static_cast<double>(sel.y0));
		const double oy1 = std::min(static_cast<double>(bb.y1), static_cast<double>(sel.y1));
		if (ox1 <= ox0 || oy1 <= oy0) continue;
		const double area = (ox1 - ox0) * (oy1 - oy0);
		if (hitIdx < 0 || area > bestArea) {
			hitIdx = i;
			bestArea = area;
		}
	}
	if (hitIdx < 0)
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("该位置没有识别到可编辑的文字"), err);
	const StLine hit = lines[static_cast<std::size_t>(hitIdx)];
	const bool rotated = std::fabs(hit.angleDeg) > 0.5;

	const PdfEditRect box = geom::fromFzRect(hit.bbox);

	auto cpsToQString = [](const std::vector<int> &cps) {
		QString s;
		for (int cp : cps) {
			if (cp <= 0xFFFF) {
				s.append(QChar(static_cast<ushort>(cp)));
			} else {
				int v = cp - 0x10000;
				s.append(QChar(static_cast<ushort>(0xD800 + (v >> 10))));
				s.append(QChar(static_cast<ushort>(0xDC00 + (v & 0x3FF))));
			}
		}
		return s;
	};

	// ---- 3) 原行码点序列 + 差异比对：定位真正变化的区间（局部改字只重绘变化段及其后缀）----
	std::vector<int> oldCps;
	oldCps.reserve(hit.chars.size());
	for (const StChar &sc : hit.chars) oldCps.push_back(sc.cp);
	const QVector<uint> newCps = text.toUcs4();
	int P = 0;
	while (P < static_cast<int>(oldCps.size()) && P < newCps.size() &&
		   oldCps[static_cast<std::size_t>(P)] == static_cast<int>(newCps[P]))
		++P;
	int S = 0;
	while (S < static_cast<int>(oldCps.size()) - P && S < newCps.size() - P &&
		   oldCps[oldCps.size() - 1 - static_cast<std::size_t>(S)] ==
			   static_cast<int>(newCps[newCps.size() - 1 - S]))
		++S;

	if (P == static_cast<int>(oldCps.size()) && P == newCps.size())
		return doneOk(err);   // 无变化

	// ---- 4) 原文字号/字色/行距（来自原文，不用字框高度估算字号）----
	TextMetrics m;
	QString me;
	if (!textMetricsInRect(page, &box, m, me)) m = TextMetrics();
	double sizePt = hit.fontSize > 0.0
						? hit.fontSize
						: (m.fontSizePt > 0.0 ? m.fontSizePt : qBound(4.0, box.h * 0.8, 300.0));
	sizePt = qBound(4.0, sizePt, 300.0);

	// 段落行距：优先取页内同字号、左对齐相邻行的顶距中位数；否则退回 textMetrics 的单行 bbox 估算。
	// （单行 bbox 高度含上下伸部，会把 18pt 行距误算成 16.5pt，导致新换行行距与下移行错位）
	double paraStep = 0.0;
	{
		std::vector<std::size_t> order(lines.size());
		for (std::size_t i = 0; i < lines.size(); ++i) order[i] = i;
		std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
			return lines[a].bbox.y0 < lines[b].bbox.y0;
		});
		std::vector<double> gaps;
		for (std::size_t k = 1; k < order.size(); ++k) {
			const StLine &la = lines[order[k - 1]];
			const StLine &lb = lines[order[k]];
			if (la.fontSize <= 0.0 || lb.fontSize <= 0.0) continue;
			const double refSize = std::max(la.fontSize, lb.fontSize);
			if (std::fabs(la.fontSize - lb.fontSize) / refSize > 0.15) continue;
			if (std::fabs(la.bbox.x0 - lb.bbox.x0) > std::max(8.0, sizePt * 0.9)) continue;
			const double d = lb.bbox.y0 - la.bbox.y0;
			if (d > 1.0 && d < sizePt * 3.5) gaps.push_back(d);
		}
		if (!gaps.empty()) {
			std::sort(gaps.begin(), gaps.end());
			paraStep = gaps[gaps.size() / 2];
		}
	}
	const double lineFactor = paraStep > 0.0
								  ? qBound(1.0, paraStep / sizePt, 3.0)
								  : ((sizePt > 0.0 && m.lineHeightPt > sizePt)
										 ? qBound(1.0, m.lineHeightPt / sizePt, 3.0)
										 : 1.2);

	// 片段几何：变化首字符起到行尾；纯行尾追加则从行右边界起
	double fx0 = 0.0, fy0 = 0.0, fy1 = 0.0;
	if (P < static_cast<int>(hit.chars.size())) {
		fz_rect rb = geom::quadBounds(hit.chars[static_cast<std::size_t>(P)].quad);
		for (int i = P + 1; i < static_cast<int>(hit.chars.size()); ++i) {
			const fz_rect cb = geom::quadBounds(hit.chars[static_cast<std::size_t>(i)].quad);
			rb.x0 = std::min(rb.x0, cb.x0);
			rb.y0 = std::min(rb.y0, cb.y0);
			rb.x1 = std::max(rb.x1, cb.x1);
			rb.y1 = std::max(rb.y1, cb.y1);
		}
		fx0 = rb.x0;
		fy0 = rb.y0;
		fy1 = rb.y1;
	} else {
		fx0 = hit.bbox.x1;
		fy0 = hit.bbox.y0;
		fy1 = hit.bbox.y1;
	}
	const double fxRight = hit.bbox.x1;
	PdfEditRect fbox;
	fbox.x = fx0;
	fbox.y = fy0;
	// 重绘框宽度 = 行内剩余宽度 + 容差：内核文本框左右各留 2pt pad，等长改词时不能因这点
	// 内边距被挤到换行（否则会把后半句挤成两行）。
	fbox.w = std::max(1.0, fxRight - fx0) + 8.0;
	fbox.h = std::max(1.0, static_cast<double>(fy1 - fy0));

	std::vector<int> drawCps;
	for (int i = P; i < static_cast<int>(newCps.size()) - S; ++i) drawCps.push_back(static_cast<int>(newCps[i]));
	for (int i = static_cast<int>(oldCps.size()) - S; i < static_cast<int>(oldCps.size()); ++i)
		drawCps.push_back(oldCps[static_cast<std::size_t>(i)]);
	const QString drawText = cpsToQString(drawCps);
	const std::string wholeUtf8 = text.toUtf8().constData();
	const std::string drawUtf8 = drawText.toUtf8().constData();

	// 片段模式仅在「行首保留 + 有足够剩余宽度」时尝试；是否真的能单行放下，稍后由度量决定，
	// 放不下（换行溢出）就升级整行模式并触发段落回流。
	double fragRemain = 0.0;
	if (P < static_cast<int>(oldCps.size()))
		fragRemain = hit.bbox.x1 - geom::quadBounds(hit.chars[static_cast<std::size_t>(P)].quad).x0;
	const bool canFragment = !rotated && P > 0 && P < static_cast<int>(oldCps.size()) && fragRemain >= 6.0;

	// 抵消 overlayAddTextBox 的 2pt 左内边距：空白绘制框 x 左移 2、宽 +4，使文字起点与原行对齐、
	// 裁剪框覆盖整行；片段框既有 +8 容差，只左移 2 即可让起点回到变化首字符 x 位置。
	// 垂直方向：AddTextBox 以 rect.y + fontSize*0.88 作为首行基线，而原行 bbox 顶是原字体的
	// 上伸线（与新字体上伸比例不同）。直接沿用 bbox.y 会让新基线漂移约 0.2em，
	// 因此用原行首字符的 origin.y 反推 rect.y，让新文字基线精确落在原行基线上
	// （后续自动换出的新行再按真实段落行距逐行向下排）。
	PdfEditRect boxDraw = box;
	boxDraw.x -= 2.0;
	boxDraw.w += 4.0;
	if (!rotated) boxDraw.y = hit.baseline - kOverlayTextBaselineAscent * sizePt;
	PdfEditRect fboxDraw = fbox;
	fboxDraw.x -= 2.0;
	if (!rotated) fboxDraw.y = hit.baseline - kOverlayTextBaselineAscent * sizePt;

	auto toOR = [](const PdfEditRect &r) {
		OverlayRect o;
		o.x = r.x;
		o.y = r.y;
		o.w = r.w;
		o.h = r.h;
		return o;
	};
	auto makeStyle = [&](const QByteArray &token) {
		OverlayTextStyle st;
		if (!token.isEmpty()) st.fontRequest = std::string(token.constData());
		st.fontSizePt = sizePt;
		if (m.colorRgb >= 0) {
			st.hasColor = true;
			st.colorR = static_cast<unsigned char>((m.colorRgb >> 16) & 0xFF);
			st.colorG = static_cast<unsigned char>((m.colorRgb >> 8) & 0xFF);
			st.colorB = static_cast<unsigned char>(m.colorRgb & 0xFF);
		}
		st.bold = 0;
		st.alignment = 0;
		st.lineHeight = lineFactor;
		st.opacity = 1.0;
		st.autoWrap = 1;
		st.backgroundRgb = -1;
		st.rotationDeg = rotated ? hit.angleDeg : 0.0;
		return st;
	};
	auto resolveToken = [&](const QString &forText, const PdfEditRect &forBox) -> QByteArray {
		if (forText.isEmpty()) return QByteArray();
		PdfEditFontMatchInfo fm{};
		fm.h.structSize = static_cast<int>(sizeof(PdfEditFontMatchInfo));
		fm.h.version = PDF_EDIT_API_VERSION;
		QString fe;
		if (resolveTextFont(page, &forBox, "@document", forText, fm, fe) && fm.token[0] != '\0')
			return QByteArray(fm.token);
		return QByteArray();
	};

	// 字体令牌必须在任何内容修改前解析（令牌随文档版本失效）
	const QByteArray tokenWhole = text.isEmpty() ? QByteArray() : resolveToken(text, box);
	const QByteArray tokenFrag = (canFragment && !drawText.isEmpty())
									 ? resolveToken(drawText, fbox)
									 : QByteArray();
	const OverlayTextStyle stWhole = makeStyle(tokenWhole);
	const OverlayTextStyle stFrag = makeStyle(tokenFrag);

	std::string opErr;
	auto drawBox = [&](const PdfEditRect &b, const std::string &utf8, const OverlayTextStyle &style,
					   int *outN) -> bool {
		std::string oe;
		const bool ok = runMuOp([&](std::string &e2) {
			return overlayAddTextBox(c, m_doc, page, toOR(b), utf8, style, m_fonts, e2, outN);
		}, oe);
		if (!ok) opErr = oe;
		return ok;
	};

	PdfEditRedactOptions opt{};
	opt.h.structSize = static_cast<int>(sizeof(PdfEditRedactOptions));
	opt.h.version = PDF_EDIT_API_VERSION;
	opt.fill = 0;              // 透明删除：不涂黑
	opt.fillRgb = 0;
	opt.removeMetadata = 0;

	QString e;
	if (!beginBatch(text.isEmpty() ? "inline-delete" : "inline-rewrite", e)) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					e.isEmpty() ? QStringLiteral("开启编辑事务失败") : e, err);
	}
	auto abortBatch = [&]() -> bool {
		QString ce;
		cancelBatch(ce);
		QString msg;
		if (!opErr.empty()) msg = QString::fromUtf8(opErr.c_str());
		else if (!e.isEmpty()) msg = e;
		else msg = QStringLiteral("就地编辑失败");
		return fail(PDF_EDIT_ERR_INTERNAL, msg, err);
	};

	// 片段预检：按同一排版规则量一下片段是否能在剩余宽度内单行放下；
	// 放不下（例如行中改词改长）直接升级整行模式，走段落回流，避免在剩余窄框里逐词竖排压住下一行。
	bool wholeLine = !canFragment;
	if (!wholeLine && !drawText.isEmpty()) {
		int fragLines = 1;
		std::string oe;
		const bool mok = runMuOp([&](std::string &e2) {
			return overlayMeasureTextBoxLines(c, m_doc, page, toOR(fboxDraw), drawUtf8,
											  stFrag, m_fonts, fragLines, e2);
		}, oe);
		if (!mok || fragLines > 1) wholeLine = true;
	}

	if (wholeLine) {
		// ---- 整行模式：redact 整行 → 重绘新文本（autoWrap）；行数变多则同段落后续行下移（回流）----
		int newLineCount = 1;
		if (!text.isEmpty()) {
			std::string oe;
			if (!runMuOp([&](std::string &e2) {
					return overlayMeasureTextBoxLines(c, m_doc, page, toOR(boxDraw), wholeUtf8, stWhole,
													  m_fonts, newLineCount, e2);
				}, oe) || newLineCount < 1)
				newLineCount = 1;   // 测量失败/异常时不回流，按原基线重绘
		}

		// 同段落后续行：按几何位置（行中心在命中行下方、字号接近、左缘对齐/允许首行缩进回退、
		// 非右侧栏）选取并按 y 升序排列，不再依赖 MuPDF 内容流 orderInBlock（重绘后顺序会变）。
		struct Moved {
			std::vector<PdfEditQuad> quads;
			std::string utf8;
			PdfEditRect box{};
			double size = 0.0;
			double baseline = 0.0;
			QByteArray token;
		};
		std::vector<Moved> moved;
		if (!rotated && newLineCount > 1) {
			std::vector<int> cand;
			const double hitCenter = (hit.bbox.y0 + hit.bbox.y1) * 0.5;
			for (int i = 0; i < static_cast<int>(lines.size()); ++i) {
				if (i == hitIdx) continue;
				const StLine &ml = lines[static_cast<std::size_t>(i)];
				if (ml.chars.empty()) continue;
				if (hit.fontSize > 0.0 && ml.fontSize > 0.0 &&
					std::fabs(ml.fontSize - hit.fontSize) / hit.fontSize > 0.15)
					continue;
				const double mlCenter = (ml.bbox.y0 + ml.bbox.y1) * 0.5;
				if (mlCenter <= hitCenter + 1.0) continue;   // 只收命中行下方的行
				// 右缘/右侧另一栏或下一段首行缩进：左缘不能明显右于命中行
				if (ml.bbox.x0 > hit.bbox.x0 + std::max(6.0, sizePt * 0.75)) continue;
				// 命中行若为首行缩进，允许后续行左缘回退（最多约 3~4 字）
				if (hit.bbox.x0 - ml.bbox.x0 > 40.0 + sizePt * 2.0) continue;
				cand.push_back(i);
			}
			std::sort(cand.begin(), cand.end(), [&](int a, int b) {
				return lines[static_cast<std::size_t>(a)].bbox.y0 <
					   lines[static_cast<std::size_t>(b)].bbox.y0;
			});
			const double maxGap = std::max(6.0, sizePt * 1.25);
			double prevBottom = hit.bbox.y1;
			for (int idx : cand) {
				const StLine &ml = lines[static_cast<std::size_t>(idx)];
				const double gap = ml.bbox.y0 - prevBottom;
				if (gap > maxGap) break;                     // 段间空档：停止回流
				if (gap < -std::max(2.0, sizePt * 0.6)) continue;
				const QString mvText = cpsToQString([&]() {
					std::vector<int> cps;
					cps.reserve(ml.chars.size());
					for (const StChar &sc : ml.chars) cps.push_back(sc.cp);
					return cps;
				}());
				Moved mv;
				for (const StChar &sc : ml.chars) mv.quads.push_back(geom::fromFzQuad(sc.quad));
				if (mv.quads.empty()) continue;
				mv.utf8 = mvText.toUtf8().constData();
				mv.box = geom::fromFzRect(ml.bbox);
				mv.size = ml.fontSize > 0.0 ? ml.fontSize : sizePt;
				mv.baseline = ml.baseline;
				mv.token = resolveToken(mvText, mv.box);
				prevBottom = ml.bbox.y1;
				moved.push_back(std::move(mv));
			}
		}

		// 脱敏：命中行全部字符 + 将被下移的后续行字符（一次调用）
		std::vector<PdfEditQuad> redactList;
		redactList.reserve(hit.chars.size() + 64);
		for (const StChar &sc : hit.chars) redactList.push_back(geom::fromFzQuad(sc.quad));
		for (const Moved &mv : moved)
			for (const PdfEditQuad &q : mv.quads) redactList.push_back(q);

		bool ok = redactList.empty()
					  ? true
					  : redactQuads(page, redactList.data(), static_cast<int>(redactList.size()), &opt, e);

		int drawnLines = newLineCount;
		if (ok && !text.isEmpty()) {
			ok = drawBox(boxDraw, wholeUtf8, stWhole, &drawnLines);
		}
		if (ok && !moved.empty() && drawnLines > 1) {
			// 后续行整体下移 (drawnLines-1) 个真实段落行距；按自上而下顺序写回，保持内容流/阅读顺序。
			const double deltaY = static_cast<double>(drawnLines - 1) * sizePt * lineFactor;
			for (const Moved &mv : moved) {
				OverlayTextStyle mst = makeStyle(mv.token);
				mst.fontSizePt = mv.size > 0.0 ? mv.size : sizePt;
				mst.autoWrap = 0;        // 原行已在原宽度内排好，单行原样重绘
				// 按实际字宽扩宽裁剪框，避免字体回退变宽后被裁字；起点回到原行左缘。
				double widest = 0.0;
				int mc = 1;
				std::string me2;
				if (!runMuOp([&](std::string &e2) {
						return overlayMeasureTextBoxLines(c, m_doc, page, toOR(mv.box), mv.utf8,
														  mst, m_fonts, mc, e2, &widest);
					}, me2))
					widest = 0.0;
				PdfEditRect mb = mv.box;
				const double mvSize = mv.size > 0.0 ? mv.size : sizePt;
				if (rotated) {
					mb.y += deltaY;
				} else {
					// 按原行基线 + 下移量定位，而不是 bbox.y + 下移量：避免不同字体上伸比例
					// 造成的基线漂移，保证所有后续行与原段落行距严格一致。
					mb.y = mv.baseline + deltaY - kOverlayTextBaselineAscent * mvSize;
				}
				mb.x = mv.box.x - 2.0;
				mb.w = std::max(mv.box.w, widest) + 6.0;
				mb.h = std::max(mv.box.h, qBound(4.0, mvSize, 300.0) * 1.5);
				ok = drawBox(mb, mv.utf8, mst, nullptr);
				if (!ok) break;
			}
		}

		if (!ok) return abortBatch();
		markModifiedPage(page);
		if (!endBatch(e))
			return fail(PDF_EDIT_ERR_INTERNAL, e.isEmpty() ? QStringLiteral("提交编辑事务失败") : e, err);
		return true;
	}

	// ---- 片段模式：只重绘「变化段 + 其后缀」，未改动的行首原字原样保留 ----
	std::vector<PdfEditQuad> fragQuads;
	for (int i = P; i < static_cast<int>(hit.chars.size()); ++i)
		fragQuads.push_back(geom::fromFzQuad(hit.chars[static_cast<std::size_t>(i)].quad));

	bool ok = fragQuads.empty()
				  ? true
				  : redactQuads(page, fragQuads.data(), static_cast<int>(fragQuads.size()), &opt, e);
	if (ok && !drawText.isEmpty()) ok = drawBox(fboxDraw, drawUtf8, stFrag, nullptr);
	if (!ok) return abortBatch();
	markModifiedPage(page);
	if (!endBatch(e))
		return fail(PDF_EDIT_ERR_INTERNAL, e.isEmpty() ? QStringLiteral("提交编辑事务失败") : e, err);
	return true;
}

} // namespace scpdf
