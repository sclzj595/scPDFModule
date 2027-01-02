#ifndef PDF_EDIT_REDACT_DEEP_H
#define PDF_EDIT_REDACT_DEEP_H

/// v3 编辑内核 M7 增强：脱敏深层资源过滤（纯 C++/MuPDF，不依赖 Qt）
/// @author  lzj  2027-01-02
//
// MuPDF 的 pdf_apply_redaction 在页面内容层面会递归处理直接绘制的 Form XObject 内容
// （页面内容与 Form 内文字/图片/矢量），但不会处理：
//   1) ExtGState /SMask 软蒙版 Form XObject 内部（软蒙版里画出的文字/图片会原样保留，
//      脱敏后仍可被提取/搜索，且保存文件里仍带敏感内容）；
//   2) Tiling Pattern（PatternType=1）内容流（页面填充被删除后 pattern 流仍留在文件中）；
//   3) Type3 字体 CharProcs（字形被脱敏移除后，对应 CharProc 流仍可能包含敏感载荷）。
//
// 处理方式（按页面脱敏前后两阶段）：
//   - 脱敏前（redactDeepPre）：扫描页面内容流（含 Form XObject / Pattern 递归）的词法
//     并跟踪 CTM（q/Q/cm）。在 `scn/SCN` 使用 Tiling Pattern 时把页面用户空间脱敏区
//     按「pattern 空间 -> 页面用户空间」映射（含当前 CTM 与 pattern /Matrix）换算到
//     pattern cell 空间（周期平铺预像），记录待过滤区域；在 `gs` 使用带 /SMask 的
//     ExtGState 时同样把脱敏区映射到软蒙版 Form 空间。页面脱敏前扫描可确保「脱敏后
//     使用关系已被删除」的资源仍被正确过滤（否则 pattern 流会残留明文）。
//     随后用临时 scratch 页复用 MuPDF 脱敏过滤器过滤这些内容流并写回原流。
//   - 脱敏后（redactDeepPost）：再扫描一次内容流（此时已为脱敏后的内容），统计 Type3
//     字体实际显示用到的字符码，清空未被任何显示引用到的 CharProcs（共享流被其它
//     已显示字形引用时保留）。
// 说明：扫描为轻量词法级（不解释全部图形语义），深度/扫描次数有上限；Type3 仅按简单
// 字体单字节编码统计；嵌套在软蒙版/Pattern 内的 Type3 亦会被覆盖。

#include <string>
#include <vector>

struct fz_context;
struct pdf_document;

namespace scpdf {

struct RedactMark;

// 页面脱敏前：清理软蒙版 Form / Tiling Pattern 内容流中的脱敏区内容
bool redactDeepPre(fz_context *ctx, pdf_document *doc, int page,
				   const std::vector<RedactMark> &marks, std::string &err);

// 页面脱敏后：清理 Type3 未显示字符的 CharProcs
bool redactDeepPost(fz_context *ctx, pdf_document *doc, int page,
					const std::vector<RedactMark> &marks, std::string &err);

} // namespace scpdf

#endif // PDF_EDIT_REDACT_DEEP_H
