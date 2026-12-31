#include "PdfEditFormOps.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <unordered_map>

namespace scpdf {

namespace {

std::string trimLower(std::string s)
{
	size_t b = 0, e = s.size();
	while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
	while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
	s = s.substr(b, e - b);
	for (char &ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	return s;
}

int mapFieldType(fz_context *ctx, pdf_annot *w)
{
	const enum pdf_widget_type t = pdf_widget_type(ctx, w);
	switch (t) {
		case PDF_WIDGET_TYPE_TEXT:        return 0;
		case PDF_WIDGET_TYPE_CHECKBOX:    return 1;
		case PDF_WIDGET_TYPE_RADIOBUTTON: return 2;
		case PDF_WIDGET_TYPE_COMBOBOX:
		case PDF_WIDGET_TYPE_LISTBOX:     return 3;
		case PDF_WIDGET_TYPE_SIGNATURE:   return 4;
		default:                          return -1;
	}
}

std::string fieldNameOf(fz_context *ctx, pdf_annot *w)
{
	char *n = pdf_load_field_name(ctx, pdf_annot_obj(ctx, w));
	if (!n) return std::string();
	std::string s(n);
	fz_free(ctx, n);
	return s;
}

std::string fieldValueOf(fz_context *ctx, pdf_annot *w)
{
	const char *v = pdf_annot_field_value(ctx, w);
	return v ? std::string(v) : std::string();
}

// 校验并归一化复选框值；返回空串表示非法
std::string normalizeCheckbox(fz_context *ctx, pdf_annot *w, const std::string &value)
{
	const std::string low = trimLower(value);
	bool on = false;
	if (low.empty() || low == "off" || low == "false" || low == "0" || low == "no") {
		on = false;
	} else if (low == "on" || low == "true" || low == "1" || low == "yes") {
		on = true;
	} else {
		return std::string();   // 非法布尔值
	}

	std::string onName = "Yes";
	pdf_obj *fieldObj = pdf_annot_obj(ctx, w);
	pdf_obj *onObj = pdf_button_field_on_state(ctx, fieldObj);
	if (onObj) {
		const char *nm = pdf_to_name(ctx, onObj);
		if (nm && *nm && std::strcmp(nm, "Off") != 0) onName = nm;
	}
	return on ? onName : std::string("Off");
}

bool choiceValueAllowed(fz_context *ctx, pdf_annot *w, const std::string &value)
{
	if (value.empty()) return true;     // 允许清空
	pdf_obj *fieldObj = pdf_annot_obj(ctx, w);
	const int n = pdf_choice_field_option_count(ctx, fieldObj);
	if (n <= 0) return true;             // 无选项表：交由 MuPDF 处理
	for (int i = 0; i < n; ++i) {
		const char *ev = pdf_choice_field_option(ctx, fieldObj, 1, i);
		const char *disp = pdf_choice_field_option(ctx, fieldObj, 0, i);
		if ((ev && value == ev) || (disp && value == disp)) return true;
	}
	return false;
}

} // namespace

bool formListFields(fz_context *ctx, pdf_document *doc,
					std::vector<FormFieldRecord> &out, std::string &err)
{
	out.clear();
	err.clear();
	if (!ctx || !doc) {
		err = "表单枚举参数非法";
		return false;
	}

	const int pages = pdf_count_pages(ctx, doc);
	std::unordered_map<std::string, size_t> index;
	bool failed = false;

	for (int p = 0; p < pages && !failed; ++p) {
		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, p);
			for (pdf_annot *w = pdf_first_widget(ctx, pg); w; w = pdf_next_widget(ctx, w)) {
				const int type = mapFieldType(ctx, w);
				if (type < 0) continue;

				const std::string name = fieldNameOf(ctx, w);
				if (name.empty()) continue;
				const std::string value = fieldValueOf(ctx, w);
				const bool ro = pdf_widget_is_readonly(ctx, w) != 0;
				const fz_rect r = pdf_bound_widget(ctx, w);

				auto it = index.find(name);
				if (it == index.end()) {
					FormFieldRecord rec;
					rec.page = p;
					rec.x = static_cast<double>(r.x0);
					rec.y = static_cast<double>(r.y0);
					rec.w = static_cast<double>(r.x1 - r.x0);
					rec.h = static_cast<double>(r.y1 - r.y0);
					rec.type = type;
					rec.readOnly = ro;
					rec.name = name;
					rec.value = value;
					index[name] = out.size();
					out.push_back(rec);
				} else {
					// 同名多 widget（单选组/跨页字段）：合并矩形与状态
					FormFieldRecord &rec = out[it->second];
					if (rec.page != p) rec.page = -1;
					const double nx0 = std::min(rec.x, static_cast<double>(r.x0));
					const double ny0 = std::min(rec.y, static_cast<double>(r.y0));
					const double nx1 = std::max(rec.x + rec.w, static_cast<double>(r.x1));
					const double ny1 = std::max(rec.y + rec.h, static_cast<double>(r.y1));
					rec.x = nx0;
					rec.y = ny0;
					rec.w = nx1 - nx0;
					rec.h = ny1 - ny0;
					rec.readOnly = rec.readOnly || ro;
					if (rec.value.empty() && !value.empty()) rec.value = value;
				}
			}
		}
		fz_catch(ctx) {
			failed = true;
			const char *m = fz_caught_message(ctx);
			err = m ? m : "读取表单字段失败";
		}
		if (pg) pdf_drop_page(ctx, pg);
	}

	return !failed;
}

FormSetStatus formSetFieldValue(fz_context *ctx, pdf_document *doc,
								const std::string &name, const std::string &value,
								std::string &err)
{
	err.clear();
	if (!ctx || !doc || name.empty()) {
		err = "字段名不能为空";
		return FormSetError;
	}

	const int pages = pdf_count_pages(ctx, doc);
	bool found = false;
	bool readOnly = false;
	int firstType = -1;
	std::string effective = value;
	std::string firstTypeError;
	bool failed = false;

	// 第一遍：定位字段、检查只读/类型、校验并归一化值
	for (int p = 0; p < pages && !failed && !found; ++p) {
		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, p);
			for (pdf_annot *w = pdf_first_widget(ctx, pg); w; w = pdf_next_widget(ctx, w)) {
				if (fieldNameOf(ctx, w) != name) continue;
				found = true;
				firstType = mapFieldType(ctx, w);
				readOnly = pdf_widget_is_readonly(ctx, w) != 0;
				if (readOnly) {
					firstTypeError = "字段为只读";
					break;
				}
				if (firstType == 4 || pdf_widget_type(ctx, w) == PDF_WIDGET_TYPE_SIGNATURE) {
					firstType = 4;
					firstTypeError = "签名域不支持直接设值";
					break;
				}
				if (firstType == 1) {
					effective = normalizeCheckbox(ctx, w, value);
					if (effective.empty()) {
						firstType = -2;
						firstTypeError = "复选框值应为 true/false（或 Yes/Off）";
					}
				} else if (firstType == 3) {
					if (!choiceValueAllowed(ctx, w, value)) {
						firstType = -2;
						firstTypeError = "下拉/列表值不在字段选项内";
					}
				}
				break;
			}
		}
		fz_catch(ctx) {
			failed = true;
			const char *m = fz_caught_message(ctx);
			err = m ? m : "读取表单字段失败";
		}
		if (pg) pdf_drop_page(ctx, pg);
	}

	if (failed) return FormSetError;
	if (!found) {
		err = "未找到表单字段: " + name;
		return FormSetNotFound;
	}
	if (readOnly) {
		err = firstTypeError;
		return FormSetReadOnly;
	}
	if (firstType == 4) {
		err = firstTypeError;
		return FormSetUnsupported;
	}
	if (firstType == -2) {
		err = firstTypeError;
		return FormSetInvalidValue;
	}

	// 第二遍：写入同名全部 widget 并刷新页面外观
	bool wrote = false;
	for (int p = 0; p < pages && !failed; ++p) {
		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, p);
			bool touched = false;
			for (pdf_annot *w = pdf_first_widget(ctx, pg); w; w = pdf_next_widget(ctx, w)) {
				if (fieldNameOf(ctx, w) != name) continue;
				if (pdf_widget_is_readonly(ctx, w)) {
					readOnly = true;
					continue;
				}
				const enum pdf_widget_type t = pdf_widget_type(ctx, w);
				if (t == PDF_WIDGET_TYPE_SIGNATURE) continue;
				const int rc = pdf_set_annot_field_value(ctx, doc, w, effective.c_str(), 1);
				if (rc == 0) {
					// 部分 MuPDF 版本对“值未变化”也返回 0；再确认实际值
					const std::string now = fieldValueOf(ctx, w);
					if (now != effective) {
						firstType = -2;
						firstTypeError = "MuPDF 拒绝写入该字段值";
						failed = true;
						break;
					}
				}
				pdf_update_widget(ctx, w);
				touched = true;
				wrote = true;
			}
			if (!failed && touched) pdf_update_page(ctx, pg);
		}
		fz_catch(ctx) {
			failed = true;
			const char *m = fz_caught_message(ctx);
			err = m ? m : "写入表单字段失败";
		}
		if (pg) pdf_drop_page(ctx, pg);
	}

	if (failed) {
		if (err.empty()) err = firstTypeError;
		return FormSetError;
	}
	if (readOnly && !wrote) {
		err = "字段为只读";
		return FormSetReadOnly;
	}
	if (firstType == -2) {
		err = firstTypeError;
		return FormSetInvalidValue;
	}
	if (!wrote) {
		err = "字段不可写入";
		return FormSetUnsupported;
	}
	return FormSetOk;
}

FormFlattenStatus formFlatten(fz_context *ctx, pdf_document *doc, int flags,
							  const std::function<int(int, int, const char *)> &progress,
							  std::string &err)
{
	(void)flags;    // 预留：当前统一矢量烘焙全部 widgets
	err.clear();
	if (!ctx || !doc) {
		err = "展平参数非法";
		return FormFlattenError;
	}

	if (progress && progress(0, 1, "flatten-form") != 0) {
		err = "已取消";
		return FormFlattenCancelled;
	}

	bool failed = false;
	fz_try(ctx) {
		pdf_bake_document(ctx, doc, /*bake_annots=*/0, /*bake_widgets=*/1);
	}
	fz_catch(ctx) {
		failed = true;
		const char *m = fz_caught_message(ctx);
		err = m ? m : "表单展平失败";
	}
	if (failed) return FormFlattenError;

	if (progress) progress(1, 1, "flatten-form");
	return FormFlattenOk;
}

} // namespace scpdf
