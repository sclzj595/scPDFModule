#ifndef PDF_EDIT_REDACT_OPS_H
#define PDF_EDIT_REDACT_OPS_H

/// v3 编辑内核 STL C++ 不动Qt相关
/// @author lzj 2027-1-1
// rect / quad 界面显示坐标  左上原点
// 原地操作文档框  创建 Redact 注解 -> pdf_apply_redaction 真正过滤内容流（文本/矢量/图片）；
// 不用MuPDF的 black_boxes = 0 按照fillRgb叠加

#include "scChatPdfEditApi.h"

#include <functional>
#include <string>
#include <vector>

// 前置写好
struct fz_context;
struct pdf_document;

namespace scpdf {

// 单个区域 
struct RedactMark {
	int isQuad = 0;
	PdfEditRect rect{};
	PdfEditQuad quad{};
};

// one page 确保 0-based
struct RedactPagePlan {
	std::vector<RedactMark> marks;
	int page = -1;
};

// 归一化 PdfEditRedactOptions：NULL -> 默认 {fillRgb=0x000000, removeMetadata=0, fill=1}；
// fillRgb 取低 24 位；structSize 不足以覆盖 fillRgb/removeMetadata 返回 false（fill 缺省按 1）。
bool normalizeRedactOptions(const PdfEditRedactOptions *in, PdfEditRedactOptions &out);

// 归一化 PdfEditOptimizeOptions：NULL -> 全 0（仅回收/压缩）；
// 范围：maxImageDpi [0,2400]、jpegQuality [0,100]，越界返回 false。
bool normalizeOptimizeOptions(const PdfEditOptimizeOptions *in, PdfEditOptimizeOptions &out);

// 删除 trailer /Info 与 catalog /Metadata（XMP）；脱敏(removeMetadata=1) 与 Optimize 共用
bool clearDocumentMetadata(fz_context *ctx, pdf_document *doc, std::string &err);

// 图片优化（MuPDF pdf_rewrite_images）：maxImageDpi>0 按有效 DPI 降采样；jpegQuality>0 对有损图重编 JPEG
bool optimizeDocumentImages(fz_context *ctx, pdf_document *doc, int maxImageDpi, int jpegQuality, std::string &err);

// 整批 逐页去操作创建 然后逐步应用  fillrgb
// 最后要清元数据  prog 非0就取消
bool redactDocumentPages(fz_context *ctx, pdf_document *doc, const std::vector<RedactPagePlan> &pages, 
	int fillRgb, int fill, int removeMetadata, const char *stage, 
	const std::function<int(int, int, const char *)> prog, bool &cancelled, std::string &err);

} // namespace scpdf

#endif // PDF_EDIT_REDACT_OPS_H