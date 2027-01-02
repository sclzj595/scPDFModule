#include "PdfEditSession.h"
#include "PdfEditGeometry.h"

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

	QVector<PdfEditQuad> quads;
	if (!textQuadsInRects(page, &rect, 1, quads, err)) return false;
	if (quads.isEmpty())
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("该位置没有识别到可编辑的文字"), err);

	// 原行框 = 命中 quad 的外接矩形（决定新文本的左边界与换行宽度）
	double qx0 = 0.0, qy0 = 0.0, qx1 = 0.0, qy1 = 0.0;
	for (int i = 0; i < quads.size(); ++i) {
		const PdfEditQuad &q = quads.at(i);
		const double x0 = std::min(std::min(q.ul.x, q.ur.x), std::min(q.ll.x, q.lr.x));
		const double x1 = std::max(std::max(q.ul.x, q.ur.x), std::max(q.ll.x, q.lr.x));
		const double y0 = std::min(std::min(q.ul.y, q.ur.y), std::min(q.ll.y, q.lr.y));
		const double y1 = std::max(std::max(q.ul.y, q.ur.y), std::max(q.ll.y, q.lr.y));
		if (i == 0) {
			qx0 = x0; qx1 = x1; qy0 = y0; qy1 = y1;
		} else {
			qx0 = std::min(qx0, x0);
			qx1 = std::max(qx1, x1);
			qy0 = std::min(qy0, y0);
			qy1 = std::max(qy1, y1);
		}
	}
	PdfEditRect box;
	box.x = qx0;
	box.y = qy0;
	box.w = qx1 - qx0;
	box.h = qy1 - qy0;

	// 真实字号/字色/行高都来自原文（不要用字框高度估算字号，中文字体会系统性估大）
	TextMetrics m;
	QString me;
	if (!textMetricsInRect(page, &box, m, me)) m = TextMetrics();
	double sizePt = m.fontSizePt > 0.0 ? m.fontSizePt : qBound(4.0, box.h * 0.8, 300.0);
	sizePt = qBound(4.0, sizePt, 300.0);
	const double lineFactor = (sizePt > 0.0 && m.lineHeightPt > sizePt)
								  ? qBound(1.0, m.lineHeightPt / sizePt, 3.0)
								  : 1.2;

	// 字体令牌必须在内容变化前解析（令牌随文档版本失效）
	QByteArray fontToken;
	if (!text.isEmpty()) {
		PdfEditFontMatchInfo fm{};
		fm.h.structSize = static_cast<int>(sizeof(PdfEditFontMatchInfo));
		fm.h.version = PDF_EDIT_API_VERSION;
		QString fe;
		if (resolveTextFont(page, &box, "@document", text, fm, fe) && fm.token[0] != '\0')
			fontToken = QByteArray(fm.token);
	}

	QString e;
	if (!beginBatch(text.isEmpty() ? "inline-delete" : "inline-rewrite", e)) {
		return fail(PDF_EDIT_ERR_INTERNAL,
					e.isEmpty() ? QStringLiteral("开启编辑事务失败") : e, err);
	}
	PdfEditRedactOptions opt{};
	opt.h.structSize = static_cast<int>(sizeof(PdfEditRedactOptions));
	opt.h.version = PDF_EDIT_API_VERSION;
	opt.fill = 0;              // 透明删除：不涂黑
	opt.fillRgb = 0;
	opt.removeMetadata = 0;

	bool ok = redactQuads(page, quads.constData(), quads.size(), &opt, e);
	if (ok && !text.isEmpty()) {
		PdfEditTextStyle ts{};
		ts.h.structSize = static_cast<int>(sizeof(PdfEditTextStyle));
		ts.h.version = PDF_EDIT_API_VERSION;
		ts.fontPath = fontToken.isEmpty() ? nullptr : fontToken.constData();
		ts.fontSizePt = sizePt;
		// 继承原文字色（渲染采样；采样不可用时退回默认深灰）
		ts.color.r = m.colorRgb >= 0 ? static_cast<unsigned char>((m.colorRgb >> 16) & 0xFF) : 0x22;
		ts.color.g = m.colorRgb >= 0 ? static_cast<unsigned char>((m.colorRgb >> 8) & 0xFF) : 0x33;
		ts.color.b = m.colorRgb >= 0 ? static_cast<unsigned char>(m.colorRgb & 0xFF) : 0x44;
		ts.color.a = 255;
		ts.bold = 0;
		ts.alignment = 0;
		ts.lineHeight = lineFactor;
		ts.opacity = 1.0;
		ts.autoWrap = 1;       // 超宽在原行宽度内换行；装不下时 addTextBox 自行撑高裁剪框
		ts.backgroundRgb = -1;
		ok = addTextBox(page, box, text, &ts, e);
	}
	if (!ok) {
		QString ce;
		cancelBatch(ce);
		return fail(PDF_EDIT_ERR_INTERNAL, e.isEmpty() ? QStringLiteral("就地编辑失败") : e, err);
	}
	if (!endBatch(e))
		return fail(PDF_EDIT_ERR_INTERNAL, e.isEmpty() ? QStringLiteral("提交编辑事务失败") : e, err);
	return true;
}

} // namespace scpdf
