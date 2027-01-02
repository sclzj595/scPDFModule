#ifndef PDF_EDIT_OVERLAY_OPS_H
#define PDF_EDIT_OVERLAY_OPS_H

/// v3 编辑内核 M5：内容叠加级编辑（文本框 / 图片 / 水印 / 展平 POC）
/// @author  lzj  2026-12-31
//
// 全程使用「手写 PDF 内容流 + 显式页面资源名」：
//   - 文本：手动写 BT /Font size Tf Tm <CID> Tj ET，避免 pdf_new_pdf_device 自动
//     分配的资源名覆盖页面原有的 /F0 等字体资源（实测会破坏原文字 ToUnicode）；
//   - 新建字体：pdf_add_cid_font（CID=GID，Identity-H + ToUnicode），保存时统一子集化；
//   - 复用嵌入字体：直接用原资源名 + ToUnicode 反查出的 CID，不重新嵌入；
//   - 图片：pdf_add_image 写入 XObject；透明 PNG 由 MuPDF 自动生成 SMask；
//   - 坐标：输入均为页面显示坐标（左上原点，已含 /Rotate 与 CropBox），
//     内容流开头统一 `q top_ctm cm`（top_ctm = inverse(pdf_page_transform)），
//     文字 Tm 再做 y 翻转 `1 0 0 -1 x y`，保证旋转页/裁剪页方向正确。
// 不依赖 Qt（只用 C++ 标准库 + MuPDF），可脱离宿主单独验证。

#include "PdfEditFontProvider.h"

#include <functional>
#include <string>
#include <vector>

struct fz_context;
struct pdf_document;
struct pdf_annot;

namespace scpdf {

// 水平排版时文本框首行基线距 rect 顶边的比例（baseline = rect.y + fontSize * 该值）。
// 就地改字（PdfEdit_CommitInlineText）用同一常数反推 rect.y，把新文字基线对齐原行基线。
inline constexpr double kOverlayTextBaselineAscent = 0.88;

struct OverlayRect {
	double x = 0.0;
	double y = 0.0;
	double w = 0.0;
	double h = 0.0;
};

struct OverlayTextStyle {
	std::string fontRequest;      // NULL/"" 内置；@document；@name:xxx；@resolved:n；文件路径
	double fontSizePt = 12.0;
	int bold = 0;
	int alignment = 0;            // 0 左 1 中 2 右
	double lineHeight = 1.2;
	double opacity = 1.0;
	int autoWrap = 1;
	int fitMode = 0;              // 0 固定字号；1 超宽按比例缩字号（按最宽行整体缩）；
	double fitMinScale = 0.5;     // fitMode=1 的最小缩放比例（相对 fontSizePt，取值 (0,1]）；缩到下限仍超宽由文本框裁剪兜底
	int backgroundRgb = -1;       // -1 无背景；否则 0xRRGGBB
	bool hasColor = false;        // color.a==0 时沿用默认黑色
	unsigned char colorR = 0;
	unsigned char colorG = 0;
	unsigned char colorB = 0;
	// 旋转绘制（度）：页面显示坐标 y 向下，正角度为顺时针；0 = 水平。
	// 非 0 时以 rect 中心为旋转锚点，逐行沿文本方向居中排版（用于竖排/斜排文字的就地重排）。
	double rotationDeg = 0.0;
};

struct OverlayWatermarkStyle {
	std::string text;
	std::string imgPath;          // 仅用于错误提示；图片字节由调用方读入传入
	double fontSizePt = 36.0;
	bool hasColor = false;
	unsigned char colorR = 0;
	unsigned char colorG = 0;
	unsigned char colorB = 0;
	double opacity = 0.3;
	double rotationDeg = -45.0;
	int tile = 0;
	double scale = 0.35;
	int behindContent = 0;
};

struct OverlayFreeTextStyle {
	double fontSizePt = 12.0;
	double lineHeight = 1.2;
	int alignment = 0;
	bool hasColor = false;
	unsigned char colorR = 0;
	unsigned char colorG = 0;
	unsigned char colorB = 0;
	bool hasInterior = false;
	unsigned char interiorR = 255;
	unsigned char interiorG = 255;
	unsigned char interiorB = 255;
	double strokeWidth = 0.0;
	bool dash = false;
	double opacity = 1.0;
	int rotateDeg = 0;
};

// 纯色填充 多边形 xy = 顶点对 自动闭合填充
struct OverlayPolygon {
	std::vector<double> xy;
};

// 页面内容 顶部叠加纯色多边形 0xRRGGBB
bool overlayFillPolygons(fz_context *ctx, pdf_document *doc, int page, const std::vector<OverlayPolygon> &polys, unsigned int rgb, std::string &err);

// 文本框：rect 为页面显示坐标；text 为 UTF-8。
// 字体先按 style.fontRequest 走 PdfEditFontProvider 解析；若解析到复用嵌入字体，
// 但实际绘制时发现缺字，会整段切内置黑体兜底。
// outLineCount（可空）：回填实际排版的视觉行数，供就地改字回流计算后续行下移量。
bool overlayAddTextBox(fz_context *ctx, pdf_document *doc, int page,
					   const OverlayRect &rect, const std::string &utf8Text,
					   const OverlayTextStyle &style, PdfEditFontProvider &fonts,
					   std::string &err, int *outLineCount = nullptr);

// 度量：按同一排版规则返回文本框视觉行数（不追加页面内容流；可能向页面补充字体资源）。
// outMaxLineWidth（可空）：回填最宽行宽度（pt）；供回流重绘时按实际字宽扩裁框。
// 供就地改字在真正绘制前判断是否需要段落回流下移、以及片段是否溢出改为整行重排。
bool overlayMeasureTextBoxLines(fz_context *ctx, pdf_document *doc, int page,
								const OverlayRect &rect, const std::string &utf8Text,
								const OverlayTextStyle &style, PdfEditFontProvider &fonts,
								int &lineCount, std::string &err, double *outMaxLineWidth = nullptr);

// FreeText 注解：丢弃 MuPDF 内置未嵌入的 ChinaS/Helv 外观，改用手写 /AP 外观流 +
// PdfEditFontProvider 解析出的字体资源（优先复用文档嵌入字体，否则内置 OFL 字体），
// 保证中文 FreeText 保存后字体自包含。annot 需已设置 Rect/Contents，函数只覆盖 /AP 与 /DA。
bool overlaySetFreeTextAppearance(fz_context *ctx, pdf_document *doc, int page,
								  struct pdf_annot *annot, const OverlayRect &rect,
								  const std::string &utf8Text,
								  const OverlayFreeTextStyle &style,
								  PdfEditFontProvider &fonts, std::string &err);

// 图片：imgBytes 为 PNG/JPG/JPEG2000 原始字节（宿主用 QFile 读入，规避 Windows 中文路径）。
bool overlayAddImage(fz_context *ctx, pdf_document *doc, int page,
					 const OverlayRect &rect, const std::string &imgBytes,
					 double opacity, int keepAspect, std::string &err);

// 水印：text 与 imgBytes 二选一；pages 为 0-based 页号列表（空 = 全部页）。
bool overlayAddWatermark(fz_context *ctx, pdf_document *doc,
						 const OverlayWatermarkStyle &style,
						 const std::vector<int> &pages,
						 const std::string &imgBytes,
						 PdfEditFontProvider &fonts, std::string &err);

// 展平注解（生产化）：
//   - flags=0（默认）：矢量烘焙——把每个注解的 /AP 外观流作为 Form XObject 按 /Rect 映射
//     烘焙进页面内容流（保留矢量与文字），随后移除 /Annots；隐藏/NoView 注解不烘焙仅移除，
//     Popup/Link 等无外观交互注解仅移除；无注解页跳过。
//   - flags & PDF_EDIT_FLATTEN_RASTER(0x1)：兼容旧 POC——整页 2x 栅格化（含注解外观，白底
//     不透明位图）叠加到页面内容流顶部后删除 /Annots。
//   - 含表单 Widget 的页面返回错误（由会话层在调用前自动先 FlattenForm 整表展平）。
// progress 非空时按页回报（done/total，stage="flatten-annotations"），返回非 0 则置 *cancelled
// 并中止（调用方负责回滚快照）。
bool overlayFlattenAnnotations(fz_context *ctx, pdf_document *doc,
							   const std::vector<int> &pages, int flags,
							   std::string &err,
							   const std::function<int(int, int, const char *)> &progress = {},
							   bool *cancelled = nullptr);

} // namespace scpdf

#endif // PDF_EDIT_OVERLAY_OPS_H
