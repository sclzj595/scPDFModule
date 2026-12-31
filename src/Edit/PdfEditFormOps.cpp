#include "PdfEditFormOps.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>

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

// 按钮 on-state 名；无有效 on-state 时回退 Yes
std::string buttonOnName(fz_context *ctx, pdf_annot *w)
{
	pdf_obj *onObj = pdf_button_field_on_state(ctx, pdf_annot_obj(ctx, w));
	if (onObj) {
		const char *nm = pdf_to_name(ctx, onObj);
		if (nm && *nm && std::strcmp(nm, "Off") != 0) return std::string(nm);
	}
	return std::string("Yes");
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
	const std::string onName = buttonOnName(ctx, w);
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

// 下拉/列表：把调用方传入的 export 或 display 统一映射为 PDF /Opt 的 export 值再写入 /V；
// /Opt 为 [[(export)(display)] ...] 时 /V 必须写 export，否则 MuPDF/阅读器选项匹配会失效。
std::string choiceExportValue(fz_context *ctx, pdf_annot *w, const std::string &value)
{
	if (value.empty()) return value;
	pdf_obj *fieldObj = pdf_annot_obj(ctx, w);
	const int n = pdf_choice_field_option_count(ctx, fieldObj);
	if (n <= 0) return value;
	// 先按 export 精确匹配（export 本身优先，避免某选项 display 与另一选项 export 相同）
	for (int i = 0; i < n; ++i) {
		const char *ev = pdf_choice_field_option(ctx, fieldObj, 1, i);
		if (ev && value == ev) return value;
	}
	// 再按 display 匹配并取对应 export；旧式 /Opt 单字符串数组无独立 display 时 ev 即 display
	for (int i = 0; i < n; ++i) {
		const char *disp = pdf_choice_field_option(ctx, fieldObj, 0, i);
		if (!disp || value != disp) continue;
		const char *ev = pdf_choice_field_option(ctx, fieldObj, 1, i);
		if (ev && *ev) return std::string(ev);
		return value;
	}
	return value;
}

// 读取某页 widget 的选择项：单选收集 on-state，下拉/列表收集 /Opt 显示值
void appendWidgetOptions(fz_context *ctx, pdf_annot *w, int fieldType,
						 std::vector<std::string> &out, std::unordered_set<std::string> &seen)
{
	auto addOne = [&](const char *s) {
		if (!s || !*s) return;
		std::string v(s);
		if (seen.insert(v).second) out.push_back(v);
	};
	pdf_obj *fieldObj = pdf_annot_obj(ctx, w);
	if (fieldType == 2) {
		addOne(buttonOnName(ctx, w).c_str());
	} else if (fieldType == 3) {
		const int n = pdf_choice_field_option_count(ctx, fieldObj);
		for (int i = 0; i < n; ++i) {
			const char *disp = pdf_choice_field_option(ctx, fieldObj, 0, i);
			const char *exp = pdf_choice_field_option(ctx, fieldObj, 1, i);
			addOne((disp && *disp) ? disp : exp);
		}
	}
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
					// 同名多 widget：仅同页合并矩形；跨页字段 page=-1，rect 保留首个 widget
					FormFieldRecord &rec = out[it->second];
					if (rec.page == p) {
						const double nx0 = std::min(rec.x, static_cast<double>(r.x0));
						const double ny0 = std::min(rec.y, static_cast<double>(r.y0));
						const double nx1 = std::max(rec.x + rec.w, static_cast<double>(r.x1));
						const double ny1 = std::max(rec.y + rec.h, static_cast<double>(r.y1));
						rec.x = nx0;
						rec.y = ny0;
						rec.w = nx1 - nx0;
						rec.h = ny1 - ny0;
					} else if (rec.page != -1) {
						rec.page = -1;
					}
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

FormSetStatus formValidateFieldValue(fz_context *ctx, pdf_document *doc,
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
	bool anyReadOnly = false;
	bool anySignature = false;
	int fieldType = -1;
	bool invalidValue = false;
	std::string invalidMsg;
	bool failed = false;

	// 第一遍：扫描同名全部 widget 做字段级校验（只读/签名/类型/选项），避免只校验首个 widget
	bool checkboxValidated = false;
	bool choiceAllowed = false;
	bool choiceChecked = false;
	std::unordered_set<std::string> radioStates;
	bool radioSeen = false;

	for (int p = 0; p < pages && !failed; ++p) {
		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, p);
			for (pdf_annot *w = pdf_first_widget(ctx, pg); w; w = pdf_next_widget(ctx, w)) {
				if (fieldNameOf(ctx, w) != name) continue;
				const int t = mapFieldType(ctx, w);
				if (t < 0) continue;
				if (!found) {
					found = true;
					fieldType = t;
				}
				if (pdf_widget_is_readonly(ctx, w) != 0) anyReadOnly = true;
				if (t == 4 || pdf_widget_type(ctx, w) == PDF_WIDGET_TYPE_SIGNATURE) anySignature = true;
				if (t == 1 && !checkboxValidated) {
					checkboxValidated = true;
					if (normalizeCheckbox(ctx, w, value).empty()) {
						invalidValue = true;
						invalidMsg = "复选框值应为 true/false（或 Yes/Off）";
					}
				} else if (t == 3) {
					choiceChecked = true;
					if (choiceValueAllowed(ctx, w, value)) choiceAllowed = true;
				} else if (t == 2) {
					radioSeen = true;
					const std::string on = buttonOnName(ctx, w);
					if (!on.empty()) radioStates.insert(on);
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

	if (failed) return FormSetError;
	if (!found) {
		err = "未找到表单字段: " + name;
		return FormSetNotFound;
	}
	if (anySignature || fieldType == 4) {
		err = "签名域不支持直接设值";
		return FormSetUnsupported;
	}
	if (anyReadOnly) {
		err = "字段为只读";
		return FormSetReadOnly;
	}
	if (fieldType == 3 && choiceChecked && !value.empty() && !choiceAllowed) {
		invalidValue = true;
		invalidMsg = "下拉/列表值不在字段选项内";
	}
	if (fieldType == 2 && radioSeen && !value.empty() && value != "Off" &&
		radioStates.find(value) == radioStates.end()) {
		invalidValue = true;
		invalidMsg = "单选值不在字段选项内";
	}
	if (invalidValue) {
		err = invalidMsg;
		return FormSetInvalidValue;
	}
	err.clear();
	return FormSetOk;
}

FormSetStatus formSetFieldValue(fz_context *ctx, pdf_document *doc,
								const std::string &name, const std::string &value,
								std::string &err)
{
	// 字段级校验与写入分离：调用方可在拍快照前先做预校验，避免纯校验失败误回滚
	const FormSetStatus pre = formValidateFieldValue(ctx, doc, name, value, err);
	if (pre != FormSetOk) return pre;

	const int pages = pdf_count_pages(ctx, doc);
	// 第二遍：写入同名全部 widget 并刷新页面外观；写入被拒与异常分开返回
	bool failed = false;
	bool wrote = false;
	bool rejected = false;
	bool hitReadOnly = false;
	std::string rejectMsg;
	for (int p = 0; p < pages && !failed && !rejected; ++p) {
		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, p);
			bool touched = false;
			for (pdf_annot *w = pdf_first_widget(ctx, pg); w; w = pdf_next_widget(ctx, w)) {
				if (fieldNameOf(ctx, w) != name) continue;
				if (pdf_widget_is_readonly(ctx, w)) {
					hitReadOnly = true;
					continue;
				}
				const enum pdf_widget_type t = pdf_widget_type(ctx, w);
				if (t == PDF_WIDGET_TYPE_SIGNATURE) continue;
				std::string effective = value;
				if (t == PDF_WIDGET_TYPE_CHECKBOX) {
					effective = normalizeCheckbox(ctx, w, value);
					if (effective.empty()) {
						rejected = true;
						rejectMsg = "复选框值应为 true/false（或 Yes/Off）";
						break;
					}
				} else if (t == PDF_WIDGET_TYPE_COMBOBOX || t == PDF_WIDGET_TYPE_LISTBOX) {
					effective = choiceExportValue(ctx, w, value);
				}
				const int rc = pdf_set_annot_field_value(ctx, doc, w, effective.c_str(), 1);
				if (rc == 0) {
					// 部分 MuPDF 版本对“值未变化”也返回 0；再确认实际值
					const std::string now = fieldValueOf(ctx, w);
					if (now != effective) {
						rejected = true;
						rejectMsg = "MuPDF 拒绝写入该字段值";
						break;
					}
				}
				pdf_update_widget(ctx, w);
				touched = true;
				wrote = true;
			}
			if (!failed && !rejected && touched) pdf_update_page(ctx, pg);
		}
		fz_catch(ctx) {
			failed = true;
			const char *m = fz_caught_message(ctx);
			err = m ? m : "写入表单字段失败";
		}
		if (pg) pdf_drop_page(ctx, pg);
	}

	if (failed) return FormSetError;
	if (rejected) {
		err = rejectMsg;
		return FormSetInvalidValue;
	}
	if (hitReadOnly) {
		err = "字段为只读";
		return FormSetReadOnly;
	}
	if (!wrote) {
		err = "字段不可写入";
		return FormSetUnsupported;
	}
	return FormSetOk;
}

FormHitStatus formFindFieldAt(fz_context *ctx, pdf_document *doc, int page,
							  double x, double y, FormFieldRecord &out, std::string &err)
{
	out = FormFieldRecord{};
	err.clear();
	if (!ctx || !doc) {
		err = "表单命中参数非法";
		return FormHitError;
	}
	const int pages = pdf_count_pages(ctx, doc);
	if (page < 0 || page >= pages) {
		err = "page 越界";
		return FormHitError;
	}

	FormHitStatus status = FormHitNone;
	pdf_page *pg = nullptr;
	bool failed = false;
	fz_var(pg);
	fz_try(ctx) {
		pg = pdf_load_page(ctx, doc, page);
		for (pdf_annot *w = pdf_first_widget(ctx, pg); w; w = pdf_next_widget(ctx, w)) {
			const int t = mapFieldType(ctx, w);
			if (t < 0) continue;
			const fz_rect r = pdf_bound_widget(ctx, w);
			if (x < static_cast<double>(r.x0) || x > static_cast<double>(r.x1) ||
				y < static_cast<double>(r.y0) || y > static_cast<double>(r.y1)) {
				continue;
			}
			out.page = page;
			out.x = static_cast<double>(r.x0);
			out.y = static_cast<double>(r.y0);
			out.w = static_cast<double>(r.x1 - r.x0);
			out.h = static_cast<double>(r.y1 - r.y0);
			out.type = t;
			out.readOnly = pdf_widget_is_readonly(ctx, w) != 0;
			out.name = fieldNameOf(ctx, w);
			out.value = fieldValueOf(ctx, w);
			if (out.name.empty()) {
				status = FormHitNone;
				continue;
			}
			if (out.type == 4) status = FormHitSignature;
			else if (out.readOnly) status = FormHitReadOnly;
			else status = FormHitOk;
			break;
		}
	}
	fz_catch(ctx) {
		failed = true;
		const char *m = fz_caught_message(ctx);
		err = m ? m : "查询表单命中失败";
	}
	if (pg) pdf_drop_page(ctx, pg);
	if (failed) return FormHitError;
	return status;
}

bool formFieldOptions(fz_context *ctx, pdf_document *doc, const std::string &name,
					  std::vector<std::string> &out, std::string &err)
{
	out.clear();
	err.clear();
	if (!ctx || !doc || name.empty()) {
		err = "字段名不能为空";
		return false;
	}
	const int pages = pdf_count_pages(ctx, doc);
	int fieldType = -1;
	bool failed = false;
	std::unordered_set<std::string> seen;
	for (int p = 0; p < pages && !failed; ++p) {
		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, p);
			for (pdf_annot *w = pdf_first_widget(ctx, pg); w; w = pdf_next_widget(ctx, w)) {
				if (fieldNameOf(ctx, w) != name) continue;
				const int t = mapFieldType(ctx, w);
				if (t < 0) continue;
				if (fieldType < 0) fieldType = t;
				if (t == 2 || t == 3) {
					appendWidgetOptions(ctx, w, t, out, seen);
				} else if (t == 1) {
					// 复选框只提供 Off/on 二态，不进入下拉选项
				}
			}
		}
		fz_catch(ctx) {
			failed = true;
			const char *m = fz_caught_message(ctx);
			err = m ? m : "读取字段选项失败";
		}
		if (pg) pdf_drop_page(ctx, pg);
	}
	if (failed) {
		out.clear();
		return false;
	}
	(void)fieldType;
	return true;
}

bool formFieldDisplayValue(fz_context *ctx, pdf_document *doc, const std::string &name,
						   const std::string &rawValue, std::string &out, std::string &err)
{
	out = rawValue;
	err.clear();
	if (!ctx || !doc || name.empty()) {
		err = "字段名不能为空";
		return false;
	}
	const int pages = pdf_count_pages(ctx, doc);
	bool failed = false;
	bool matched = false;
	for (int p = 0; p < pages && !failed && !matched; ++p) {
		pdf_page *pg = nullptr;
		fz_var(pg);
		fz_try(ctx) {
			pg = pdf_load_page(ctx, doc, p);
			for (pdf_annot *w = pdf_first_widget(ctx, pg); w && !matched; w = pdf_next_widget(ctx, w)) {
				if (fieldNameOf(ctx, w) != name) continue;
				if (mapFieldType(ctx, w) != 3) continue;
				pdf_obj *fieldObj = pdf_annot_obj(ctx, w);
				const int n = pdf_choice_field_option_count(ctx, fieldObj);
				for (int i = 0; i < n; ++i) {
					const char *ev = pdf_choice_field_option(ctx, fieldObj, 1, i);
					const char *disp = pdf_choice_field_option(ctx, fieldObj, 0, i);
					if (ev && rawValue == ev) {
						out = (disp && *disp) ? std::string(disp) : rawValue;
						matched = true;
						break;
					}
				}
			}
		}
		fz_catch(ctx) {
			failed = true;
			const char *m = fz_caught_message(ctx);
			err = m ? m : "读取字段选项失败";
		}
		if (pg) pdf_drop_page(ctx, pg);
	}
	if (failed) return false;
	return true;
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

	// 0/1 取消检查由 PdfEditSession::flattenForm 在拍快照前完成，这里不再重复回调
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
