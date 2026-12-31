#include "PdfEditSession.h"
#include "PdfEditGeometry.h"

#include "muPDF/MuPdfErrorMap.h"

#include <QPointF>
#include <QRectF>
#include <QVector>

#include <mupdf/fitz.h>

#include <algorithm>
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

} // namespace

bool PdfEditSession::findText(const QString &query, int page, bool caseSensitive, QVector<TextHit> &hits, QString &err)
{
	hits.clear();
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < -1 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（-1=全部页，否则 0~%2）").arg(page).arg(m_pageCount - 1), err);
	if (query.isEmpty()) {
		m_lastCode = PDF_EDIT_OK;
		m_lastMsg.clear();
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
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

bool PdfEditSession::textQuadsInRects(int page, const PdfEditRect *rects, int rectCount, QVector<PdfEditQuad> &outQuads, QString &err)
{
	outQuads.clear();
	if (!valid()) return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	if (page < 0 || page >= m_pageCount) return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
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
	m_lastCode = PDF_EDIT_OK;
	m_lastMsg.clear();
	return true;
}

} // namespace scpdf
