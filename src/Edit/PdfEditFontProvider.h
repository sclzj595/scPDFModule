#ifndef PDF_EDIT_FONT_PROVIDER_H
#define PDF_EDIT_FONT_PROVIDER_H

/// v3 编辑内核 M5：字体解析 / 复用文档嵌入字体 / OFL 兜底与子集化
/// @author  lzj  2026-12-31
//
// 不依赖 Qt（只用 C++ 标准库 + MuPDF），便于脱离宿主单独做逻辑验证。
// 字体解析优先级（与 docs/EDIT_V3_PLAN.md §4.6 及 M5 方案一致）：
//   1. 复用当前文档里已嵌入的字体（先检查 ToUnicode 反查 CID 的字符覆盖）；
//      子集缺字 → 整段切换内置 OFL 字体兜底，状态标 PARTIAL；
//   2. 文档未嵌入 → 按字体名找本机同名字体，命中标 SYSTEM；
//   3. 找不到同名 → 按衬线/无衬线分类做近似匹配（内置思源黑体/思源宋体），标 APPROX；
//   4. 显式字体文件路径 → CUSTOM；未指定 fontPath → 内置思源黑体 BUILTIN。

#include <memory>
#include <string>
#include <vector>

struct fz_context;
struct pdf_document;
struct pdf_obj;
struct fz_font;

namespace scpdf {

struct PdfEditFontCache;

enum PdfEditFontStatus {
	PdfEditFontEmbedded = 0,   // 完全匹配：复用文档嵌入字体，字符充足
	PdfEditFontPartial  = 1,   // 部分可用：原嵌入子集缺字，整段已切 fallback
	PdfEditFontSystem   = 2,   // 外部匹配：原字体未嵌入，使用本机同名字体
	PdfEditFontApprox   = 3,   // 近似替换：找不到原字体，使用内置 OFL 近似字体
	PdfEditFontCustom   = 4,   // 显式字体文件路径
	PdfEditFontBuiltin  = 5    // 未指定/内置字体
};

// 解析结果（字段与 C API PdfEditFontMatchInfo 一一对应）
struct PdfEditFontMatch {
	int status = PdfEditFontApprox;
	bool coversAll = false;
	bool embedded = false;
	int missingGlyphCount = 0;
	double matchScore = 0.0;
	std::string fontName;
	std::string token;        // 传给 PdfEditTextStyle.fontPath 的 "@resolved:<id>"
	std::string message;      // 给 UI 的状态说明
	std::string request;      // 原始请求（NULL/"" / "@document" / "@name:..." / 文件路径）
};

// 绘制期用的解析结果（比 Match 多了绘制需要的资源/文件信息）
struct PdfEditResolvedFont {
	int status = PdfEditFontBuiltin;
	bool coversAll = false;
	bool embeddedReuse = false;   // 复用页面已有字体资源（手动写 CID 内容流）
	int embedPage = -1;           // 嵌入字体所在页（0-based）
	std::string embedResource;    // 页面 /Resources /Font 里的资源名，如 F0
	bool fileBacked = false;      // 新建 CID 字体（内置/系统/自定义文件）
	bool serif = false;           // 近似匹配用的分类
	int missingGlyphCount = 0;
	std::string filePath;
	std::string alias;
	std::string fontName;
	std::string request;
	std::string token;
	std::string message;
};

// 字体文件加载缓存 + 解析令牌表；属于 PdfEditSession，随文档 reload 复位缓存。
class PdfEditFontProvider
{
public:
	PdfEditFontProvider();
	~PdfEditFontProvider();

	PdfEditFontProvider(const PdfEditFontProvider &) = delete;
	PdfEditFontProvider &operator=(const PdfEditFontProvider &) = delete;

	// 文档重载（undo/redo/replaceDocFromData）或会话关闭前调用：释放缓存的
	// pdf_obj / fz_font（pdf_obj 必须先于 pdf_document 释放）。
	void resetDocument(fz_context *ctx);

	// 解析字体：用于 PdfEdit_ResolveTextFont（返回状态 + 令牌）
	bool resolve(fz_context *ctx, pdf_document *doc, int page,
				 const double *areaRect, const char *fontRequest, const std::string &utf8Text,
				 PdfEditFontMatch &out, std::string &err);

	// 解析字体：用于实际绘制（@resolved:<id> 会按目标页和实际文字重新校验覆盖）
	bool resolveForDraw(fz_context *ctx, pdf_document *doc, int page,
						const double *areaRect, const char *fontRequest, const std::string &utf8Text,
						PdfEditResolvedFont &out, std::string &err);

	// 取某个字体文件对应的 fz_font 与 pdf_add_cid_font 结果（按文件+别名缓存）。
	// outFz / outObj 为借用指针，所有权在 Provider；调用方不要 drop。
	bool getFileFont(fz_context *ctx, pdf_document *doc,
					 const std::string &filePath, const std::string &alias,
					 fz_font **outFz, pdf_obj **outObj, std::string &err);

	// 内置 OFL 字体路径（思源黑体/思源宋体 TTF）与文件存在判断
	static std::string builtinFontPath(bool serif, std::string *triedDirs = nullptr);
	static bool fileExists(const std::string &path);

private:
	struct CachedFont {
		std::string filePath;
		std::string alias;
		fz_font *fzFont = nullptr;
		pdf_obj *obj = nullptr;
	};

	struct TokenEntry {
		std::string request;
	};

	PdfEditFontCache &fontCache(pdf_document *doc);
	bool resolveInternal(fz_context *ctx, pdf_document *doc, int page,
						 const double *areaRect, const std::string &request,
						 const std::string &utf8Text, PdfEditResolvedFont &out,
						 std::string &err);
	bool resolveDocumentFont(fz_context *ctx, pdf_document *doc, int page,
							 const double *areaRect, const std::string &utf8Text,
							 PdfEditResolvedFont &out, std::string &err);
	bool resolveNamedFont(fz_context *ctx, pdf_document *doc, int page,
						  const std::string &name, const std::string &utf8Text,
						  PdfEditResolvedFont &out, std::string &err);
	bool makeFileFont(fz_context *ctx, pdf_document *doc,
					  const std::string &filePath, const std::string &alias,
					  int status, const std::string &request, const std::string &utf8Text,
					  const std::string &fallbackMessage, bool embeddedHint,
					  PdfEditResolvedFont &out, std::string &err);
	std::string allocateToken(const std::string &request);

	fz_context *m_ctx = nullptr;
	std::vector<CachedFont> m_cache;
	std::vector<TokenEntry> m_tokens;
	std::unique_ptr<PdfEditFontCache> m_fontCache;
};

} // namespace scpdf

#endif // PDF_EDIT_FONT_PROVIDER_H
