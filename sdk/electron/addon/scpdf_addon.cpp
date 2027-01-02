// scChatPdf Electron N-API 插件（@scpdf/pdf-core 原生桥接）
// 仅依赖标准 N-API（NAPI_VERSION 8）与 v3 C API 头；编译为 scpdf_addon.node，
// 运行时依赖同目录/../bin 下的 scChatPdf_qt65.dll 及其 Qt/MuPDF/Poppler 运行时。
//
// 约定：
//   - 句柄用 uint32 id 表示（不带裸指针进 JS），关闭后失效；
//   - 所有 page 参数统一 0-based（内部对 PdfView_* 做 +1）；findText 的 page=-1 表示全部页；
//   - 失败抛出 Error，error.code 为 PDF_EDIT_ERR_* 负值，error.message 为 UTF-8 错误文本；
//   - 插件方法为同步调用（M3 原型），JS 封装层返回 Promise；Electron 请放在 utilityProcess 中调用。

#define NAPI_VERSION 8
#include <node_api.h>

#include "scChatPdfEditApi.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr int kErrBufLen = 512;

struct SessionEntry {
	int kind = 0;     // 1 = PdfViewHandle, 2 = PdfEditHandle
	void *ptr = nullptr;
};

std::mutex g_mutex;
std::unordered_map<uint32_t, SessionEntry> g_sessions;
uint32_t g_nextId = 1;

bool Check(napi_env env, napi_status st, const char *what)
{
	if (st == napi_ok) return true;
	std::string msg = std::string("N-API 调用失败: ") + what +
					  " (status=" + std::to_string(static_cast<int>(st)) + ")";
	napi_throw_error(env, nullptr, msg.c_str());
	return false;
}

#define NAPI_TRY(call) \
	do { if (!Check(env, (call), #call)) return nullptr; } while (0)

void ThrowScError(napi_env env, int code, const char *msg)
{
	if (!msg || !*msg) msg = "scChatPdf 操作失败";
	napi_value msgv = nullptr;
	napi_value err = nullptr;
	napi_value codev = nullptr;
	if (napi_create_string_utf8(env, msg, NAPI_AUTO_LENGTH, &msgv) != napi_ok) {
		napi_throw_error(env, nullptr, msg);
		return;
	}
	if (napi_create_error(env, nullptr, msgv, &err) != napi_ok) {
		napi_throw_error(env, nullptr, msg);
		return;
	}
	if (napi_create_int32(env, code, &codev) == napi_ok) {
		napi_set_named_property(env, err, "code", codev);
	}
	napi_throw(env, err);
}

bool IsNullish(napi_env env, napi_value v)
{
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok) return true;
	return t == napi_undefined || t == napi_null;
}

napi_value Arg(napi_env env, napi_value *argv, size_t argc, size_t i)
{
	if (i < argc && argv[i]) return argv[i];
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

bool GetString(napi_env env, napi_value v, std::string &out)
{
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_string) return false;
	size_t len = 0;
	if (napi_get_value_string_utf8(env, v, nullptr, 0, &len) != napi_ok) return false;
	out.resize(len + 1);
	size_t copied = 0;
	if (napi_get_value_string_utf8(env, v, &out[0], len + 1, &copied) != napi_ok) return false;
	out.resize(copied);
	return true;
}

bool GetOptString(napi_env env, napi_value v, std::string &out)
{
	if (IsNullish(env, v)) {
		out.clear();
		return true;
	}
	return GetString(env, v, out);
}

bool GetInt(napi_env env, napi_value v, int &out)
{
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_number) return false;
	int32_t x = 0;
	if (napi_get_value_int32(env, v, &x) != napi_ok) return false;
	out = static_cast<int>(x);
	return true;
}

bool GetOptInt(napi_env env, napi_value v, int def, int &out)
{
	if (IsNullish(env, v)) {
		out = def;
		return true;
	}
	return GetInt(env, v, out);
}

bool GetDouble(napi_env env, napi_value v, double &out)
{
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_number) return false;
	double x = 0.0;
	if (napi_get_value_double(env, v, &x) != napi_ok) return false;
	out = x;
	return true;
}

bool GetOptDouble(napi_env env, napi_value v, double def, double &out)
{
	if (IsNullish(env, v)) {
		out = def;
		return true;
	}
	return GetDouble(env, v, out);
}

bool GetOptBoolInt(napi_env env, napi_value v, int def, int &out)
{
	if (IsNullish(env, v)) {
		out = def;
		return true;
	}
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok) return false;
	if (t == napi_boolean) {
		bool b = false;
		if (napi_get_value_bool(env, v, &b) != napi_ok) return false;
		out = b ? 1 : 0;
		return true;
	}
	if (t == napi_number) {
		int x = 0;
		if (!GetInt(env, v, x)) return false;
		out = x ? 1 : 0;
		return true;
	}
	return false;
}

napi_value MakeObj(napi_env env)
{
	napi_value o = nullptr;
	napi_create_object(env, &o);
	return o;
}

void SetStr(napi_env env, napi_value obj, const char *name, const std::string &v)
{
	napi_value s = nullptr;
	if (napi_create_string_utf8(env, v.c_str(), v.size(), &s) == napi_ok)
		napi_set_named_property(env, obj, name, s);
}

void SetDouble(napi_env env, napi_value obj, const char *name, double v)
{
	napi_value n = nullptr;
	if (napi_create_double(env, v, &n) == napi_ok)
		napi_set_named_property(env, obj, name, n);
}

void SetInt(napi_env env, napi_value obj, const char *name, int v)
{
	napi_value n = nullptr;
	if (napi_create_int32(env, static_cast<int32_t>(v), &n) == napi_ok)
		napi_set_named_property(env, obj, name, n);
}

void SetBool(napi_env env, napi_value obj, const char *name, bool v)
{
	napi_value n = nullptr;
	if (napi_get_boolean(env, v, &n) == napi_ok)
		napi_set_named_property(env, obj, name, n);
}

bool HasProp(napi_env env, napi_value obj, const char *name)
{
	bool has = false;
	if (napi_has_named_property(env, obj, name, &has) != napi_ok) return false;
	return has;
}

bool GetProp(napi_env env, napi_value obj, const char *name, napi_value &out)
{
	return napi_get_named_property(env, obj, name, &out) == napi_ok;
}

bool GetOptPropInt(napi_env env, napi_value obj, const char *name, int def, int &out)
{
	if (!HasProp(env, obj, name)) {
		out = def;
		return true;
	}
	napi_value v = nullptr;
	if (!GetProp(env, obj, name, v)) return false;
	return GetOptInt(env, v, def, out);
}

bool GetOptPropBoolInt(napi_env env, napi_value obj, const char *name, int def, int &out)
{
	if (!HasProp(env, obj, name)) {
		out = def;
		return true;
	}
	napi_value v = nullptr;
	if (!GetProp(env, obj, name, v)) return false;
	return GetOptBoolInt(env, v, def, out);
}

bool GetOptPropString(napi_env env, napi_value obj, const char *name, std::string &out)
{
	out.clear();
	if (!HasProp(env, obj, name)) return true;
	napi_value v = nullptr;
	if (!GetProp(env, obj, name, v)) return false;
	return GetOptString(env, v, out);
}

// 解析可选的 PdfEditSaveOptions 对象；optOut 非空时字符串指针指向 userPw/ownerPw 持有的缓冲。
bool ParseSaveOptions(napi_env env, napi_value v, PdfEditSaveOptions &o,
					  std::string &userPw, std::string &ownerPw, bool &hasOpt)
{
	o = PdfEditSaveOptions{};
	o.h.structSize = static_cast<int>(sizeof(PdfEditSaveOptions));
	o.h.version = PDF_EDIT_API_VERSION;
	o.mode = 0;
	o.garbage = 2;
	o.compress = 1;
	o.compressImages = 0;
	o.compressFonts = 0;
	o.makeBackup = 1;
	o.preserveMetadata = 1;
	o.encryptMode = 0;
	o.permissions = PDF_EDIT_PERM_DEFAULT;
	o.linearize = 0;
	hasOpt = false;
	if (IsNullish(env, v)) return true;

	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	hasOpt = true;

	if (!GetOptPropInt(env, v, "mode", 0, o.mode)) return false;
	if (!GetOptPropInt(env, v, "garbage", 2, o.garbage)) return false;
	if (!GetOptPropBoolInt(env, v, "compress", 1, o.compress)) return false;
	if (!GetOptPropBoolInt(env, v, "compressImages", 0, o.compressImages)) return false;
	if (!GetOptPropBoolInt(env, v, "compressFonts", 0, o.compressFonts)) return false;
	if (!GetOptPropBoolInt(env, v, "makeBackup", 1, o.makeBackup)) return false;
	if (!GetOptPropBoolInt(env, v, "preserveMetadata", 1, o.preserveMetadata)) return false;
	if (!GetOptPropInt(env, v, "encryptMode", 0, o.encryptMode)) return false;
	if (!GetOptPropBoolInt(env, v, "linearize", 0, o.linearize)) return false;
	if (!GetOptPropString(env, v, "userPassword", userPw)) return false;
	if (!GetOptPropString(env, v, "ownerPassword", ownerPw)) return false;

	if (HasProp(env, v, "permissions")) {
		napi_value pv = nullptr;
		if (!GetProp(env, v, "permissions", pv)) return false;
		uint32_t u = 0;
		napi_valuetype pt = napi_undefined;
		if (napi_typeof(env, pv, &pt) != napi_ok || pt != napi_number || napi_get_value_uint32(env, pv, &u) != napi_ok) return false;
		o.permissions = static_cast<unsigned int>(u);
	}
	o.userPassword = userPw.empty() ? nullptr : userPw.c_str();
	o.ownerPassword = ownerPw.empty() ? nullptr : ownerPw.c_str();
	return true;
}

bool GetIntArray(napi_env env, napi_value v, std::vector<int> &out, bool allowNull)
{
	out.clear();
	if (IsNullish(env, v)) return allowNull;
	bool isArr = false;
	if (napi_is_array(env, v, &isArr) != napi_ok || !isArr) return false;
	uint32_t len = 0;
	if (napi_get_array_length(env, v, &len) != napi_ok) return false;
	out.reserve(len);
	for (uint32_t i = 0; i < len; ++i) {
		napi_value el = nullptr;
		if (napi_get_element(env, v, i, &el) != napi_ok) return false;
		int x = 0;
		if (!GetInt(env, el, x)) return false;
		out.push_back(x);
	}
	return true;
}

bool ParseRect(napi_env env, napi_value v, PdfEditRect &r)
{
	if (IsNullish(env, v)) return false;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	const char *names[4] = { "x", "y", "w", "h" };
	double vals[4] = { 0, 0, 0, 0 };
	for (int i = 0; i < 4; ++i) {
		napi_value pv = nullptr;
		if (!HasProp(env, v, names[i]) || !GetProp(env, v, names[i], pv)) return false;
		if (!GetDouble(env, pv, vals[i])) return false;
	}
	r.x = vals[0];
	r.y = vals[1];
	r.w = vals[2];
	r.h = vals[3];
	return true;
}

bool GetOptPropDouble(napi_env env, napi_value obj, const char *name, double def, double &out)
{
	if (!HasProp(env, obj, name)) { out = def; return true; }
	napi_value v = nullptr;
	if (!GetProp(env, obj, name, v)) return false;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok) return false;
	if (t == napi_undefined || t == napi_null) { out = def; return true; }
	return GetDouble(env, v, out);
}

bool ParseRedactOptions(napi_env env, napi_value v, PdfEditRedactOptions &o)
{
	o = PdfEditRedactOptions{};
	o.h.structSize = static_cast<int>(sizeof(PdfEditRedactOptions));
	o.h.version = PDF_EDIT_API_VERSION;
	o.fillRgb = 0x000000;
	o.removeMetadata = 0;
	o.fill = 1;
	if (IsNullish(env, v)) return true;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	if (!GetOptPropInt(env, v, "fillRgb", 0x000000, o.fillRgb)) return false;
	if (!GetOptPropBoolInt(env, v, "removeMetadata", 0, o.removeMetadata)) return false;
	if (!GetOptPropBoolInt(env, v, "fill", 1, o.fill)) return false;
	return true;
}

bool ParseOptimizeOptions(napi_env env, napi_value v, PdfEditOptimizeOptions &o)
{
	o = PdfEditOptimizeOptions{};
	o.h.structSize = static_cast<int>(sizeof(PdfEditOptimizeOptions));
	o.h.version = PDF_EDIT_API_VERSION;
	o.maxImageDpi = 0;
	o.jpegQuality = 0;
	o.removeMetadata = 0;
	if (IsNullish(env, v)) return true;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	if (!GetOptPropInt(env, v, "maxImageDpi", 0, o.maxImageDpi)) return false;
	if (!GetOptPropInt(env, v, "jpegQuality", 0, o.jpegQuality)) return false;
	if (!GetOptPropBoolInt(env, v, "removeMetadata", 0, o.removeMetadata)) return false;
	return true;
}

// style 可空；fontPath 字符串放在 fontPath 缓冲里，st.fontPath 指向它
// （M7 ReplaceText 用 4 参重载；5 参重载在下方，供需要 hasStyle 的 M5 调用）
bool ParseTextStyle(napi_env env, napi_value v, PdfEditTextStyle &st, std::string &fontPath)
{
	st = PdfEditTextStyle{};
	st.h.structSize = static_cast<int>(sizeof(PdfEditTextStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.fontSizePt = 12.0;
	st.lineHeight = 1.2;
	st.opacity = 1.0;
	st.autoWrap = 1;
	st.backgroundRgb = -1;
	fontPath.clear();
	if (IsNullish(env, v)) return true;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	if (!GetOptPropString(env, v, "fontPath", fontPath)) return false;
	if (!GetOptPropDouble(env, v, "fontSizePt", 12.0, st.fontSizePt)) return false;
	if (!GetOptPropInt(env, v, "bold", 0, st.bold)) return false;
	if (!GetOptPropInt(env, v, "alignment", 0, st.alignment)) return false;
	if (!GetOptPropDouble(env, v, "lineHeight", 1.2, st.lineHeight)) return false;
	if (!GetOptPropDouble(env, v, "opacity", 1.0, st.opacity)) return false;
	if (!GetOptPropInt(env, v, "backgroundRgb", -1, st.backgroundRgb)) return false;
	if (HasProp(env, v, "color")) {
		napi_value cv = nullptr;
		if (!GetProp(env, v, "color", cv)) return false;
		napi_valuetype ct = napi_undefined;
		if (napi_typeof(env, cv, &ct) == napi_ok && ct == napi_object) {
			int r = 0, g = 0, b = 0, a = 255;
			if (!GetOptPropInt(env, cv, "r", 0, r) || !GetOptPropInt(env, cv, "g", 0, g) ||
				!GetOptPropInt(env, cv, "b", 0, b) || !GetOptPropInt(env, cv, "a", 255, a)) return false;
			st.color.r = static_cast<unsigned char>(r & 0xFF);
			st.color.g = static_cast<unsigned char>(g & 0xFF);
			st.color.b = static_cast<unsigned char>(b & 0xFF);
			st.color.a = static_cast<unsigned char>(a & 0xFF);
		}
	}
	st.fontPath = fontPath.empty() ? nullptr : fontPath.c_str();
	return true;
}

napi_value Undefined(napi_env env)
{
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

int ClampByte(int v)
{
	return v < 0 ? 0 : (v > 255 ? 255 : v);
}

// 读取对象上的可选数值属性：缺省/null/undefined 均视为未提供（out 保持不变）
bool ReadNumProp(napi_env env, napi_value obj, const char *name, double &out)
{
	if (!HasProp(env, obj, name)) return true;
	napi_value v = nullptr;
	if (!GetProp(env, obj, name, v)) return false;
	if (IsNullish(env, v)) return true;
	return GetDouble(env, v, out);
}

bool ReadIntProp(napi_env env, napi_value obj, const char *name, int &out)
{
	if (!HasProp(env, obj, name)) return true;
	napi_value v = nullptr;
	if (!GetProp(env, obj, name, v)) return false;
	if (IsNullish(env, v)) return true;
	return GetInt(env, v, out);
}

bool ReadBoolProp(napi_env env, napi_value obj, const char *name, int &out)
{
	if (!HasProp(env, obj, name)) return true;
	napi_value v = nullptr;
	if (!GetProp(env, obj, name, v)) return false;
	if (IsNullish(env, v)) return true;
	return GetOptBoolInt(env, v, out, out);
}

// 颜色：0xRRGGBB 整数，或 {r,g,b,a?}（a 缺省 255；a==0 表示“未指定”，由 C API 用默认色）
bool ParseColor(napi_env env, napi_value v, PdfEditColor &out)
{
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok) return false;
	if (t == napi_number) {
		int x = 0;
		if (!GetInt(env, v, x)) return false;
		out.r = static_cast<unsigned char>((x >> 16) & 0xff);
		out.g = static_cast<unsigned char>((x >> 8) & 0xff);
		out.b = static_cast<unsigned char>(x & 0xff);
		out.a = 255;
		return true;
	}
	if (t != napi_object) return false;
	int r = 0, g = 0, b = 0, a = 255;
	const char *names[3] = { "r", "g", "b" };
	int *outs[3] = { &r, &g, &b };
	for (int i = 0; i < 3; ++i) {
		if (!ReadIntProp(env, v, names[i], *outs[i])) return false;
	}
	if (!ReadIntProp(env, v, "a", a)) return false;
	out.r = static_cast<unsigned char>(ClampByte(r));
	out.g = static_cast<unsigned char>(ClampByte(g));
	out.b = static_cast<unsigned char>(ClampByte(b));
	out.a = static_cast<unsigned char>(ClampByte(a));
	return true;
}

bool ParsePoint(napi_env env, napi_value v, PdfEditPoint &p)
{
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	double x = 0.0, y = 0.0;
	napi_value px = nullptr, py = nullptr;
	if (!HasProp(env, v, "x") || !GetProp(env, v, "x", px) || !GetDouble(env, px, x)) return false;
	if (!HasProp(env, v, "y") || !GetProp(env, v, "y", py) || !GetDouble(env, py, y)) return false;
	p.x = x;
	p.y = y;
	return true;
}

// 四边形：{ul:{x,y}, ur, ll, lr}，与 findText 返回的 quads 元素同构（可直接回传 AddTextMarkup）
bool ParseQuad(napi_env env, napi_value v, PdfEditQuad &q)
{
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	const char *names[4] = { "ul", "ur", "ll", "lr" };
	PdfEditPoint *pts[4] = { &q.ul, &q.ur, &q.ll, &q.lr };
	for (int i = 0; i < 4; ++i) {
		napi_value pv = nullptr;
		if (!HasProp(env, v, names[i]) || !GetProp(env, v, names[i], pv)) return false;
		if (!ParsePoint(env, pv, *pts[i])) return false;
	}
	return true;
}

napi_value MakeQuadObj(napi_env env, const PdfEditQuad &q)
{
	napi_value obj = MakeObj(env);
	const PdfEditPoint pts[4] = { q.ul, q.ur, q.ll, q.lr };
	const char *names[4] = { "ul", "ur", "ll", "lr" };
	for (int k = 0; k < 4; ++k) {
		napi_value po = MakeObj(env);
		SetDouble(env, po, "x", pts[k].x);
		SetDouble(env, po, "y", pts[k].y);
		napi_set_named_property(env, obj, names[k], po);
	}
	return obj;
}

napi_value MakeQuadsArray(napi_env env, const PdfEditQuad *quads, int count)
{
	napi_value arr = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &arr);
	for (int i = 0; i < count; ++i) {
		napi_set_element(env, arr, static_cast<uint32_t>(i), MakeQuadObj(env, quads[i]));
	}
	return arr;
}

// hits[].page = C 返回页码 + pageDelta（View API 1-based→0-based 传 -1；Edit API 本身 0-based 传 0）
napi_value MakeHitsArray(napi_env env, const PdfEditTextHit *hits, int count, int pageDelta)
{
	napi_value arr = nullptr;
	napi_create_array_with_length(env, static_cast<size_t>(count), &arr);
	for (int i = 0; i < count; ++i) {
		napi_value hitObj = MakeObj(env);
		SetInt(env, hitObj, "page", hits[i].page + pageDelta);
		napi_value quads = nullptr;
		napi_create_array_with_length(env, static_cast<size_t>(hits[i].quadCount), &quads);
		for (int q = 0; q < hits[i].quadCount; ++q) {
			napi_set_element(env, quads, static_cast<uint32_t>(q), MakeQuadObj(env, hits[i].quads[q]));
		}
		napi_set_named_property(env, hitObj, "quads", quads);
		napi_set_element(env, arr, static_cast<uint32_t>(i), hitObj);
	}
	return arr;
}

bool ParsePointArray(napi_env env, napi_value v, std::vector<PdfEditPoint> &out)
{
	out.clear();
	if (IsNullish(env, v)) return false;
	bool isArr = false;
	if (napi_is_array(env, v, &isArr) != napi_ok || !isArr) return false;
	uint32_t len = 0;
	if (napi_get_array_length(env, v, &len) != napi_ok) return false;
	out.reserve(len);
	for (uint32_t i = 0; i < len; ++i) {
		napi_value el = nullptr;
		if (napi_get_element(env, v, i, &el) != napi_ok) return false;
		PdfEditPoint p{};
		if (!ParsePoint(env, el, p)) return false;
		out.push_back(p);
	}
	return true;
}

bool ParseQuadArray(napi_env env, napi_value v, std::vector<PdfEditQuad> &out)
{
	out.clear();
	if (IsNullish(env, v)) return false;
	bool isArr = false;
	if (napi_is_array(env, v, &isArr) != napi_ok || !isArr) return false;
	uint32_t len = 0;
	if (napi_get_array_length(env, v, &len) != napi_ok) return false;
	out.reserve(len);
	for (uint32_t i = 0; i < len; ++i) {
		napi_value el = nullptr;
		if (napi_get_element(env, v, i, &el) != napi_ok) return false;
		PdfEditQuad q{};
		if (!ParseQuad(env, el, q)) return false;
		out.push_back(q);
	}
	return true;
}

// null/undefined 表示整页（空数组），合法
bool ParseRectArray(napi_env env, napi_value v, std::vector<PdfEditRect> &out)
{
	out.clear();
	if (IsNullish(env, v)) return true;
	bool isArr = false;
	if (napi_is_array(env, v, &isArr) != napi_ok || !isArr) return false;
	uint32_t len = 0;
	if (napi_get_array_length(env, v, &len) != napi_ok) return false;
	out.reserve(len);
	for (uint32_t i = 0; i < len; ++i) {
		napi_value el = nullptr;
		if (napi_get_element(env, v, i, &el) != napi_ok) return false;
		PdfEditRect r{};
		if (!ParseRect(env, el, r)) return false;
		out.push_back(r);
	}
	return true;
}

// 标注样式（PdfEditAnnotStyle）：未提供的字段保持 0 → C API 按标注类型取预设默认；
// v 为空时 hasStyle=false（C API 传 NULL）。fontPath 字符串由 fontPath 持有，调用期间有效。
bool ParseAnnotStyle(napi_env env, napi_value v, PdfEditAnnotStyle &st, std::string &fontPath, bool &hasStyle)
{
	st = PdfEditAnnotStyle{};
	st.h.structSize = static_cast<int>(sizeof(PdfEditAnnotStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.fontPath = nullptr;
	fontPath.clear();
	hasStyle = false;
	if (IsNullish(env, v)) return true;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	hasStyle = true;

	napi_value pv = nullptr;
	if (HasProp(env, v, "color")) {
		if (!GetProp(env, v, "color", pv) || !ParseColor(env, pv, st.color)) return false;
	}
	if (HasProp(env, v, "interiorColor")) {
		if (!GetProp(env, v, "interiorColor", pv) || !ParseColor(env, pv, st.interiorColor)) return false;
	}
	if (!ReadNumProp(env, v, "strokeWidthPt", st.strokeWidthPt)) return false;
	if (!ReadNumProp(env, v, "opacity", st.opacity)) return false;
	if (!ReadBoolProp(env, v, "dash", st.dash)) return false;
	if (!ReadNumProp(env, v, "fontSizePt", st.fontSizePt)) return false;
	if (!ReadIntProp(env, v, "alignment", st.alignment)) return false;
	if (!ReadNumProp(env, v, "rotationDeg", st.rotationDeg)) return false;
	if (!GetOptPropString(env, v, "fontPath", fontPath)) return false;
	if (!fontPath.empty()) st.fontPath = fontPath.c_str();
	if (!ReadBoolProp(env, v, "bold", st.bold)) return false;
	return true;
}

// 文本框样式（PdfEditTextStyle）：与 C 侧 normalizeTextStyle 的默认值保持一致，
// 否则部分对象会让 lineHeight/opacity/autoWrap/backgroundRgb 掉进 0（黑底、不换行）。
bool ParseTextStyle(napi_env env, napi_value v, PdfEditTextStyle &st, std::string &fontPath, bool &hasStyle)
{
	st = PdfEditTextStyle{};
	st.h.structSize = static_cast<int>(sizeof(PdfEditTextStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.fontPath = nullptr;
	st.fontSizePt = 12.0;
	st.color = PdfEditColor{ 0, 0, 0, 0 };
	st.bold = 0;
	st.alignment = 0;
	st.lineHeight = 1.2;
	st.opacity = 1.0;
	st.autoWrap = 1;
	st.backgroundRgb = -1;
	fontPath.clear();
	hasStyle = false;
	if (IsNullish(env, v)) return true;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;
	hasStyle = true;

	if (!GetOptPropString(env, v, "fontPath", fontPath)) return false;
	if (!fontPath.empty()) st.fontPath = fontPath.c_str();
	if (!ReadNumProp(env, v, "fontSizePt", st.fontSizePt)) return false;
	napi_value pv = nullptr;
	if (HasProp(env, v, "color")) {
		if (!GetProp(env, v, "color", pv) || !ParseColor(env, pv, st.color)) return false;
	}
	if (!ReadBoolProp(env, v, "bold", st.bold)) return false;
	if (!ReadIntProp(env, v, "alignment", st.alignment)) return false;
	if (!ReadNumProp(env, v, "lineHeight", st.lineHeight)) return false;
	if (!ReadNumProp(env, v, "opacity", st.opacity)) return false;
	if (!ReadBoolProp(env, v, "autoWrap", st.autoWrap)) return false;
	if (!ReadIntProp(env, v, "backgroundRgb", st.backgroundRgb)) return false;
	return true;
}

// 水印样式（PdfEditWatermarkStyle）：必填；0==未指定语义的字段由 C API 补默认（36 / 0.3 / 0.35），
// rotationDeg 的 0 是合法角度，未提供时填 NaN 以触发 C 侧默认 -45。
bool ParseWatermarkStyle(napi_env env, napi_value v, PdfEditWatermarkStyle &st,
						 std::string &text, std::string &imgPath)
{
	text.clear();
	imgPath.clear();
	st = PdfEditWatermarkStyle{};
	st.h.structSize = static_cast<int>(sizeof(PdfEditWatermarkStyle));
	st.h.version = PDF_EDIT_API_VERSION;
	st.text = nullptr;
	st.imgPath = nullptr;
	st.fontSizePt = 0.0;
	st.color = PdfEditColor{ 0, 0, 0, 0 };
	st.opacity = 0.0;
	st.rotationDeg = std::numeric_limits<double>::quiet_NaN();
	st.tile = 0;
	st.scale = 0.0;
	st.behindContent = 0;
	if (IsNullish(env, v)) return false;
	napi_valuetype t = napi_undefined;
	if (napi_typeof(env, v, &t) != napi_ok || t != napi_object) return false;

	if (!GetOptPropString(env, v, "text", text)) return false;
	if (!GetOptPropString(env, v, "imgPath", imgPath)) return false;
	napi_value pv = nullptr;
	if (HasProp(env, v, "color")) {
		if (!GetProp(env, v, "color", pv) || !ParseColor(env, pv, st.color)) return false;
	}
	if (!ReadNumProp(env, v, "fontSizePt", st.fontSizePt)) return false;
	if (!ReadNumProp(env, v, "opacity", st.opacity)) return false;
	if (!ReadNumProp(env, v, "rotationDeg", st.rotationDeg)) return false;
	if (!ReadBoolProp(env, v, "tile", st.tile)) return false;
	if (!ReadNumProp(env, v, "scale", st.scale)) return false;
	if (!ReadBoolProp(env, v, "behindContent", st.behindContent)) return false;
	if (!text.empty()) st.text = text.c_str();
	if (!imgPath.empty()) st.imgPath = imgPath.c_str();
	return true;
}

uint32_t AddSession(int kind, void *ptr)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	uint32_t id = g_nextId++;
	if (g_nextId == 0) g_nextId = 1;
	g_sessions[id] = SessionEntry{ kind, ptr };
	return id;
}

void *FindSession(napi_env env, napi_value v, int kind, int invalidCode)
{
	int id = 0;
	if (!GetInt(env, v, id) || id <= 0) {
		ThrowScError(env, invalidCode, "会话句柄参数非法");
		return nullptr;
	}
	std::lock_guard<std::mutex> lock(g_mutex);
	auto it = g_sessions.find(static_cast<uint32_t>(id));
	if (it == g_sessions.end() || it->second.kind != kind) {
		ThrowScError(env, PDF_EDIT_ERR_NOT_OPEN, "会话句柄无效或已关闭");
		return nullptr;
	}
	return it->second.ptr;
}

void CloseSession(napi_env env, napi_value v, int kind)
{
	int id = 0;
	if (!GetInt(env, v, id) || id <= 0) return;   // close 幂等
	void *ptr = nullptr;
	bool found = false;
	{
		std::lock_guard<std::mutex> lock(g_mutex);
		auto it = g_sessions.find(static_cast<uint32_t>(id));
		if (it != g_sessions.end() && it->second.kind == kind) {
			ptr = it->second.ptr;
			g_sessions.erase(it);
			found = true;
		}
	}
	if (!found) return;
	if (kind == 1) PdfView_Close(ptr);
	else PdfEdit_Close(ptr);
}

napi_value MakeId(napi_env env, uint32_t id)
{
	napi_value out = nullptr;
	napi_create_uint32(env, id, &out);
	return out;
}

void ThrowEditRc(napi_env env, PdfEditHandle h, int rc)
{
	if (rc == PDF_EDIT_OK) return;
	char buf[kErrBufLen] = { 0 };
	if (h) PdfEdit_LastError(h, buf, kErrBufLen);
	if (buf[0] == '\0') std::snprintf(buf, sizeof(buf), "PdfEdit 操作失败 (code=%d)", rc);
	ThrowScError(env, rc, buf);
}

void ThrowRcWithErr(napi_env env, int rc, const char *err)
{
	if (rc == PDF_EDIT_OK) return;
	if (err && *err) {
		ThrowScError(env, rc, err);
	} else {
		char buf[64];
		std::snprintf(buf, sizeof(buf), "scChatPdf 操作失败 (code=%d)", rc);
		ThrowScError(env, rc, buf);
	}
}

napi_value MakeImageFromView(napi_env env, const PdfImageView &img)
{
	const int rowBytes = img.width * 4;
	const size_t total = static_cast<size_t>(rowBytes) * static_cast<size_t>(img.height);
	std::vector<unsigned char> tight(total);
	if (img.stride == rowBytes) {
		std::memcpy(tight.data(), img.data, total);
	} else {
		for (int y = 0; y < img.height; ++y) {
			std::memcpy(tight.data() + static_cast<size_t>(y) * rowBytes,
						img.data + static_cast<size_t>(y) * img.stride,
						static_cast<size_t>(rowBytes));
		}
	}

	napi_value out = MakeObj(env);
	SetInt(env, out, "width", img.width);
	SetInt(env, out, "height", img.height);
	SetInt(env, out, "stride", rowBytes);
	SetInt(env, out, "format", 0);
	napi_value buf = nullptr;
	if (napi_create_buffer_copy(env, total, tight.data(), nullptr, &buf) == napi_ok) {
		napi_set_named_property(env, out, "data", buf);
	}
	return out;
}

// ---------------------------------------------------------------------------
// PdfView_*
// ---------------------------------------------------------------------------

napi_value OpenView(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	std::string path, password;
	int engine = 0;
	if (!GetString(env, Arg(env, argv, argc, 0), path) ||
		!GetOptString(env, Arg(env, argv, argc, 1), password) ||
		!GetOptInt(env, Arg(env, argv, argc, 2), 0, engine)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfViewHandle h = nullptr;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfView_Open(path.c_str(), password.empty() ? nullptr : password.c_str(),
								engine, &h, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	return MakeId(env, AddSession(1, h));
}

napi_value OpenViewFromMemory(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	napi_value bufv = Arg(env, argv, argc, 0);
	bool isBuf = false;
	if (napi_is_buffer(env, bufv, &isBuf) != napi_ok || !isBuf) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "data 必须是 Buffer");
		return nullptr;
	}
	void *data = nullptr;
	size_t len = 0;
	NAPI_TRY(napi_get_buffer_info(env, bufv, &data, &len));
	std::string password;
	int engine = 0;
	if (!GetOptString(env, Arg(env, argv, argc, 1), password) ||
		!GetOptInt(env, Arg(env, argv, argc, 2), 0, engine)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfViewHandle h = nullptr;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfView_OpenFromMemory(data, static_cast<int>(len),
										  password.empty() ? nullptr : password.c_str(),
										  engine, &h, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	return MakeId(env, AddSession(1, h));
}

napi_value CloseView(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	CloseSession(env, Arg(env, argv, argc, 0), 1);
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value ViewPageCount(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfViewHandle h = static_cast<PdfViewHandle>(FindSession(env, Arg(env, argv, argc, 0), 1, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	napi_value out = nullptr;
	napi_create_int32(env, PdfView_GetPageCount(h), &out);
	return out;
}

napi_value ViewPageInfo(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfViewHandle h = static_cast<PdfViewHandle>(FindSession(env, Arg(env, argv, argc, 0), 1, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), page)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page 必须是整数");
		return nullptr;
	}
	PdfViewPageInfo pi{};
	pi.h.structSize = static_cast<int>(sizeof(PdfViewPageInfo));
	pi.h.version = PDF_EDIT_API_VERSION;
	const int rc = PdfView_GetPageInfo(h, page + 1, &pi);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, nullptr);
		return nullptr;
	}
	napi_value out = MakeObj(env);
	SetInt(env, out, "rotation", pi.rotation);
	SetDouble(env, out, "widthPt", pi.widthPt);
	SetDouble(env, out, "heightPt", pi.heightPt);
	SetDouble(env, out, "cropX", pi.cropX);
	SetDouble(env, out, "cropY", pi.cropY);
	SetDouble(env, out, "cropWPt", pi.cropWPt);
	SetDouble(env, out, "cropHPt", pi.cropHPt);
	return out;
}

napi_value ViewEngineName(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfViewHandle h = static_cast<PdfViewHandle>(FindSession(env, Arg(env, argv, argc, 0), 1, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	char buf[256] = { 0 };
	PdfView_GetEngineName(h, buf, sizeof(buf));
	napi_value out = nullptr;
	napi_create_string_utf8(env, buf, NAPI_AUTO_LENGTH, &out);
	return out;
}

napi_value ViewSetEngine(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfViewHandle h = static_cast<PdfViewHandle>(FindSession(env, Arg(env, argv, argc, 0), 1, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int engine = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), engine)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "engine 必须是整数");
		return nullptr;
	}
	PdfView_SetEngine(h, engine);
	char buf[256] = { 0 };
	PdfView_GetEngineName(h, buf, sizeof(buf));
	napi_value out = nullptr;
	napi_create_string_utf8(env, buf, NAPI_AUTO_LENGTH, &out);
	return out;
}

napi_value ViewRenderPage(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfViewHandle h = static_cast<PdfViewHandle>(FindSession(env, Arg(env, argv, argc, 0), 1, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0, width = 0, height = 0, flags = 3;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!GetInt(env, Arg(env, argv, argc, 2), width) ||
		!GetInt(env, Arg(env, argv, argc, 3), height) ||
		!GetOptInt(env, Arg(env, argv, argc, 4), 3, flags)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfImageView img{};
	char err[kErrBufLen] = { 0 };
	const int rc = PdfView_RenderPage(h, page + 1, width, height, flags, &img, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	napi_value out = MakeImageFromView(env, img);
	PdfView_FreeImage(&img);
	return out;
}

napi_value ViewFindText(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfViewHandle h = static_cast<PdfViewHandle>(FindSession(env, Arg(env, argv, argc, 0), 1, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string query;
	int page = -1, caseSensitive = 0;
	if (!GetString(env, Arg(env, argv, argc, 1), query) ||
		!GetOptInt(env, Arg(env, argv, argc, 2), -1, page) ||
		!GetOptBoolInt(env, Arg(env, argv, argc, 3), 0, caseSensitive)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfEditTextHit *hits = nullptr;
	int count = 0;
	char err[kErrBufLen] = { 0 };
	const int cPage = (page < 0) ? -1 : page + 1;
	const int rc = PdfView_FindText(h, query.c_str(), cPage, caseSensitive, &hits, &count,
									err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	napi_value arr = MakeHitsArray(env, hits, count, -1);   // C 返回 1-based，这里转 0-based
	if (hits) PdfEdit_FreeHits(hits, count);
	return arr;
}

// ---------------------------------------------------------------------------
// PdfEdit_*
// ---------------------------------------------------------------------------

napi_value OpenEdit(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	std::string path, password;
	if (!GetString(env, Arg(env, argv, argc, 0), path) ||
		!GetOptString(env, Arg(env, argv, argc, 1), password)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfEditHandle h = nullptr;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_Open(path.c_str(), password.empty() ? nullptr : password.c_str(),
								&h, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	return MakeId(env, AddSession(2, h));
}

napi_value OpenEditFromMemory(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	napi_value bufv = Arg(env, argv, argc, 0);
	bool isBuf = false;
	if (napi_is_buffer(env, bufv, &isBuf) != napi_ok || !isBuf) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "data 必须是 Buffer");
		return nullptr;
	}
	void *data = nullptr;
	size_t len = 0;
	NAPI_TRY(napi_get_buffer_info(env, bufv, &data, &len));
	std::string password;
	if (!GetOptString(env, Arg(env, argv, argc, 1), password)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfEditHandle h = nullptr;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_OpenFromMemory(data, static_cast<int>(len),
										  password.empty() ? nullptr : password.c_str(),
										  &h, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	return MakeId(env, AddSession(2, h));
}

napi_value CloseEdit(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	CloseSession(env, Arg(env, argv, argc, 0), 2);
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditPageCount(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	napi_value out = nullptr;
	napi_create_int32(env, PdfEdit_GetPageCount(h), &out);
	return out;
}

napi_value EditPageInfo(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), page)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page 必须是整数");
		return nullptr;
	}
	PdfEditPageInfo pi{};
	pi.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
	pi.h.version = PDF_EDIT_API_VERSION;
	const int rc = PdfEdit_GetPageInfo(h, page, &pi);
	if (rc != PDF_EDIT_OK) {
		ThrowEditRc(env, h, rc);
		return nullptr;
	}
	napi_value out = MakeObj(env);
	SetInt(env, out, "rotation", pi.rotation);
	SetDouble(env, out, "widthPt", pi.widthPt);
	SetDouble(env, out, "heightPt", pi.heightPt);
	SetDouble(env, out, "cropX", pi.cropX);
	SetDouble(env, out, "cropY", pi.cropY);
	SetDouble(env, out, "cropWPt", pi.cropWPt);
	SetDouble(env, out, "cropHPt", pi.cropHPt);
	SetDouble(env, out, "mediaX", pi.mediaX);
	SetDouble(env, out, "mediaY", pi.mediaY);
	SetDouble(env, out, "mediaWPt", pi.mediaWPt);
	SetDouble(env, out, "mediaHPt", pi.mediaHPt);
	return out;
}

napi_value EditIsModified(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	napi_value out = nullptr;
	napi_get_boolean(env, PdfEdit_IsModified(h) != 0, &out);
	return out;
}

napi_value EditCanUndo(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	napi_value out = nullptr;
	napi_get_boolean(env, PdfEdit_CanUndo(h) != 0, &out);
	return out;
}

napi_value EditCanRedo(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	napi_value out = nullptr;
	napi_get_boolean(env, PdfEdit_CanRedo(h) != 0, &out);
	return out;
}

napi_value EditUndo(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	const int rc = PdfEdit_Undo(h);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditRedo(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	const int rc = PdfEdit_Redo(h);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditSetHistoryLimit(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int maxSteps = 0, maxBytes = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), maxSteps) ||
		!GetOptInt(env, Arg(env, argv, argc, 2), 0, maxBytes)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	const int rc = PdfEdit_SetHistoryLimit(h, maxSteps, maxBytes);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditBeginBatch(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string name;
	if (!GetOptString(env, Arg(env, argv, argc, 1), name)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "name 必须是字符串");
		return nullptr;
	}
	const int rc = PdfEdit_BeginBatch(h, name.empty() ? nullptr : name.c_str());
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditEndBatch(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	const int rc = PdfEdit_EndBatch(h);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditCancelBatch(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	const int rc = PdfEdit_CancelBatch(h);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditDeletePages(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::vector<int> pages;
	if (!GetIntArray(env, Arg(env, argv, argc, 1), pages, false)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "pages 必须是整数数组");
		return nullptr;
	}
	const int rc = PdfEdit_DeletePages(h, pages.empty() ? nullptr : pages.data(),
									   static_cast<int>(pages.size()));
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditMovePage(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int from = 0, to = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), from) || !GetInt(env, Arg(env, argv, argc, 2), to)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "from/to 必须是整数");
		return nullptr;
	}
	const int rc = PdfEdit_MovePage(h, from, to);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditRotatePage(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0, degrees = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!GetInt(env, Arg(env, argv, argc, 2), degrees)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/degrees 必须是整数");
		return nullptr;
	}
	const int rc = PdfEdit_SetPageRotation(h, page, degrees);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditInsertBlankPage(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int at = 0;
	double w = 0.0, hgt = 0.0;
	if (!GetInt(env, Arg(env, argv, argc, 1), at) ||
		!GetDouble(env, Arg(env, argv, argc, 2), w) ||
		!GetDouble(env, Arg(env, argv, argc, 3), hgt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	const int rc = PdfEdit_InsertBlankPage(h, at, w, hgt);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditInsertPdf(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int at = 0;
	std::string srcPath, srcPwd;
	std::vector<int> pages;
	if (!GetInt(env, Arg(env, argv, argc, 1), at) ||
		!GetString(env, Arg(env, argv, argc, 2), srcPath) ||
		!GetOptString(env, Arg(env, argv, argc, 3), srcPwd) ||
		!GetIntArray(env, Arg(env, argv, argc, 4), pages, true)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_InsertPdf(h, at, srcPath.c_str(),
									 srcPwd.empty() ? nullptr : srcPwd.c_str(),
									 pages.empty() ? nullptr : pages.data(),
									 static_cast<int>(pages.size()), err, kErrBufLen);
	if (rc != PDF_EDIT_OK) { ThrowRcWithErr(env, rc, err); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditExtractPages(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::vector<int> pages;
	std::string outPath;
	if (!GetIntArray(env, Arg(env, argv, argc, 1), pages, false) ||
		!GetString(env, Arg(env, argv, argc, 2), outPath)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfEditSaveOptions so{};
	std::string userPw, ownerPw;
	bool hasOpt = false;
	napi_value optv = Arg(env, argv, argc, 3);
	if (!ParseSaveOptions(env, optv, so, userPw, ownerPw, hasOpt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "保存选项类型错误");
		return nullptr;
	}
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_ExtractPages(h, pages.empty() ? nullptr : pages.data(),
										static_cast<int>(pages.size()), outPath.c_str(),
										hasOpt ? &so : nullptr, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) { ThrowRcWithErr(env, rc, err); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditSetCropBox(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), page)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page 必须是整数");
		return nullptr;
	}
	napi_value rv = Arg(env, argv, argc, 2);
	PdfEditRect rect{};
	const bool hasRect = !IsNullish(env, rv);
	if (hasRect && !ParseRect(env, rv, rect)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "rect 必须是 {x,y,w,h}");
		return nullptr;
	}
	const int rc = PdfEdit_SetCropBox(h, page, hasRect ? &rect : nullptr);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditSetMetadata(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string key, value;
	if (!GetString(env, Arg(env, argv, argc, 1), key) ||
		!GetString(env, Arg(env, argv, argc, 2), value)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "key/value 必须是字符串");
		return nullptr;
	}
	const int rc = PdfEdit_SetMetadata(h, key.c_str(), value.c_str());
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditSave(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string outPath;
	if (!GetString(env, Arg(env, argv, argc, 1), outPath)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "outPath 必须是字符串");
		return nullptr;
	}
	PdfEditSaveOptions so{};
	std::string userPw, ownerPw;
	bool hasOpt = false;
	if (!ParseSaveOptions(env, Arg(env, argv, argc, 2), so, userPw, ownerPw, hasOpt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "保存选项类型错误");
		return nullptr;
	}
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_Save(h, outPath.c_str(), hasOpt ? &so : nullptr, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) { ThrowRcWithErr(env, rc, err); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditExportBuffer(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	PdfEditSaveOptions so{};
	std::string userPw, ownerPw;
	bool hasOpt = false;
	if (!ParseSaveOptions(env, Arg(env, argv, argc, 1), so, userPw, ownerPw, hasOpt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "保存选项类型错误");
		return nullptr;
	}
	void *data = nullptr;
	int len = 0;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_ExportBuffer(h, hasOpt ? &so : nullptr, &data, &len, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) { ThrowRcWithErr(env, rc, err); return nullptr; }
	napi_value buf = nullptr;
	const napi_status st = napi_create_buffer_copy(env, static_cast<size_t>(len), data, nullptr, &buf);
	PdfEdit_FreeBuffer(data);
	if (st != napi_ok) {
		ThrowScError(env, PDF_EDIT_ERR_OOM, "创建 Buffer 失败");
		return nullptr;
	}
	return buf;
}

napi_value EditRenderPage(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0, width = 0, height = 0, flags = 3;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!GetInt(env, Arg(env, argv, argc, 2), width) ||
		!GetInt(env, Arg(env, argv, argc, 3), height) ||
		!GetOptInt(env, Arg(env, argv, argc, 4), 3, flags)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfImageView img{};
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_RenderPage(h, page, width, height, flags, &img, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	napi_value out = MakeImageFromView(env, img);
	PdfView_FreeImage(&img);
	return out;
}

napi_value EditListFormFields(napi_env env, napi_callback_info info)
{
	size_t argc = 1;
	napi_value argv[1] = { nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	PdfEditFormFieldInfo *fields = nullptr;
	int count = 0;
	const int rc = PdfEdit_ListFormFields(h, &fields, &count);
	if (rc != PDF_EDIT_OK) {
		ThrowEditRc(env, h, rc);
		return nullptr;
	}
	napi_value arr = nullptr;
	if (!Check(env, napi_create_array_with_length(env, static_cast<size_t>(count), &arr),
			   "napi_create_array_with_length")) {
		PdfEdit_FreeFormFields(fields, count);
		return nullptr;
	}
	for (int i = 0; i < count; ++i) {
		const PdfEditFormFieldInfo &f = fields[i];
		napi_value obj = MakeObj(env);
		SetInt(env, obj, "page", f.page);
		SetInt(env, obj, "type", f.type);
		SetInt(env, obj, "readOnly", f.readOnly);
		SetStr(env, obj, "name", f.name ? f.name : "");
		SetStr(env, obj, "value", f.value ? f.value : "");
		napi_value rect = MakeObj(env);
		SetDouble(env, rect, "x", f.rect.x);
		SetDouble(env, rect, "y", f.rect.y);
		SetDouble(env, rect, "w", f.rect.w);
		SetDouble(env, rect, "h", f.rect.h);
		napi_set_named_property(env, obj, "rect", rect);
		napi_set_element(env, arr, static_cast<uint32_t>(i), obj);
	}
	PdfEdit_FreeFormFields(fields, count);
	return arr;
}

napi_value EditSetFormFieldValue(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string name, value;
	if (!GetString(env, Arg(env, argv, argc, 1), name) ||
		!GetOptString(env, Arg(env, argv, argc, 2), value)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "字段名/值必须是字符串");
		return nullptr;
	}
	const int rc = PdfEdit_SetFormFieldValue(h, name.c_str(), value.c_str());
	if (rc != PDF_EDIT_OK) {
		ThrowEditRc(env, h, rc);
		return nullptr;
	}
	napi_value undef = nullptr;
	napi_get_undefined(env, &undef);
	return undef;
}

napi_value EditFlattenForm(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int flags = 0;
	if (!GetOptInt(env, Arg(env, argv, argc, 1), 0, flags)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "flags 必须是整数");
		return nullptr;
	}
	const int rc = PdfEdit_FlattenForm(h, flags);
	if (rc != PDF_EDIT_OK) {
		ThrowEditRc(env, h, rc);
		return nullptr;
	}
	napi_value undef = nullptr;
	napi_get_undefined(env, &undef);
	return undef;
}

// ---------------------------------------------------------------------------
// M4：查找 / 文本几何 / 标注
// ---------------------------------------------------------------------------

// editFindText(id, query, page = -1, caseSensitive = false)
// page=-1 搜全部页，否则 0-based；返回 [{ page(0-based), quads }]，quads 可直接回传 editAddTextMarkup
napi_value EditFindText(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string query;
	int page = -1, caseSensitive = 0;
	if (!GetString(env, Arg(env, argv, argc, 1), query) ||
		!GetOptInt(env, Arg(env, argv, argc, 2), -1, page) ||
		!GetOptBoolInt(env, Arg(env, argv, argc, 3), 0, caseSensitive)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	PdfEditTextHit *hits = nullptr;
	int count = 0;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_FindText(h, query.c_str(), page, caseSensitive, &hits, &count, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	napi_value arr = MakeHitsArray(env, hits, count, 0);   // Edit API 页码本身 0-based
	if (hits) PdfEdit_FreeHits(hits, count);
	return arr;
}

// viewGetTextQuadsInRects(id, page, rects = null) / editGetTextQuadsInRects(id, page, rects = null)
// page 统一 0-based；rects 为 [{x,y,w,h}]，null/空数组 = 整页；返回 Quad[]
napi_value ViewGetTextQuadsInRects(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfViewHandle h = static_cast<PdfViewHandle>(FindSession(env, Arg(env, argv, argc, 0), 1, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	std::vector<PdfEditRect> rects;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseRectArray(env, Arg(env, argv, argc, 2), rects)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/rects 参数错误");
		return nullptr;
	}
	PdfEditQuad *quads = nullptr;
	int count = 0;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfView_GetTextQuadsInRects(h, page + 1,
											   rects.empty() ? nullptr : rects.data(),
											   static_cast<int>(rects.size()),
											   &quads, &count, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	napi_value arr = MakeQuadsArray(env, quads, count);
	if (quads) PdfEdit_FreeQuads(quads);
	return arr;
}

napi_value EditGetTextQuadsInRects(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	std::vector<PdfEditRect> rects;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseRectArray(env, Arg(env, argv, argc, 2), rects)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/rects 参数错误");
		return nullptr;
	}
	PdfEditQuad *quads = nullptr;
	int count = 0;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_GetTextQuadsInRects(h, page,
											   rects.empty() ? nullptr : rects.data(),
											   static_cast<int>(rects.size()),
											   &quads, &count, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	napi_value arr = MakeQuadsArray(env, quads, count);
	if (quads) PdfEdit_FreeQuads(quads);
	return arr;
}

// editGetTextInRect(id, page, rect = null) -> string
// page 0-based；rect=null 整页；返回该区域原文（多行以 \n 连接），用于双击就地编辑预填
napi_value EditGetTextInRect(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), page)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page 参数错误");
		return nullptr;
	}
	PdfEditRect rectVal{};
	napi_value rv = Arg(env, argv, argc, 2);
	const bool hasRect = !IsNullish(env, rv);
	if (hasRect && !ParseRect(env, rv, rectVal)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "rect 必须是 {x,y,w,h}");
		return nullptr;
	}
	char err[kErrBufLen] = { 0 };
	int need = 0;
	int rc = PdfEdit_GetTextInRect(h, page, hasRect ? &rectVal : nullptr,
								   nullptr, 0, &need, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	std::string text;
	if (need > 0) {
		text.assign(static_cast<size_t>(need) + 1, '\0');
		int written = 0;
		rc = PdfEdit_GetTextInRect(h, page, hasRect ? &rectVal : nullptr,
								   &text[0], need + 1, &written, err, kErrBufLen);
		if (rc != PDF_EDIT_OK) {
			ThrowRcWithErr(env, rc, err);
			return nullptr;
		}
		text.resize(static_cast<size_t>(written));
	}
	napi_value out = nullptr;
	NAPI_TRY(napi_create_string_utf8(env, text.c_str(), text.size(), &out));
	return out;
}

// editGetTextMetricsInRect(id, page, rect = null) -> { fontSizePt, lineHeightPt, lineCount, charCount }
// 就地改字用：fontSizePt 为命中字符的真实字号（不要用字框高度 x0.8 估算）
napi_value EditGetTextMetricsInRect(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), page)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page 参数错误");
		return nullptr;
	}
	PdfEditRect rectVal{};
	napi_value rv = Arg(env, argv, argc, 2);
	const bool hasRect = !IsNullish(env, rv);
	if (hasRect && !ParseRect(env, rv, rectVal)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "rect 必须是 {x,y,w,h}");
		return nullptr;
	}
	PdfEditTextMetrics m{};
	m.h.structSize = static_cast<int>(sizeof(PdfEditTextMetrics));
	m.h.version = PDF_EDIT_API_VERSION;
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_GetTextMetricsInRect(h, page, hasRect ? &rectVal : nullptr, &m, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	napi_value out = MakeObj(env);
	SetDouble(env, out, "fontSizePt", m.fontSizePt);
	SetDouble(env, out, "lineHeightPt", m.lineHeightPt);
	SetInt(env, out, "lineCount", m.lineCount);
	SetInt(env, out, "charCount", m.charCount);
	SetInt(env, out, "colorRgb", m.colorRgb);
	return out;
}

// editCommitInlineText(id, page, rect, text) -> undefined
// 就地改字单点入口：透明删除 rect 内文字行 → 原位按原字号/原字色/原行宽度重写（空文本=删除）
napi_value EditCommitInlineText(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	PdfEditRect rectVal{};
	std::string text;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseRect(env, Arg(env, argv, argc, 2), rectVal) ||
		!GetString(env, Arg(env, argv, argc, 3), text)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/rect/text 参数错误");
		return nullptr;
	}
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_CommitInlineText(h, page, &rectVal, text.c_str(), err, kErrBufLen);
	if (rc != PDF_EDIT_OK) {
		ThrowRcWithErr(env, rc, err);
		return nullptr;
	}
	return Undefined(env);
}

// editAddTextMarkup(id, page, quads, kind, style = null)// kind: 0 高亮 1 下划线 2 删除线 3 波浪线
napi_value EditAddTextMarkup(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0, kind = 0;
	std::vector<PdfEditQuad> quads;
	PdfEditAnnotStyle st;
	std::string fontPath;
	bool hasStyle = false;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseQuadArray(env, Arg(env, argv, argc, 2), quads) ||
		!GetInt(env, Arg(env, argv, argc, 3), kind) ||
		!ParseAnnotStyle(env, Arg(env, argv, argc, 4), st, fontPath, hasStyle)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/quads/kind/style 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddTextMarkup(h, page, quads.empty() ? nullptr : quads.data(),
										 static_cast<int>(quads.size()), kind,
										 hasStyle ? &st : nullptr);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editAddTextAnnot(id, page, {x,y}, text, style = null)
napi_value EditAddTextAnnot(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	PdfEditPoint at{};
	std::string text;
	PdfEditAnnotStyle st;
	std::string fontPath;
	bool hasStyle = false;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParsePoint(env, Arg(env, argv, argc, 2), at) ||
		!GetString(env, Arg(env, argv, argc, 3), text) ||
		!ParseAnnotStyle(env, Arg(env, argv, argc, 4), st, fontPath, hasStyle)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/at/text/style 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddTextAnnot(h, page, at, text.c_str(), hasStyle ? &st : nullptr);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editAddFreeText(id, page, {x,y,w,h}, text, style = null)
napi_value EditAddFreeText(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	PdfEditRect rect{};
	std::string text;
	PdfEditAnnotStyle st;
	std::string fontPath;
	bool hasStyle = false;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseRect(env, Arg(env, argv, argc, 2), rect) ||
		!GetString(env, Arg(env, argv, argc, 3), text) ||
		!ParseAnnotStyle(env, Arg(env, argv, argc, 4), st, fontPath, hasStyle)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/rect/text/style 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddFreeText(h, page, rect, text.c_str(), hasStyle ? &st : nullptr);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editAddInk(id, page, points, strokeStarts = null, style = null)
// points: [{x,y}...]（扁平化）；strokeStarts: 每段起点下标，null/空 = 单笔画
napi_value EditAddInk(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	std::vector<PdfEditPoint> pts;
	std::vector<int> starts;
	PdfEditAnnotStyle st;
	std::string fontPath;
	bool hasStyle = false;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParsePointArray(env, Arg(env, argv, argc, 2), pts) ||
		!GetIntArray(env, Arg(env, argv, argc, 3), starts, true) ||
		!ParseAnnotStyle(env, Arg(env, argv, argc, 4), st, fontPath, hasStyle)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/points/strokeStarts/style 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddInk(h, page, pts.empty() ? nullptr : pts.data(),
								  static_cast<int>(pts.size()),
								  starts.empty() ? nullptr : starts.data(),
								  static_cast<int>(starts.size()),
								  hasStyle ? &st : nullptr);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editAddShape(id, page, shape, rect, style = null)
// shape: 0 线 1 箭头 2 矩形 3 椭圆
napi_value EditAddShape(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0, shape = 0;
	PdfEditRect rect{};
	PdfEditAnnotStyle st;
	std::string fontPath;
	bool hasStyle = false;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!GetInt(env, Arg(env, argv, argc, 2), shape) ||
		!ParseRect(env, Arg(env, argv, argc, 3), rect) ||
		!ParseAnnotStyle(env, Arg(env, argv, argc, 4), st, fontPath, hasStyle)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/shape/rect/style 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddShape(h, page, shape, rect, hasStyle ? &st : nullptr);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editListAnnotations(id, page = -1) -> [{ page(0-based), annotType, rect:{x,y,w,h}, content }]
napi_value EditListAnnotations(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = -1;
	if (!GetOptInt(env, Arg(env, argv, argc, 1), -1, page)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page 必须是整数");
		return nullptr;
	}
	PdfEditAnnotInfo *list = nullptr;
	int count = 0;
	const int rc = PdfEdit_ListAnnotations(h, page, &list, &count);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value arr = nullptr;
	if (!Check(env, napi_create_array_with_length(env, static_cast<size_t>(count), &arr),
			   "napi_create_array_with_length")) {
		if (list) PdfEdit_FreeAnnotations(list, count);
		return nullptr;
	}
	for (int i = 0; i < count; ++i) {
		const PdfEditAnnotInfo &a = list[i];
		napi_value obj = MakeObj(env);
		SetInt(env, obj, "page", a.page);
		SetInt(env, obj, "annotType", a.annotType);
		SetStr(env, obj, "content", a.content ? a.content : "");
		napi_value rect = MakeObj(env);
		SetDouble(env, rect, "x", a.rect.x);
		SetDouble(env, rect, "y", a.rect.y);
		SetDouble(env, rect, "w", a.rect.w);
		SetDouble(env, rect, "h", a.rect.h);
		napi_set_named_property(env, obj, "rect", rect);
		napi_set_element(env, arr, static_cast<uint32_t>(i), obj);
	}
	if (list) PdfEdit_FreeAnnotations(list, count);
	return arr;
}

// editDeleteAnnotation(id, page, annotIndex)（annotIndex = editListAnnotations(id, page) 的下标）
napi_value EditDeleteAnnotation(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0, annotIndex = 0;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!GetInt(env, Arg(env, argv, argc, 2), annotIndex)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/annotIndex 必须是整数");
		return nullptr;
	}
	const int rc = PdfEdit_DeleteAnnotation(h, page, annotIndex);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// ---------------------------------------------------------------------------
// M5：文本框 / 图片 / 水印 / 展平 / 字体解析
// ---------------------------------------------------------------------------

// editAddTextBox(id, page, rect, text, style = null)
// style.fontPath 支持 ""（内置中文字体）、"@document"、"@name:<字体名>"、"@resolved:<n>"、字体文件路径
napi_value EditAddTextBox(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	PdfEditRect rect{};
	std::string text;
	PdfEditTextStyle st;
	std::string fontPath;
	bool hasStyle = false;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseRect(env, Arg(env, argv, argc, 2), rect) ||
		!GetString(env, Arg(env, argv, argc, 3), text) ||
		!ParseTextStyle(env, Arg(env, argv, argc, 4), st, fontPath, hasStyle)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/rect/text/style 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddTextBox(h, page, rect, text.c_str(), hasStyle ? &st : nullptr);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editAddImage(id, page, rect, imgPath, opacity = 1, keepAspect = true)
// opacity <= 0 由 C API 回退默认 1.0
napi_value EditAddImage(napi_env env, napi_callback_info info)
{
	size_t argc = 6;
	napi_value argv[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	PdfEditRect rect{};
	std::string imgPath;
	double opacity = 1.0;
	int keepAspect = 1;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseRect(env, Arg(env, argv, argc, 2), rect) ||
		!GetString(env, Arg(env, argv, argc, 3), imgPath) ||
		!GetOptDouble(env, Arg(env, argv, argc, 4), 1.0, opacity) ||
		!GetOptBoolInt(env, Arg(env, argv, argc, 5), 1, keepAspect)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "page/rect/imgPath/opacity/keepAspect 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddImage(h, page, rect, imgPath.c_str(), opacity, keepAspect);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editAddWatermark(id, style, pages = null)
// style: { text | imgPath, fontSizePt?, color?, opacity?, rotationDeg?, tile?, scale?, behindContent? }
// pages: 0-based 页数组，null/空 = 全部页
napi_value EditAddWatermark(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	PdfEditWatermarkStyle st;
	std::string text, imgPath;
	std::vector<int> pages;
	if (!ParseWatermarkStyle(env, Arg(env, argv, argc, 1), st, text, imgPath) ||
		!GetIntArray(env, Arg(env, argv, argc, 2), pages, true)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "水印样式/页码参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_AddWatermark(h, &st, pages.empty() ? nullptr : pages.data(),
										static_cast<int>(pages.size()));
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editFlattenAnnotations(id, pages = null, flags = 0)
// pages 0-based，null/空 = 全部页；含 Widget 的页与 flags != 0 返回 INVALID_ARG（POC 限制）
napi_value EditFlattenAnnotations(napi_env env, napi_callback_info info)
{
	size_t argc = 3;
	napi_value argv[3] = { nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::vector<int> pages;
	int flags = 0;
	if (!GetIntArray(env, Arg(env, argv, argc, 1), pages, true) ||
		!GetOptInt(env, Arg(env, argv, argc, 2), 0, flags)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "pages/flags 参数错误");
		return nullptr;
	}
	const int rc = PdfEdit_FlattenAnnotations(h, pages.empty() ? nullptr : pages.data(),
											  static_cast<int>(pages.size()), flags);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	return Undefined(env);
}

// editResolveTextFont(id, page, rect = null, fontRequest = null, text = '')
// 返回 { status, coversAll, embedded, missingGlyphCount, matchScore, fontName, token, message }
// status: 0 复用嵌入 1 部分可用 2 外部同名 3 近似替换 4 自定义字体文件 5 内置字体
napi_value EditResolveTextFont(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	PdfEditRect rect{};
	bool hasRect = false;
	std::string fontRequest, text;
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!GetOptString(env, Arg(env, argv, argc, 3), fontRequest) ||
		!GetOptString(env, Arg(env, argv, argc, 4), text)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	napi_value rv = Arg(env, argv, argc, 2);
	if (!IsNullish(env, rv)) {
		if (!ParseRect(env, rv, rect)) {
			ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "rect 必须是 {x,y,w,h}");
			return nullptr;
		}
		hasRect = true;
	}
	PdfEditFontMatchInfo m{};
	m.h.structSize = static_cast<int>(sizeof(PdfEditFontMatchInfo));
	m.h.version = PDF_EDIT_API_VERSION;
	const int rc = PdfEdit_ResolveTextFont(h, page, hasRect ? &rect : nullptr,
										   fontRequest.empty() ? nullptr : fontRequest.c_str(),
										   text.c_str(), &m);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value out = MakeObj(env);
	SetInt(env, out, "status", m.status);
	SetBool(env, out, "coversAll", m.coversAll != 0);
	SetBool(env, out, "embedded", m.embedded != 0);
	SetInt(env, out, "missingGlyphCount", m.missingGlyphCount);
	SetDouble(env, out, "matchScore", m.matchScore);
	SetStr(env, out, "fontName", std::string(m.fontName));
	SetStr(env, out, "token", std::string(m.token));
	SetStr(env, out, "message", std::string(m.message));
	return out;
}

// ---------------------------------------------------------------------------
// M7：脱敏 / 改字 / 优化 / 密码
// ---------------------------------------------------------------------------

napi_value EditRedactRects(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	std::vector<PdfEditRect> rects;
	PdfEditRedactOptions opt{};
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseRectArray(env, Arg(env, argv, argc, 2), rects) ||
		!ParseRedactOptions(env, Arg(env, argv, argc, 3), opt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	const int rc = PdfEdit_RedactRects(h, page, rects.empty() ? nullptr : rects.data(),
									   static_cast<int>(rects.size()), &opt);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditRedactQuads(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = 0;
	std::vector<PdfEditQuad> quads;
	PdfEditRedactOptions opt{};
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!ParseQuadArray(env, Arg(env, argv, argc, 2), quads) ||
		!ParseRedactOptions(env, Arg(env, argv, argc, 3), opt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	const int rc = PdfEdit_RedactQuads(h, page, quads.empty() ? nullptr : quads.data(),
									   static_cast<int>(quads.size()), &opt);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditRedactSearchText(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string query;
	int page = -1;
	PdfEditRedactOptions opt{};
	if (!GetString(env, Arg(env, argv, argc, 1), query) ||
		!GetOptInt(env, Arg(env, argv, argc, 2), -1, page) ||
		!ParseRedactOptions(env, Arg(env, argv, argc, 3), opt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	const int rc = PdfEdit_RedactSearchText(h, query.c_str(), page, &opt);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditReplaceText(napi_env env, napi_callback_info info)
{
	size_t argc = 5;
	napi_value argv[5] = { nullptr, nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	int page = -1;
	std::string oldText, newText, fontPath;
	PdfEditTextStyle st{};
	if (!GetInt(env, Arg(env, argv, argc, 1), page) ||
		!GetString(env, Arg(env, argv, argc, 2), oldText) ||
		!GetOptString(env, Arg(env, argv, argc, 3), newText) ||
		!ParseTextStyle(env, Arg(env, argv, argc, 4), st, fontPath)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	const int rc = PdfEdit_ReplaceText(h, oldText.c_str(), newText.c_str(), page, &st);
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditOptimize(napi_env env, napi_callback_info info)
{
	size_t argc = 2;
	napi_value argv[2] = { nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	PdfEditOptimizeOptions opt{};
	if (!ParseOptimizeOptions(env, Arg(env, argv, argc, 1), opt)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "参数类型错误");
		return nullptr;
	}
	char err[kErrBufLen] = { 0 };
	const int rc = PdfEdit_Optimize(h, &opt, err, kErrBufLen);
	if (rc != PDF_EDIT_OK) { ThrowRcWithErr(env, rc, err); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value EditSetPasswords(napi_env env, napi_callback_info info)
{
	size_t argc = 4;
	napi_value argv[4] = { nullptr, nullptr, nullptr, nullptr };
	NAPI_TRY(napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr));
	PdfEditHandle h = static_cast<PdfEditHandle>(FindSession(env, Arg(env, argv, argc, 0), 2, PDF_EDIT_ERR_INVALID_ARG));
	if (!h) return nullptr;
	std::string userPw, ownerPw;
	uint32_t perms = PDF_EDIT_PERM_DEFAULT;
	if (!GetOptString(env, Arg(env, argv, argc, 1), userPw) ||
		!GetOptString(env, Arg(env, argv, argc, 2), ownerPw)) {
		ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "密码参数必须是字符串");
		return nullptr;
	}
	napi_value pv = Arg(env, argv, argc, 3);
	if (!IsNullish(env, pv)) {
		napi_valuetype pt = napi_undefined;
		if (napi_typeof(env, pv, &pt) != napi_ok || pt != napi_number ||
			napi_get_value_uint32(env, pv, &perms) != napi_ok) {
			ThrowScError(env, PDF_EDIT_ERR_INVALID_ARG, "permissions 必须是 uint32");
			return nullptr;
		}
	}
	const int rc = PdfEdit_SetPasswords(h, userPw.c_str(), ownerPw.c_str(), static_cast<unsigned int>(perms));
	if (rc != PDF_EDIT_OK) { ThrowEditRc(env, h, rc); return nullptr; }
	napi_value u = nullptr;
	napi_get_undefined(env, &u);
	return u;
}

napi_value Init(napi_env env, napi_value exports)
{
	const napi_property_descriptor desc[] = {
		{ "openView", nullptr, OpenView, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "openViewFromMemory", nullptr, OpenViewFromMemory, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "closeView", nullptr, CloseView, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "viewPageCount", nullptr, ViewPageCount, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "viewPageInfo", nullptr, ViewPageInfo, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "viewEngineName", nullptr, ViewEngineName, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "viewSetEngine", nullptr, ViewSetEngine, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "viewRenderPage", nullptr, ViewRenderPage, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "viewFindText", nullptr, ViewFindText, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "viewGetTextQuadsInRects", nullptr, ViewGetTextQuadsInRects, nullptr, nullptr, nullptr, napi_default, nullptr },

		{ "openEdit", nullptr, OpenEdit, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "openEditFromMemory", nullptr, OpenEditFromMemory, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "closeEdit", nullptr, CloseEdit, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editPageCount", nullptr, EditPageCount, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editPageInfo", nullptr, EditPageInfo, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editIsModified", nullptr, EditIsModified, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editCanUndo", nullptr, EditCanUndo, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editCanRedo", nullptr, EditCanRedo, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editUndo", nullptr, EditUndo, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editRedo", nullptr, EditRedo, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editSetHistoryLimit", nullptr, EditSetHistoryLimit, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editBeginBatch", nullptr, EditBeginBatch, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editEndBatch", nullptr, EditEndBatch, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editCancelBatch", nullptr, EditCancelBatch, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editDeletePages", nullptr, EditDeletePages, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editMovePage", nullptr, EditMovePage, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editRotatePage", nullptr, EditRotatePage, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editInsertBlankPage", nullptr, EditInsertBlankPage, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editInsertPdf", nullptr, EditInsertPdf, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editExtractPages", nullptr, EditExtractPages, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editSetCropBox", nullptr, EditSetCropBox, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editSetMetadata", nullptr, EditSetMetadata, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editSave", nullptr, EditSave, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editExportBuffer", nullptr, EditExportBuffer, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editRenderPage", nullptr, EditRenderPage, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editListFormFields", nullptr, EditListFormFields, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editSetFormFieldValue", nullptr, EditSetFormFieldValue, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editFlattenForm", nullptr, EditFlattenForm, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editRedactRects", nullptr, EditRedactRects, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editRedactQuads", nullptr, EditRedactQuads, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editRedactSearchText", nullptr, EditRedactSearchText, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editReplaceText", nullptr, EditReplaceText, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editOptimize", nullptr, EditOptimize, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editSetPasswords", nullptr, EditSetPasswords, nullptr, nullptr, nullptr, napi_default, nullptr },

		{ "editFindText", nullptr, EditFindText, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editGetTextQuadsInRects", nullptr, EditGetTextQuadsInRects, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editGetTextInRect", nullptr, EditGetTextInRect, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editGetTextMetricsInRect", nullptr, EditGetTextMetricsInRect, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editCommitInlineText", nullptr, EditCommitInlineText, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddTextMarkup", nullptr, EditAddTextMarkup, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddTextAnnot", nullptr, EditAddTextAnnot, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddFreeText", nullptr, EditAddFreeText, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddInk", nullptr, EditAddInk, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddShape", nullptr, EditAddShape, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editListAnnotations", nullptr, EditListAnnotations, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editDeleteAnnotation", nullptr, EditDeleteAnnotation, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddTextBox", nullptr, EditAddTextBox, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddImage", nullptr, EditAddImage, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editAddWatermark", nullptr, EditAddWatermark, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editFlattenAnnotations", nullptr, EditFlattenAnnotations, nullptr, nullptr, nullptr, napi_default, nullptr },
		{ "editResolveTextFont", nullptr, EditResolveTextFont, nullptr, nullptr, nullptr, napi_default, nullptr },
	};
	for (const auto &d : desc) {
		napi_define_properties(env, exports, 1, &d);
	}
	return exports;
}

} // namespace

NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
