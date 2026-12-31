#ifndef PDF_EDIT_FORM_OPS_H
#define PDF_EDIT_FORM_OPS_H

/// v3 编辑内核 M6：AcroForm 表单字段枚举 / 设值 / 展平
/// @author  lzj  2026-12-31
//
// 不依赖 Qt（只用 C++ 标准库 + MuPDF），便于脱离宿主单独做逻辑验证。
// 约定：
//   - 字段按全限定字段名去重（同名多 widget 如单选组/跨页字段合并为一个记录）；
//   - rect 为页面显示坐标 pt（左上原点，已含 /Rotate 与 CropBox）；
//   - SetFormFieldValue 会更新同名全部 widget；只读/签名域拒绝写入；
//   - FlattenForm 优先走 MuPDF pdf_bake_document 矢量烘焙（widgets 转为页面内容并清除 AcroForm）。

#include <functional>
#include <string>
#include <vector>

struct fz_context;
struct pdf_document;

namespace scpdf {

// 表单字段记录（字段与 C API PdfEditFormFieldInfo 对齐，type: 0 文本 1 复选 2 单选 3 下拉 4 签名）
struct FormFieldRecord {
	int page = -1;                 // 所在页（0-based；跨页为 -1）
	double x = 0.0;
	double y = 0.0;
	double w = 0.0;
	double h = 0.0;
	int type = 0;
	bool readOnly = false;
	std::string name;              // 字段全限定名（UTF-8）
	std::string value;             // 当前值（UTF-8）
};

enum FormSetStatus {
	FormSetOk = 0,
	FormSetNotFound,
	FormSetReadOnly,
	FormSetUnsupported,            // 签名域等暂不支持写入
	FormSetInvalidValue,           // 复选/下拉值非法
	FormSetError
};

// 枚举表单字段（按全限定字段名去重；同页多 widget 合并矩形，跨页字段 page=-1 且
// rect 保留首个 widget 的矩形，不跨页拼接坐标；无表单返回空数组且 true）
bool formListFields(fz_context *ctx, pdf_document *doc,
					std::vector<FormFieldRecord> &out, std::string &err);

// 仅做字段级预校验（不修改文档）：供调用方在拍快照前提前拒绝不存在/只读/非法值
FormSetStatus formValidateFieldValue(fz_context *ctx, pdf_document *doc,
									 const std::string &name, const std::string &value,
									 std::string &err);

// 设置字段值（更新同名全部 widget + 刷新外观）
FormSetStatus formSetFieldValue(fz_context *ctx, pdf_document *doc,
								const std::string &name, const std::string &value,
								std::string &err);

// 按页面显示坐标 pt 精确命中实际 widget（用于 Qt overlay 表单点击；不使用合并后的字段矩形）
enum FormHitStatus {
	FormHitNone = 0,
	FormHitOk,
	FormHitReadOnly,
	FormHitSignature,
	FormHitError
};
FormHitStatus formFindFieldAt(fz_context *ctx, pdf_document *doc, int page,
							  double x, double y, FormFieldRecord &out, std::string &err);

// 字段可选值：单选组返回各 widget 的 on-state 名，下拉/列表返回 /Opt 显示值（回退导出值）
bool formFieldOptions(fz_context *ctx, pdf_document *doc, const std::string &name,
					  std::vector<std::string> &out, std::string &err);

// 把字段当前原始值（/V，通常是 export）映射为下拉/列表显示值；找不到映射时原样返回。
bool formFieldDisplayValue(fz_context *ctx, pdf_document *doc, const std::string &name,
						   const std::string &rawValue, std::string &out, std::string &err);

enum FormFlattenStatus {
	FormFlattenOk = 0,
	FormFlattenCancelled,
	FormFlattenError
};

// 展平表单：pdf_bake_document(ctx, doc, 0, 1) 矢量烘焙；
// 0/1 取消检查由会话层在拍快照前完成，本函数在烘焙后回调 1/1；失败时调用方负责回滚快照。
FormFlattenStatus formFlatten(fz_context *ctx, pdf_document *doc, int flags,
							  const std::function<int(int, int, const char *)> &progress,
							  std::string &err);

} // namespace scpdf

#endif // PDF_EDIT_FORM_OPS_H
