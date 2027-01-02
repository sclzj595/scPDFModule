
/// @brief 编辑内核 M7  覆盖改字等多种进阶功能
/// @details 该类提供了改字等多种进阶功能，如删除、替换、搜索等。
/// @author lzj 2027-01-01
//  ---- 公告约定 ----
//   - 每个入口只拍 1 次快照（1 步 Undo）；失败或取消统一 rollbackFailedMutation() 并恢复 redo；
//   - 进度回调放在拍快照之前做首检（取消不碰历史），执行中再查（取消则回滚）；
//   - 长任务用 m_busy 重入保护（ProgressCallback 里再调长任务 -> BUSY(-12)）。
//   - 公共前置/收尾（requireOpen/requirePage/abortMutation/runMuOp/doneOk）见 PdfEditSession.h 私有 helper 区。

#include "PdfEditSession.h"
#include "PdfEditRedactOps.h"
#include "PdfEditOverlayOps.h"
#include "PdfEditGeometry.h"
#include "PdfEditSave.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace scpdf {

namespace {

std::string toUtf8Std(const QString &str)
{
	const auto u = str.toUtf8();
	return std::string(u.constData(), static_cast<size_t>(u.size()));
}

bool isFontArgError(const std::string &e)
{
	return e.find("不支持的字体请求标记") == 0 || e.find("字体名称为空") == 0 || e.find("字体解析令牌无效或已失效") == 0 || e.find("字体文件不存在") == 0;
}

// 一页的计划  多页搜索的时候 按照页码归并
RedactPagePlan &planForPage(std::vector<RedactPagePlan> &plans, int page)
{
	for (RedactPagePlan &p : plans) {
		if (p.page == page) return p;
	}
	plans.push_back(RedactPagePlan{ {}, page });
	return plans.back();
}

// 把一个命中 quad 追加为脱敏标记（校验合法性）；非法返回 false
bool appendQuadMark(RedactPagePlan &pp, const PdfEditQuad &q, int *count = nullptr)
{
	if (!geom::quadValid(q)) return false;
	RedactMark m;
	m.isQuad = 1;
	m.quad = q;
	pp.marks.push_back(m);
	if (count) ++(*count);
	return true;
}

// 合并一个命中（可跨多段）的外接矩形；返回首段高度用于字号估算
double hitUnionBox(const QVector<PdfEditQuad> &quads, PdfEditRect &boxOut)
{
	double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
	double firstH = 0.0;
	for (int i = 0; i < quads.size(); ++i) {
		const fz_rect b = geom::quadBounds(geom::toFzQuad(quads.at(i)));
		x0 = std::min<double>(x0, b.x0);
		y0 = std::min<double>(y0, b.y0);
		x1 = std::max<double>(x1, b.x1);
		y1 = std::max<double>(y1, b.y1);
		if (i == 0) firstH = static_cast<double>(b.y1 - b.y0);
	}
	boxOut.x = x0;
	boxOut.y = y0;
	boxOut.w = (x1 > x0) ? (x1 - x0) : 0.0;
	boxOut.h = (y1 > y0) ? (y1 - y0) : 0.0;
	return firstH;
}

struct LongTaskRelease {
	PdfEditSession *s;
	~LongTaskRelease() { s->leaveLongTask(); }   // leaveLongTask 已公开（PdfEditSession.h M7 长任务段）
};

} // namespace

// 脱敏批次公共流程：进度首检 → 拍快照 → 内核脱敏 → 失败/取消回滚，成功标记脏页并收尾
bool PdfEditSession::runRedactBatch(const std::vector<RedactPagePlan> &plans, int fillRgb, int fill, int removeMetadata,
									const char *stage, int totalSteps, QString &err)
{
	if (progressCancelled(0, totalSteps, stage)) {
		return fail(PDF_EDIT_ERR_CANCELLED, QStringLiteral("脱敏已取消"), err);
	}
	const QList<QByteArray> redoKeep = m_redo;
	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	bool cancelled = false;
	std::string opErr;
	const auto prog = progressBridge();
	const bool ok = runMuOp([&](std::string &e) {
		return redactDocumentPages(c, m_doc, plans, fillRgb, fill, removeMetadata, stage, prog, cancelled, e);
	}, opErr) && !cancelled;
	if (!ok) {
		return abortMutation(cancelled, redoKeep, QStringLiteral("脱敏"), QStringLiteral("脱敏已取消（已回滚）"),
							 opErr, PDF_EDIT_ERR_INTERNAL, err);
	}
	for (const RedactPagePlan &pp : plans) markModifiedPage(pp.page);
	return doneOk(err);
}

// public methods

bool PdfEditSession::redactRects(int page, const PdfEditRect *rects, int count, const PdfEditRedactOptions *opt, QString &err)
{
	if (!requireOpen(err)) return false;
	if (!enterLongTask(err)) return false;
	struct LongTaskRelease release{ this };

	if (!requirePage(page, err)) return false;
	if (!rects || count <= 0) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rects/count 非法（count 必须 > 0）"), err);
	}
	PdfEditRedactOptions o;
	if (!normalizeRedactOptions(opt, o)) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("opt 参数非法（h.structSize 不足）"), err);
	}

	RedactPagePlan plan;
	plan.page = page;
	plan.marks.reserve(static_cast<size_t>(count));
	for (int i = 0; i < count; ++i) {
		const PdfEditRect &r = rects[i];
		if (!geom::rectValid(r) || r.w <= 0.0 || r.h <= 0.0) {
			return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("rects[%1] 非法（宽高必须 > 0）").arg(i), err);
		}
		RedactMark m;
		m.isQuad = 0;
		m.rect = r;
		plan.marks.push_back(m);
	}
	return runRedactBatch(std::vector<RedactPagePlan>{ plan }, o.fillRgb, o.fill, o.removeMetadata, "redact-rects", count + 1, err);
}

bool PdfEditSession::redactQuads(int page, const PdfEditQuad *quads, int count, const PdfEditRedactOptions *opt, QString &err)
{
	if (!requireOpen(err)) return false;
	if (!enterLongTask(err)) return false;
	struct LongTaskRelease release{ this };

	if (!requirePage(page, err)) return false;
	if (!quads || count <= 0) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("quads/count 非法（count 必须 > 0）"), err);
	}
	PdfEditRedactOptions o;
	if (!normalizeRedactOptions(opt, o)) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("opt 参数非法（h.structSize 不足）"), err);
	}

	RedactPagePlan plan;
	plan.page = page;
	plan.marks.reserve(static_cast<size_t>(count));
	for (int i = 0; i < count; ++i) {
		const PdfEditQuad &q = quads[i];
		const fz_rect b = geom::quadValid(q) ? geom::quadBounds(geom::toFzQuad(q)) : fz_empty_rect;
		if (!geom::quadValid(q) || (b.x1 - b.x0) <= 0.0f || (b.y1 - b.y0) <= 0.0f) {
			return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("quads[%1] 非法（顶点非法或面积为 0）").arg(i), err);
		}
		RedactMark m;
		m.isQuad = 1;
		m.quad = q;
		plan.marks.push_back(m);
	}
	return runRedactBatch(std::vector<RedactPagePlan>{ plan }, o.fillRgb, o.fill, o.removeMetadata, "redact-quads", count + 1, err);
}

bool PdfEditSession::redactSearchText(const QString &query, int page, const PdfEditRedactOptions *opt, QString &err)
{
	if (!requireOpen(err)) return false;
	if (!enterLongTask(err)) return false;
	struct LongTaskRelease release{ this };

	if (page < -1 || page >= m_pageCount) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 -1~%2）").arg(page).arg(m_pageCount - 1), err);
	}
	PdfEditRedactOptions o;
	if (!normalizeRedactOptions(opt, o)) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("opt 参数非法（h.structSize 不足）"), err);
	}
	if (query.isEmpty()) return doneOk(err);   // 空词 = 0 命中：OK 且不改会话

	QVector<TextHit> hits;
	if (!findText(query, page, false, hits, err)) return false;
	if (hits.isEmpty()) return doneOk(err);   // 0 命中：OK 且不改会话

	std::vector<RedactPagePlan> plan;
	int markCount = 0;
	for (const TextHit &hit : hits) {
		RedactPagePlan &pp = planForPage(plan, hit.page);
		for (const PdfEditQuad &q : hit.quads) {
			if (!appendQuadMark(pp, q, &markCount)) {
				return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("命中 quad 非法"), err);
			}
		}
	}
	return runRedactBatch(plan, o.fillRgb, o.fill, o.removeMetadata, "redact-search", markCount + 1, err);
}

/// @brief 覆盖式改字
//   1) FindText(oldText, page, ignoreCase) 收集命中（不改文档、不拍快照）
//   2) 全部命中 quads 透明脱敏（fill=0）
//   3) 每个命中在原外接矩形内叠加 newText：单行；超宽先缩字号（下限 50%），仍超宽裁剪
//   fontPath 为空默认 "@document"；fontSizePt<=0 按首段字高 * 0.85 估算
/// @author lzj 2027-1-1
bool PdfEditSession::replaceText(const QString &oldText, const QString &newText, int page, const PdfEditTextStyle *style, QString &err)
{
	if (!requireOpen(err)) return false;
	if (!enterLongTask(err)) return false;
	struct LongTaskRelease release{ this };

	if (oldText.isEmpty()) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("oldText 不能为空"), err);
	}
	if (page < -1 || page >= m_pageCount) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 -1~%2）").arg(page).arg(m_pageCount - 1), err);
	}
	// 搜索 复用    其实覆盖就是先找  再改
	QVector<TextHit> hits;
	if (!findText(oldText, page, false, hits, err)) return false;
	if (hits.isEmpty()) return doneOk(err);   // 0 命中：OK 且不改会话

	// 2) 组装脱敏计划 + 每处新文本的目标矩形/字号
	struct DrawPlan {
		int page = -1;
		OverlayRect box{};
		double fontPt = 12.0;
	};
	std::vector<RedactPagePlan> redactPages;
	std::vector<DrawPlan> draws;
	const bool hasFontPt = style && std::isfinite(style->fontSizePt) && style->fontSizePt > 0.0;

	for (const TextHit &hit : hits) {
		if (hit.quads.isEmpty()) continue;
		RedactPagePlan &pp = planForPage(redactPages, hit.page);
		for (const PdfEditQuad &q : hit.quads) {
			if (!appendQuadMark(pp, q)) {
				return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("命中 quad 非法"), err);
			}
		}
		if (!newText.isEmpty()) {
			PdfEditRect box{};
			const double firstH = hitUnionBox(hit.quads, box);
			if (box.w <= 0.0 || box.h <= 0.0) {
				return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("命中区域为空，无法放置新文本"), err);
			}
			DrawPlan d;
			d.page = hit.page;
			d.box = OverlayRect{ box.x, box.y, box.w, box.h };
			d.fontPt = hasFontPt ? style->fontSizePt : std::max(4.0, std::min(300.0, firstH * 0.85));
			draws.push_back(d);
		}
	}

	// 3) 新文本样式：fontPath 为空默认 "@document"（原文字体优先）；单行缩字号（fitMode=1）
	OverlayTextStyle base;
	base.fontRequest = (style && style->fontPath && style->fontPath[0]) ? std::string(style->fontPath) : std::string("@document");
	base.bold = (style && style->bold != 0) ? 1 : 0;
	base.alignment = style ? std::clamp(style->alignment, 0, 2) : 0;
	base.lineHeight = (style && std::isfinite(style->lineHeight) && style->lineHeight > 0.0) ? std::max(0.8, std::min(5.0, style->lineHeight)) : 1.0;
	base.opacity = (style && std::isfinite(style->opacity) && style->opacity > 0.0) ? std::max(0.01, std::min(1.0, style->opacity)) : 1.0;
	base.autoWrap = 0;
	base.fitMode = 1;
	base.fitMinScale = 0.5;
	base.backgroundRgb = -1;
	if (style && style->color.a != 0) {
		base.hasColor = true;
		base.colorR = style->color.r;
		base.colorG = style->color.g;
		base.colorB = style->color.b;
	}

	const int totalSteps = static_cast<int>(draws.size()) + 2;
	if (progressCancelled(0, totalSteps, "replace-text")) {
		return fail(PDF_EDIT_ERR_CANCELLED, QStringLiteral("改字已取消"), err);
	}
	const QList<QByteArray> redoKeep = m_redo;
	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	bool cancelled = false;
	std::string opErr;
	const auto prog = progressBridge();

	// 4) 先全部脱敏（透明删除，不填色块）
	bool ok = runMuOp([&](std::string &e) {
		return redactDocumentPages(c, m_doc, redactPages, 0x000000, /*fill=*/0, /*removeMetadata=*/0, "replace-text", prog, cancelled, e);
	}, opErr) && !cancelled;

	// 5) 再在原 bbox 叠加新文本（必须在全部脱敏之后，否则新文字会被后续脱敏过滤删掉）
	if (ok && !newText.isEmpty()) {
		const std::string newUtf8 = toUtf8Std(newText);
		for (size_t i = 0; i < draws.size(); ++i) {
			if (progressCancelled(static_cast<int>(i) + 1, totalSteps, "replace-text-draw")) {
				cancelled = true;
				ok = false;
				break;
			}
			const DrawPlan &d = draws[i];
			OverlayTextStyle st = base;
			st.fontSizePt = d.fontPt;
			if (!runMuOp([&](std::string &e) {
					return overlayAddTextBox(c, m_doc, d.page, d.box, newUtf8, st, m_fonts, e);
				}, opErr)) {
				ok = false;
				break;
			}
		}
	}

	if (!ok) {
		const int code = isFontArgError(opErr) ? PDF_EDIT_ERR_INVALID_ARG : PDF_EDIT_ERR_INTERNAL;
		return abortMutation(cancelled, redoKeep, QStringLiteral("改字"), QStringLiteral("改字已取消（已回滚）"), opErr, code, err);
	}
	for (const RedactPagePlan &pp : redactPages) markModifiedPage(pp.page);
	return doneOk(err);
}

// 一步 Undo；进度可取消；相同参数二次调用 no-op
bool PdfEditSession::optimize(const PdfEditOptimizeOptions *opt, QString &err)
{
	if (!requireOpen(err)) return false;
	if (!enterLongTask(err)) return false;
	struct LongTaskRelease release{ this };

	PdfEditOptimizeOptions o;
	if (!normalizeOptimizeOptions(opt, o)) {
		return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("opt 参数非法（maxImageDpi∈0~2400, jpegQuality∈0~100）"), err);
	}

	// 幂等：同一工作副本上相同参数已成功执行过 -> no-op（不重复 JPEG 重编码降质、不重复拍快照）
	const QString key = QStringLiteral("dpi=%1;q=%2;meta=%3").arg(o.maxImageDpi).arg(o.jpegQuality).arg(o.removeMetadata);
	if (m_lastOptimizeKey == key) return doneOk(err);

	if (progressCancelled(0, 4, "optimize")) {
		return fail(PDF_EDIT_ERR_CANCELLED, QStringLiteral("优化已取消"), err);
	}
	const QList<QByteArray> redoKeep = m_redo;
	if (!snapshotBeforeMutation(err)) return false;

	fz_context *c = m_ctx.get();
	std::string opErr;
	bool cancelled = false;
	bool ok = true;

	// 阶段 A：图片降采样 / 有损图 JPEG 重编码
	if (o.maxImageDpi > 0 || o.jpegQuality > 0) {
		if (progressCancelled(1, 4, "optimize-images")) cancelled = true;
		else ok = runMuOp([&](std::string &e) { return optimizeDocumentImages(c, m_doc, o.maxImageDpi, o.jpegQuality, e); }, opErr);
	}
	// 阶段 B：清元数据（与 W1 共用实现）
	if (ok && !cancelled && o.removeMetadata) {
		if (progressCancelled(2, 4, "optimize-meta")) cancelled = true;
		else ok = runMuOp([&](std::string &e) { return clearDocumentMetadata(c, m_doc, e); }, opErr);
	}
	// 阶段 C：garbage=3 + compress=1 全量重写后明文重开工作副本（对象回收/去重/流压缩）
	if (ok && !cancelled) {
		if (progressCancelled(3, 4, "optimize-pack")) {
			cancelled = true;
		} else {
			PdfEditSaveOptions so = pdfEditDefaultSaveOptions();
			so.mode = 1;
			so.garbage = 3;
			so.compress = 1;
			so.compressImages = 0;
			so.compressFonts = 0;
			so.makeBackup = 0;
			so.preserveMetadata = 1;
			so.encryptMode = 1;   // 明文重开（同 undo/redo 快照口径；原加密需 KEEP 保存请先 SetPasswords）
			QByteArray packed;
			QString serErr;
			if (!serializeCurrent(so, packed, serErr, /*subsetFonts=*/false) || !replaceDocFromData(packed, /*needAuth=*/false, serErr)) {
				opErr = toUtf8Std(serErr);
				ok = false;
			}
		}
	}

	if (ok && !cancelled && progressCancelled(4, 4, "optimize")) cancelled = true;
	if (!ok || cancelled) {
		return abortMutation(cancelled, redoKeep, QStringLiteral("优化"), QStringLiteral("优化已取消（已回滚）"), opErr, PDF_EDIT_ERR_INTERNAL, err);
	}
	m_lastOptimizeKey = key;
	markStructureModified();   // 文档已重载：预览整篇重载、页树无变化
	return doneOk(err);
}


} // namespace scpdf
