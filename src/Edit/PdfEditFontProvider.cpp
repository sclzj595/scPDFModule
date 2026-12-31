#include "PdfEditFontProvider.h"
#include "PdfEditGeometry.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace scpdf {

// 字体对象检查缓存：同一字体对象只扫描一次 ToUnicode→CID 反查表（最多 65536 个 CID），
// 后续解析只按本次文字查表统计缺字数，避免多页/多次 ResolveTextFont 重复全表扫描。
struct CachedEmbeddedInspect {
	bool isEmbedded = false;
	bool identityH = false;
	bool usable = false;
	std::string baseFont;
	std::unordered_map<unsigned int, int> rev;
};

struct PdfEditFontCache {
	pdf_document *doc = nullptr;
	std::unordered_map<pdf_obj *, CachedEmbeddedInspect> embedded;
	std::unordered_map<std::string, std::string> systemLookup;   // 请求名 -> 命中路径（空串表示未找到）
};

namespace {

std::string lowerAscii(std::string s)
{
	for (char &ch : s) {
		if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
	}
	return s;
}

std::string trimAscii(const std::string &s)
{
	size_t b = 0;
	size_t e = s.size();
	while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
	while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
	return s.substr(b, e - b);
}

bool iequals(const std::string &a, const std::string &b)
{
	return lowerAscii(a) == lowerAscii(b);
}

bool startsWith(const std::string &s, const std::string &prefix)
{
	return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

std::string stripSubsetPrefix(std::string name)
{
	// PDF 嵌入字体 BaseFont 形如 "ABCDEF+SimSun"
	if (name.size() > 7 && name[6] == '+') {
		bool upper = true;
		for (int i = 0; i < 6; ++i) {
			const unsigned char c = static_cast<unsigned char>(name[i]);
			if (c < 'A' || c > 'Z') { upper = false; break; }
		}
		if (upper) name = name.substr(7);
	}
	return name;
}

std::string cleanFontName(const std::string &raw)
{
	std::string s = stripSubsetPrefix(raw);
	// 去掉逗号后的样式描述（Type0 BaseFont 偶尔带）
	const size_t comma = s.find(',');
	if (comma != std::string::npos) s = s.substr(0, comma);
	return trimAscii(s);
}

std::string normKey(const std::string &s)
{
	std::string out;
	for (unsigned char ch : lowerAscii(s)) {
		if (std::isalnum(ch)) out.push_back(static_cast<char>(ch));
		else if (ch >= 0x80) out.push_back(static_cast<char>(ch));   // 保留中文
	}
	return out;
}

void appendUtf8(std::string &out, unsigned int cp)
{
	if (cp <= 0x7F) {
		out.push_back(static_cast<char>(cp));
	} else if (cp <= 0x7FF) {
		out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	} else if (cp <= 0xFFFF) {
		out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	} else {
		out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
}

std::vector<unsigned int> decodeUtf8(const std::string &s)
{
	std::vector<unsigned int> out;
	const unsigned char *p = reinterpret_cast<const unsigned char *>(s.data());
	const size_t n = s.size();
	size_t i = 0;
	while (i < n) {
		unsigned int cp = p[i++];
		if (cp < 0x80) {
			// ok
		} else if ((cp & 0xE0) == 0xC0 && i < n) {
			cp = ((cp & 0x1F) << 6) | (p[i++] & 0x3F);
		} else if ((cp & 0xF0) == 0xE0 && i + 1 < n) {
			cp = ((cp & 0x0F) << 12) | ((p[i] & 0x3F) << 6) | (p[i + 1] & 0x3F);
			i += 2;
		} else if ((cp & 0xF8) == 0xF0 && i + 2 < n) {
			cp = ((cp & 0x07) << 18) | ((p[i] & 0x3F) << 12) |
				 ((p[i + 1] & 0x3F) << 6) | (p[i + 2] & 0x3F);
			i += 3;
		} else {
			cp = 0xFFFD;
		}
		out.push_back(cp);
	}
	return out;
}

bool cpIsLayoutOnly(unsigned int cp)
{
	return cp == '\n' || cp == '\r' || cp == 0xFEFF;
}

bool cpIsSpaceLike(unsigned int cp)
{
	return cp == ' ' || cp == '\t' || cp == 0xA0;
}

std::string utf8Encode(unsigned int cp)
{
	std::string s;
	appendUtf8(s, cp);
	return s;
}

std::string sanitizeAlias(const std::string &raw)
{
	std::string out;
	for (unsigned char ch : raw) {
		if (std::isalnum(ch) || ch == '_' || ch == '-') out.push_back(static_cast<char>(ch));
	}
	if (out.empty()) out = "SCPDFFont";
	if (out.size() > 40) out.resize(40);
	return out;
}

// 轻量路径/目录辅助：不使用 <filesystem>，兼容 Qt5.15 的 MinGW 8.1（GCC 8 无 std::filesystem 链接库）
std::string pathBasename(const std::string &path)
{
	const size_t pos = path.find_last_of("/\\");
	return pos == std::string::npos ? path : path.substr(pos + 1);
}

std::string pathStem(const std::string &path)
{
	const std::string base = pathBasename(path);
	const size_t dot = base.find_last_of('.');
	if (dot == std::string::npos || dot == 0) return base;
	return base.substr(0, dot);
}

std::string pathExtensionLower(const std::string &path)
{
	const std::string base = pathBasename(path);
	const size_t dot = base.find_last_of('.');
	if (dot == std::string::npos || dot == 0) return std::string();
	return lowerAscii(base.substr(dot));
}

std::string pathDirname(const std::string &path)
{
	const size_t pos = path.find_last_of("/\\");
	if (pos == std::string::npos) return std::string();
	if (pos == 0) return path.substr(0, 1);
	if (pos == 2 && path.size() > 1 && path[1] == ':') return path.substr(0, 3);
	return path.substr(0, pos);
}

std::string joinPaths(const std::string &a, const std::string &b)
{
	if (a.empty()) return b;
	if (b.empty()) return a;
	const char last = a[a.size() - 1];
	if (last == '/' || last == '\\') return a + b;
	return a + "/" + b;
}

#if defined(_WIN32)
std::wstring utf8ToWidePath(const std::string &path)
{
	std::string normalized = path;
	for (char &ch : normalized) {
		if (ch == '/') ch = '\\';
	}
	if (normalized.empty()) return std::wstring();
	const int n = MultiByteToWideChar(CP_UTF8, 0, normalized.data(),
									  static_cast<int>(normalized.size()), nullptr, 0);
	if (n <= 0) return std::wstring();
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, normalized.data(),
						static_cast<int>(normalized.size()), &w[0], n);
	return w;
}

std::string wideToUtf8(const std::wstring &w)
{
	if (w.empty()) return std::string();
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
									  nullptr, 0, nullptr, nullptr);
	if (n <= 0) return std::string();
	std::string s(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
						&s[0], n, nullptr, nullptr);
	return s;
}

bool pathIsDirectory(const std::string &path)
{
	const std::wstring w = utf8ToWidePath(path);
	if (w.empty()) return false;
	const DWORD attrs = GetFileAttributesW(w.c_str());
	return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool pathIsRegularFile(const std::string &path)
{
	const std::wstring w = utf8ToWidePath(path);
	if (w.empty()) return false;
	const DWORD attrs = GetFileAttributesW(w.c_str());
	return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}
#else
bool pathIsDirectory(const std::string &path)
{
	struct stat st;
	return !path.empty() && stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool pathIsRegularFile(const std::string &path)
{
	struct stat st;
	return !path.empty() && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}
#endif

struct DirEntryInfo {
	std::string name;
	bool isDir = false;
	bool isFile = false;
};

std::vector<DirEntryInfo> listDirectory(const std::string &dir)
{
	std::vector<DirEntryInfo> out;
#if defined(_WIN32)
	const std::wstring pattern = utf8ToWidePath(joinPaths(dir, "*"));
	if (pattern.empty()) return out;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
	if (h == INVALID_HANDLE_VALUE) return out;
	do {
		const std::wstring nameW(fd.cFileName);
		if (nameW == L"." || nameW == L"..") continue;
		DirEntryInfo e;
		e.name = wideToUtf8(nameW);
		e.isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		e.isFile = !e.isDir;
		if (!e.name.empty()) out.push_back(std::move(e));
	} while (FindNextFileW(h, &fd));
	FindClose(h);
#else
	DIR *d = opendir(dir.c_str());
	if (!d) return out;
	while (struct dirent *de = readdir(d)) {
		const std::string name = de->d_name;
		if (name == "." || name == "..") continue;
		DirEntryInfo e;
		e.name = name;
		const std::string full = joinPaths(dir, name);
		struct stat st;
		if (stat(full.c_str(), &st) == 0) {
			e.isDir = S_ISDIR(st.st_mode);
			e.isFile = S_ISREG(st.st_mode);
		}
		out.push_back(std::move(e));
	}
	closedir(d);
#endif
	return out;
}

std::string aliasForFile(const std::string &filePath)
{
	const std::string stem = pathStem(filePath);
	std::string alias = sanitizeAlias(stem);
	if (alias.size() < 6 || alias == "SCPDFFont") {
		const size_t h = std::hash<std::string>{}(filePath);
		char buf[32];
		std::snprintf(buf, sizeof(buf), "SCPDFFont%04X", static_cast<unsigned>(h & 0xFFFF));
		alias = buf;
	}
	return alias;
}

bool isSerifRequest(const std::string &name)
{
	const std::string k = lowerAscii(name);
	if (k.find("serif") != std::string::npos || k.find("song") != std::string::npos ||
		k.find("ming") != std::string::npos || k.find("times") != std::string::npos ||
		k.find("georgia") != std::string::npos || k.find("garamond") != std::string::npos ||
		k.find("fangsong") != std::string::npos || k.find("宋") != std::string::npos ||
		k.find("明") != std::string::npos || k.find("仿宋") != std::string::npos) {
		return true;
	}
	return false;
}

bool serifLikePath(const std::string &path)
{
	return isSerifRequest(path);
}

std::string currentDir()
{
#if defined(_WIN32)
	wchar_t buf[4096];
	const DWORD n = GetCurrentDirectoryW(static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])), buf);
	if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) {
		return wideToUtf8(std::wstring(buf, n));
	}
#else
	char buf[4096];
	if (getcwd(buf, sizeof(buf))) return std::string(buf);
#endif
	return std::string();
}

std::string executableDir()
{
#if defined(_WIN32)
	HMODULE h = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
						   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						   reinterpret_cast<LPCWSTR>(&executableDir), &h)) {
		wchar_t buf[MAX_PATH * 4];
		const DWORD n = GetModuleFileNameW(h, buf, static_cast<DWORD>(sizeof(buf) / sizeof(buf[0])));
		if (n > 0 && n < sizeof(buf) / sizeof(buf[0])) {
			return pathDirname(wideToUtf8(std::wstring(buf, n)));
		}
	}
#elif defined(__linux__)
	char buf[4096];
	const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	if (n > 0) {
		buf[n] = '\0';
		return pathDirname(std::string(buf, static_cast<size_t>(n)));
	}
#endif
	return std::string();
}

std::string envValue(const char *name)
{
	const char *v = std::getenv(name);
	return v ? std::string(v) : std::string();
}

std::vector<std::string> builtinSearchDirs()
{
	std::vector<std::string> dirs;
	auto add = [&dirs](const std::string &d) {
		if (d.empty()) return;
		if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
	};
	const std::string env1 = envValue("SCPDF_FONT_DIR");
	if (!env1.empty()) add(env1);
	const std::string env2 = envValue("SC_PDF_EDIT_FONT_DIR");
	if (!env2.empty()) add(env2);

	const std::string exe = executableDir();
	if (!exe.empty()) {
		add(joinPaths(exe, "resources/fonts"));
		add(joinPaths(joinPaths(exe, ".."), "resources/fonts"));
	}
	add(joinPaths(currentDir(), "resources/fonts"));
#ifdef SCPDF_FONT_SOURCE_DIR
	add(SCPDF_FONT_SOURCE_DIR);
#endif
	return dirs;
}

std::string systemFontFileNameAlias(const std::string &name)
{
	const std::string k = normKey(name);
	// 常见中文字体：中文用户说"同名字体"通常是族名，不是文件名
	if (k == "simsun" || k == "songti" || k == "宋体" || k == "nsimsun" || k == "新宋体") return "simsun.ttc";
	if (k == "simhei" || k == "heiti" || k == "黑体") return "simhei.ttf";
	if (k == "microsoftyahei" || k == "微软雅黑" || k == "msyh" || k == "yahei") return "msyh.ttc";
	if (k == "microsoftyaheimono" || k == "msyhmono") return "msyh.ttc";
	if (k == "kaiti" || k == "楷体" || k == "simkai") return "simkai.ttf";
	if (k == "fangsong" || k == "仿宋" || k == "simfang") return "simfang.ttf";
	if (k == "dengxian" || k == "等线") return "Deng.ttf";
	if (k == "stsong" || k == "华文宋体") return "STSONG.TTF";
	if (k == "stkaiti" || k == "华文楷体") return "STKAITI.TTF";
	if (k == "stfangsong" || k == "华文仿宋") return "STFANGSO.TTF";
	if (k == "arial" || k == "arialmt") return "arial.ttf";
	if (k == "timesnewroman" || k == "timesnewromanpsmt" || k == "times") return "times.ttf";
	if (k == "couriernew" || k == "couriernewpsmt") return "cour.ttf";
	if (k == "calibri") return "calibri.ttf";
	if (k == "segoeui") return "segoeui.ttf";
	if (k == "notosanssc" || k == "思源黑体") return "NotoSansSC-Regular.ttf";
	if (k == "notoserifsc" || k == "思源宋体") return "NotoSerifSC-Regular.ttf";
	if (k == "sourcehansanssc" || k == "sourcehansans") return "SourceHanSansSC-Regular.otf";
	if (k == "sourcehanserifsc" || k == "sourcehanserif") return "SourceHanSerifSC-Regular.otf";
	return std::string();
}

std::vector<std::string> systemFontDirs()
{
	std::vector<std::string> dirs;
	auto add = [&dirs](const std::string &d) {
		if (d.empty()) return;
		if (!pathIsDirectory(d)) return;
		if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
	};
	const std::string overrideDir = envValue("SCPDF_SYSTEM_FONT_DIR");
	if (!overrideDir.empty()) add(overrideDir);
#if defined(_WIN32)
	const std::string windir = envValue("WINDIR");
	if (!windir.empty()) add(joinPaths(windir, "Fonts"));
	const std::string local = envValue("LOCALAPPDATA");
	if (!local.empty()) add(joinPaths(local, "Microsoft/Windows/Fonts"));
#elif defined(__APPLE__)
	add("/System/Library/Fonts");
	add("/Library/Fonts");
	const std::string home = envValue("HOME");
	if (!home.empty()) add(joinPaths(home, "Library/Fonts"));
#else
	add("/usr/share/fonts");
	add("/usr/local/share/fonts");
	const std::string home = envValue("HOME");
	if (!home.empty()) {
		add(joinPaths(home, ".fonts"));
		add(joinPaths(home, ".local/share/fonts"));
	}
#endif
	return dirs;
}

bool looksLikeFontFile(const std::string &path)
{
#if defined(_WIN32)
	const std::wstring wpath = utf8ToWidePath(path);
	if (wpath.empty()) return false;
	FILE *fp = _wfopen(wpath.c_str(), L"rb");
#else
	FILE *fp = std::fopen(path.c_str(), "rb");
#endif
	if (!fp) return false;
	unsigned char hdr[4] = {0, 0, 0, 0};
	const size_t got = std::fread(hdr, 1, 4, fp);
	std::fseek(fp, 0, SEEK_END);
	const long sz = std::ftell(fp);
	std::fclose(fp);
	if (got < 4 || sz < 100) return false;
	if (hdr[0] == 0x00 && hdr[1] == 0x01 && hdr[2] == 0x00 && hdr[3] == 0x00) return true;   // TrueType
	if (std::memcmp(hdr, "OTTO", 4) == 0) return true;                                      // OpenType CFF
	if (std::memcmp(hdr, "ttcf", 4) == 0) return true;                                      // TTC
	if (std::memcmp(hdr, "true", 4) == 0 || std::memcmp(hdr, "typ1", 4) == 0) return true;
	return false;
}

bool findFileRecursive(const std::string &dir, const std::string &fileName, std::string &found, int depth = 0)
{
	if (depth > 4) return false;
	const std::vector<DirEntryInfo> entries = listDirectory(dir);
	for (const DirEntryInfo &e : entries) {
		const std::string candidate = joinPaths(dir, e.name);
		if (e.isFile && iequals(e.name, fileName)) {
			if (looksLikeFontFile(candidate)) {
				found = candidate;
				return true;
			}
		}
	}
	if (depth < 4) {
		for (const DirEntryInfo &e : entries) {
			if (e.isDir && findFileRecursive(joinPaths(dir, e.name), fileName, found, depth + 1)) {
				return true;
			}
		}
	}
	return false;
}

void collectFontFiles(const std::string &dir, std::vector<std::pair<std::string, std::string>> &files,
					  int depth = 0)
{
	if (depth > 8) return;
	const std::vector<DirEntryInfo> entries = listDirectory(dir);
	for (const DirEntryInfo &e : entries) {
		const std::string full = joinPaths(dir, e.name);
		if (e.isDir) {
			collectFontFiles(full, files, depth + 1);
			continue;
		}
		if (!e.isFile) continue;
		const std::string ext = pathExtensionLower(e.name);
		if (ext != ".ttf" && ext != ".ttc" && ext != ".otf") continue;
		if (!looksLikeFontFile(full)) continue;
		files.emplace_back(normKey(pathStem(e.name)), full);
	}
}

bool findSystemFontFile(const std::string &requestedName, std::string &foundPath)
{
	std::string fileName = systemFontFileNameAlias(requestedName);
	const std::string targetKey = normKey(requestedName);
	std::vector<std::string> dirs = systemFontDirs();
	// 第一轮：按已知文件名/族名映射查找
	if (!fileName.empty()) {
		for (const std::string &d : dirs) {
			if (findFileRecursive(d, fileName, foundPath)) return true;
		}
	}
	// 第二轮：按文件名规范化后匹配（去掉空格/连字符）
	for (const std::string &d : dirs) {
		std::vector<std::pair<std::string, std::string>> files;
		collectFontFiles(d, files);
		for (const auto &f : files) {
			if (!targetKey.empty() && (f.first == targetKey ||
				(f.first.find(targetKey) != std::string::npos && targetKey.size() >= 3) ||
				(targetKey.find(f.first) != std::string::npos && f.first.size() >= 3))) {
				foundPath = f.second;
				return true;
			}
		}
	}
	return false;
}

bool lookupSystemFontCached(const std::string &requestedName, std::string &foundPath,
							PdfEditFontCache &cache)
{
	foundPath.clear();
	if (requestedName.empty()) return false;
	auto it = cache.systemLookup.find(requestedName);
	if (it != cache.systemLookup.end()) {
		foundPath = it->second;
		return !foundPath.empty();
	}
	std::string found;
	const bool ok = findSystemFontFile(requestedName, found);
	if (ok) foundPath = found;
	cache.systemLookup.emplace(requestedName, ok ? found : std::string());
	return ok;
}

bool loadFontFile(fz_context *ctx, const std::string &filePath, const std::string &alias,
				  fz_font **outFont, std::string &err)
{
	*outFont = nullptr;
	fz_font *font = nullptr;
	int failed = 0;
	std::string msg;
	fz_try(ctx) {
		font = fz_new_font_from_file(ctx, alias.c_str(), filePath.c_str(), 0, 0);
	}
	fz_catch(ctx) {
		failed = 1;
		msg = fz_caught_message(ctx);
	}
	if (failed || !font) {
		err = msg.empty() ? "字体文件加载失败" : msg;
		return false;
	}
	*outFont = font;
	return true;
}

struct Coverage {
	bool coversAll = true;
	int missing = 0;
	std::string missingSample;
};

Coverage coverageForFileFont(fz_context *ctx, fz_font *font, const std::vector<unsigned int> &cps)
{
	Coverage c;
	int shown = 0;
	for (unsigned int cp : cps) {
		if (cpIsLayoutOnly(cp)) continue;
		const unsigned int need = cpIsSpaceLike(cp) ? ' ' : cp;
		int gid = 0;
		int failed = 0;
		fz_try(ctx) {
			gid = fz_encode_character(ctx, font, static_cast<int>(need));
		}
		fz_catch(ctx) {
			failed = 1;
		}
		if (failed || gid <= 0 || gid > 0xFFFF) {
			++c.missing;
			if (shown < 6) {
				if (shown > 0) c.missingSample += " ";
				c.missingSample += utf8Encode(need);
				++shown;
			}
		}
	}
	c.coversAll = (c.missing == 0);
	return c;
}

struct EmbeddedInfo {
	bool isEmbedded = false;
	bool identityH = false;
	bool usable = false;
	bool coversAll = false;
	int missing = 0;
	std::string missingSample;
	std::string baseFont;
};

void fillEmbeddedCoverage(EmbeddedInfo &info, const std::unordered_map<unsigned int, int> &rev,
						  const std::vector<unsigned int> &cps)
{
	info.missing = 0;
	info.missingSample.clear();
	int shown = 0;
	for (unsigned int cp : cps) {
		if (cpIsLayoutOnly(cp)) continue;
		unsigned int need = cpIsSpaceLike(cp) ? ' ' : cp;
		bool found = (rev.find(need) != rev.end());
		if (!found && need == ' ') found = (rev.find(0xA0) != rev.end());
		if (!found) {
			++info.missing;
			if (shown < 6) {
				if (shown > 0) info.missingSample += " ";
				info.missingSample += utf8Encode(need);
				++shown;
			}
		}
	}
	info.coversAll = (info.missing == 0);
}

EmbeddedInfo inspectEmbeddedFont(fz_context *ctx, pdf_document *doc, pdf_obj *fontObj,
								 const std::vector<unsigned int> &cps,
								 PdfEditFontCache *cache = nullptr,
								 std::unordered_map<unsigned int, int> *revOut = nullptr)
{
	EmbeddedInfo info;
	if (cache) {
		auto it = cache->embedded.find(fontObj);
		if (it != cache->embedded.end()) {
			const CachedEmbeddedInspect &ce = it->second;
			info.isEmbedded = ce.isEmbedded;
			info.identityH = ce.identityH;
			info.usable = ce.usable;
			info.baseFont = ce.baseFont;
			if (info.usable) {
				fillEmbeddedCoverage(info, ce.rev, cps);
				if (revOut) *revOut = ce.rev;
			}
			return info;
		}
	}

	pdf_font_desc *fd = nullptr;
	int failed = 0;
	std::unordered_map<unsigned int, int> rev;
	fz_var(fd);
	fz_try(ctx) {
		fd = pdf_load_font(ctx, doc, nullptr, fontObj);
		if (fd) {
			info.isEmbedded = (fd->is_embedded != 0);
			info.identityH = (fd->encoding && std::strstr(fd->encoding->cmap_name, "Identity-H") != nullptr);
			info.usable = (info.isEmbedded && info.identityH && fd->to_unicode != nullptr);
			pdf_obj *base = pdf_dict_get(ctx, fontObj, PDF_NAME(BaseFont));
			if (pdf_is_name(ctx, base)) info.baseFont = cleanFontName(pdf_to_name(ctx, base));
			if (info.usable) {
				for (int cid = 0; cid <= 0xFFFF; ++cid) {
					const int u = pdf_lookup_cmap(fd->to_unicode, cid);
					if (u < 0 || u > 0x10FFFF) continue;
					// 子集化后的 ToUnicode 仍可能列着已从字体程序裁掉的字符；
					// 必须再看 CID→GID，gid==0(.notdef) 才算缺字。
					int gid = 0;
					fz_try(ctx) {
						gid = pdf_font_cid_to_gid(ctx, fd, cid);
					}
					fz_catch(ctx) {
						gid = 0;
					}
					if (gid == 0) continue;
					// pdf_subset_fonts 会保留原 GID 序号但把未用字形清成空轮廓；
					// 只查 gid!=0 不够，非空白字符还要看 glyph 外框是否为空。
					const bool isSpace = (u == 0x20 || u == 0xA0 || u == 0x3000 || u == 0x09);
					if (!isSpace) {
						fz_rect gb = geom::emptyRect();
						int boundFailed = 0;
						fz_try(ctx) {
							gb = fz_bound_glyph(ctx, fd->font, gid, geom::identityMatrix());
						}
						fz_catch(ctx) {
							boundFailed = 1;
						}
						if (boundFailed || (gb.x1 - gb.x0) <= 1e-4f || (gb.y1 - gb.y0) <= 1e-4f) continue;
					}
					rev.emplace(static_cast<unsigned int>(u), cid);
				}
				fillEmbeddedCoverage(info, rev, cps);
				if (revOut) *revOut = rev;
			}
		}
	}
	fz_always(ctx) {
		if (fd) pdf_drop_font(ctx, fd);
	}
	fz_catch(ctx) {
		failed = 1;
	}
	if (failed) info.usable = false;
	if (cache) {
		CachedEmbeddedInspect ce;
		ce.isEmbedded = info.isEmbedded;
		ce.identityH = info.identityH;
		ce.usable = info.usable;
		ce.baseFont = info.baseFont;
		if (info.usable) ce.rev = rev;
		cache->embedded.emplace(fontObj, std::move(ce));
	}
	return info;
}

struct PageFontRec {
	std::string resName;
	pdf_obj *fontObj = nullptr;
	std::string baseFont;
	std::string cleanName;
};

std::vector<PageFontRec> pageFonts(fz_context *ctx, pdf_document *doc, int page)
{
	std::vector<PageFontRec> out;
	pdf_page *pg = nullptr;
	int failed = 0;
	fz_try(ctx) {
		pg = pdf_load_page(ctx, doc, page);
		if (pg) {
			pdf_obj *res = pdf_page_resources(ctx, pg);
			pdf_obj *fonts = pdf_dict_get(ctx, res, PDF_NAME(Font));
			if (pdf_is_dict(ctx, fonts)) {
				const int n = pdf_dict_len(ctx, fonts);
				for (int i = 0; i < n; ++i) {
					pdf_obj *k = pdf_dict_get_key(ctx, fonts, i);
					pdf_obj *v = pdf_dict_get_val(ctx, fonts, i);
					if (!k || !v) continue;
					PageFontRec rec;
					rec.resName = pdf_to_name(ctx, k);
					rec.fontObj = v;
					pdf_obj *base = pdf_dict_get(ctx, v, PDF_NAME(BaseFont));
					if (pdf_is_name(ctx, base)) rec.baseFont = cleanFontName(pdf_to_name(ctx, base));
					if (rec.baseFont.empty()) rec.baseFont = rec.resName;
					rec.cleanName = cleanFontName(rec.baseFont);
					out.push_back(rec);
				}
			}
		}
	}
	fz_always(ctx) {
		if (pg) pdf_drop_page(ctx, pg);
	}
	fz_catch(ctx) {
		failed = 1;
	}
	if (failed) out.clear();
	return out;
}

double rectDistance(const fz_rect &a, const fz_rect &b)
{
	// 注意：MSVC 下 windows.h 的 max/min 宏会把 std::max 也展开，用带括号的函数名规避
	const double dx = (std::max)(0.0, (std::max)(static_cast<double>(a.x0) - b.x1, static_cast<double>(b.x0) - a.x1));
	const double dy = (std::max)(0.0, (std::max)(static_cast<double>(a.y0) - b.y1, static_cast<double>(b.y0) - a.y1));
	return std::sqrt(dx * dx + dy * dy);
}

// 按目标区域（或页面第一段文字）挑一个与文字关联的字体资源
bool pickPageFontForArea(fz_context *ctx, pdf_document *doc, int page, const double *areaRect,
						 const std::vector<PageFontRec> &fonts, PageFontRec &chosen)
{
	if (fonts.empty()) return false;
	bool hasArea = (areaRect != nullptr);
	fz_rect area = fz_make_rect(0, 0, 0, 0);
	if (hasArea) area = fz_make_rect(static_cast<float>(areaRect[0]), static_cast<float>(areaRect[1]),
									  static_cast<float>(areaRect[0] + areaRect[2]),
									  static_cast<float>(areaRect[1] + areaRect[3]));
	bool foundChar = false;
	std::string chosenFontName;
	double bestDist = 1e30;
	pdf_page *pg = nullptr;
	fz_stext_page *st = nullptr;
	int failed = 0;
	fz_try(ctx) {
		pg = pdf_load_page(ctx, doc, page);
		if (pg) {
			st = fz_new_stext_page_from_page(ctx, reinterpret_cast<fz_page *>(pg), nullptr);
			for (fz_stext_block *blk = st ? st->first_block : nullptr; blk; blk = blk->next) {
				if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
				for (fz_stext_line *line = blk->u.t.first_line; line; line = line->next) {
					for (fz_stext_char *ch = line->first_char; ch; ch = ch->next) {
						if (!ch->font) continue;
						const fz_rect cr = fz_rect_from_quad(ch->quad);
						const double d = hasArea ? rectDistance(cr, area) : 0.0;
						if (!foundChar || d < bestDist - 1e-6) {
							foundChar = true;
							bestDist = d;
							chosenFontName = fz_font_name(ctx, ch->font);
							if (!hasArea) break;   // 没有区域时取页面第一段文字即可
						}
					}
					if (foundChar && !hasArea) break;
				}
				if (foundChar && !hasArea) break;
			}
		}
	}
	fz_always(ctx) {
		if (st) fz_drop_stext_page(ctx, st);
		if (pg) pdf_drop_page(ctx, pg);
	}
	fz_catch(ctx) {
		failed = 1;
	}
	if (failed) foundChar = false;

	if (foundChar && !chosenFontName.empty()) {
		// 优先按清理后的字体名/BaseFont 匹配；同名再比去掉子集前缀
		const std::string wanted = cleanFontName(chosenFontName);
		for (const PageFontRec &rec : fonts) {
			if (rec.cleanName == wanted || rec.baseFont == wanted || rec.cleanName == chosenFontName) {
				chosen = rec;
				return true;
			}
		}
		for (const PageFontRec &rec : fonts) {
			if (iequals(rec.cleanName, wanted) || iequals(rec.baseFont, wanted)) {
				chosen = rec;
				return true;
			}
		}
	}
	// 兜底：当前页第一个嵌入 Type0 字体（或第一个字体）
	for (const PageFontRec &rec : fonts) {
		pdf_obj *sub = pdf_dict_get(ctx, rec.fontObj, PDF_NAME(Subtype));
		if (pdf_name_eq(ctx, sub, PDF_NAME(Type0))) {
			chosen = rec;
			return true;
		}
	}
	chosen = fonts.front();
	return true;
}

} // namespace

PdfEditFontCache &PdfEditFontProvider::fontCache(pdf_document *doc)
{
	if (!m_fontCache) m_fontCache.reset(new PdfEditFontCache());
	if (m_fontCache->doc != doc) {
		m_fontCache->doc = doc;
		m_fontCache->embedded.clear();
		m_fontCache->systemLookup.clear();
	}
	return *m_fontCache;
}

PdfEditFontProvider::PdfEditFontProvider()
{
}

PdfEditFontProvider::~PdfEditFontProvider()
{
	if (m_ctx) resetDocument(m_ctx);
}

bool PdfEditFontProvider::fileExists(const std::string &path)
{
	return pathIsRegularFile(path);
}

std::string PdfEditFontProvider::builtinFontPath(bool serif, std::string *triedDirs)
{
	const std::string fileName = serif ? "SCPDFSerifSC-Regular.ttf" : "SCPDFSansSC-Regular.ttf";
	const std::vector<std::string> dirs = builtinSearchDirs();
	for (const std::string &d : dirs) {
		const std::string p = joinPaths(d, fileName);
		if (fileExists(p)) return p;
		if (triedDirs) {
			if (!triedDirs->empty()) *triedDirs += "; ";
			*triedDirs += p;
		}
	}
	return std::string();
}

void PdfEditFontProvider::resetDocument(fz_context *ctx)
{
	if (!ctx) ctx = m_ctx;
	if (!ctx) {
		m_cache.clear();
		m_tokens.clear();
		m_fontCache.reset();
		return;
	}
	for (CachedFont &c : m_cache) {
		if (c.obj) pdf_drop_obj(ctx, c.obj);
		if (c.fzFont) fz_drop_font(ctx, c.fzFont);
		c.obj = nullptr;
		c.fzFont = nullptr;
	}
	m_cache.clear();
	m_tokens.clear();
	m_fontCache.reset();
	m_ctx = nullptr;
}

bool PdfEditFontProvider::getFileFont(fz_context *ctx, pdf_document *doc,
									  const std::string &filePath, const std::string &alias,
									  fz_font **outFz, pdf_obj **outObj, std::string &err)
{
	*outFz = nullptr;
	*outObj = nullptr;
	if (!ctx || !doc) {
		err = "会话未打开";
		return false;
	}
	if (!fileExists(filePath)) {
		err = "字体文件不存在: " + filePath;
		return false;
	}
	m_ctx = ctx;
	for (CachedFont &c : m_cache) {
		if (c.filePath == filePath && c.alias == alias && c.fzFont && c.obj) {
			*outFz = c.fzFont;
			*outObj = c.obj;
			return true;
		}
	}

	fz_font *font = nullptr;
	std::string loadErr;
	if (!loadFontFile(ctx, filePath, alias, &font, loadErr)) {
		err = "字体加载失败（" + filePath + "）: " + loadErr;
		return false;
	}

	pdf_obj *fontObj = nullptr;
	int failed = 0;
	std::string errMsg;
	fz_try(ctx) {
		fontObj = pdf_add_cid_font(ctx, doc, font);
	}
	fz_catch(ctx) {
		failed = 1;
		errMsg = fz_caught_message(ctx);
	}
	if (failed || !fontObj) {
		fz_drop_font(ctx, font);
		err = "字体写入 PDF 失败: " + (errMsg.empty() ? std::string("pdf_add_cid_font") : errMsg);
		return false;
	}

	CachedFont c;
	c.filePath = filePath;
	c.alias = alias;
	c.fzFont = font;
	c.obj = fontObj;
	m_cache.push_back(c);
	*outFz = font;
	*outObj = fontObj;
	return true;
}

std::string PdfEditFontProvider::allocateToken(const std::string &request)
{
	TokenEntry e;
	e.request = request;
	m_tokens.push_back(e);
	return "@resolved:" + std::to_string(m_tokens.size());
}

bool PdfEditFontProvider::makeFileFont(fz_context *ctx, pdf_document *doc,
									   const std::string &filePath, const std::string &alias,
									   int status, const std::string &request, const std::string &utf8Text,
									   const std::string &fallbackMessage, bool embeddedHint,
									   PdfEditResolvedFont &out, std::string &err)
{
	(void)doc;
	(void)embeddedHint;
	out = PdfEditResolvedFont{};
	out.status = status;
	out.request = request;
	out.filePath = filePath;
	out.alias = alias;
	out.fileBacked = true;
	out.embeddedReuse = false;
	out.serif = serifLikePath(filePath);

	const std::vector<unsigned int> cps = decodeUtf8(utf8Text);
	fz_font *font = nullptr;
	std::string loadErr;
	if (!loadFontFile(ctx, filePath, alias, &font, loadErr)) {
		err = "字体加载失败（" + filePath + "）: " + loadErr;
		return false;
	}
	const Coverage cov = coverageForFileFont(ctx, font, cps);
	fz_drop_font(ctx, font);
	out.fontName = alias;
	out.coversAll = cov.coversAll;
	out.missingGlyphCount = cov.missing;

	if (cov.coversAll) {
		if (!fallbackMessage.empty()) {
			out.message = fallbackMessage;
		} else if (status == PdfEditFontSystem) {
			out.message = "外部匹配：原字体未嵌入，使用本机同名字体「" + alias + "」";
		} else if (status == PdfEditFontCustom) {
			out.message = "自定义字体：" + filePath;
		} else if (status == PdfEditFontBuiltin) {
			out.message = "使用内置中文字体（思源黑体/思源宋体）";
		}
		return true;
	}

	// 非兜底字体缺字 → 整段切内置 OFL 字体兜底（状态 PARTIAL）
	if (status == PdfEditFontSystem || status == PdfEditFontCustom) {
		const std::string fbPath = builtinFontPath(false);
		if (fbPath.empty()) {
			err = "内置中文字体缺失（SCPDFSansSC-Regular.ttf 未随 DLL 资产部署）";
			return false;
		}
		const std::string fbAlias = "SCPDFSansSC";
		fz_font *fbFont = nullptr;
		std::string fbErr;
		if (!loadFontFile(ctx, fbPath, fbAlias, &fbFont, fbErr)) {
			err = "内置字体加载失败: " + fbErr;
			return false;
		}
		const Coverage fbCov = coverageForFileFont(ctx, fbFont, cps);
		fz_drop_font(ctx, fbFont);
		out.status = PdfEditFontPartial;
		out.filePath = fbPath;
		out.alias = fbAlias;
		out.fontName = fbAlias;
		out.coversAll = fbCov.coversAll;
		out.missingGlyphCount = fbCov.missing;
		out.serif = false;
		std::string msg;
		if (fallbackMessage.empty()) {
			msg = "所选字体「" + alias + "」缺少 " + std::to_string(cov.missing) +
				  " 个字符，已整段切换内置兜底字体";
		} else {
			// 系统同名字体等外部匹配缺字：明确告知已整段切换内置兜底，而非继续使用原同名字体
			msg = fallbackMessage + "；该字体缺少 " + std::to_string(cov.missing) +
				  " 个字符，已整段切换内置兜底字体";
		}
		if (cov.missing > 0 && !cov.missingSample.empty()) {
			msg += "（缺字: " + cov.missingSample + "）";
		}
		if (!fbCov.coversAll) {
			msg += "；兜底字体仍缺 " + std::to_string(fbCov.missing) + " 个字符，将显示方框";
		}
		out.message = msg;
		return true;
	}

	// 内置字体本身缺字（例如彩色 emoji）：保留原状态，但明确 missing
	out.message = "内置字体缺少 " + std::to_string(cov.missing) + " 个字符" +
				  (cov.missingSample.empty() ? std::string() : ("（" + cov.missingSample + "）"));
	if (!fallbackMessage.empty()) out.message = fallbackMessage + "；" + out.message;
	return true;
}

bool PdfEditFontProvider::resolveInternal(fz_context *ctx, pdf_document *doc, int page,
										  const double *areaRect, const std::string &request,
										  const std::string &utf8Text, PdfEditResolvedFont &out,
										  std::string &err)
{
	m_ctx = ctx;
	out = PdfEditResolvedFont{};
	out.request = request;
	const std::string reqTrim = trimAscii(request);

	if (reqTrim.empty()) {
		std::string tried;
		const std::string p = builtinFontPath(false, &tried);
		if (p.empty()) {
			err = "内置中文字体缺失（SCPDFSansSC-Regular.ttf）；查找路径: " + tried;
			return false;
		}
		return makeFileFont(ctx, doc, p, "SCPDFSansSC", PdfEditFontBuiltin, reqTrim,
							utf8Text, std::string(), false, out, err);
	}

	const std::string lowerReq = lowerAscii(reqTrim);
	if (startsWith(lowerReq, "@name:")) {
		std::string name = trimAscii(reqTrim.substr(6));
		if (name.empty()) {
			err = "字体名称为空（@name: 后需要字体名）";
			return false;
		}
		return resolveNamedFont(ctx, doc, page, name, utf8Text, out, err);
	}
	if (iequals(reqTrim, "@document")) {
		return resolveDocumentFont(ctx, doc, page, areaRect, utf8Text, out, err);
	}
	if (!reqTrim.empty() && reqTrim[0] == '@') {
		err = "不支持的字体请求标记: " + reqTrim;
		return false;
	}
	if (!fileExists(reqTrim)) {
		err = "字体文件不存在: " + reqTrim;
		return false;
	}
	const std::string alias = aliasForFile(reqTrim);
	return makeFileFont(ctx, doc, reqTrim, alias, PdfEditFontCustom, reqTrim,
						utf8Text, std::string(), false, out, err);
}

bool PdfEditFontProvider::resolveDocumentFont(fz_context *ctx, pdf_document *doc, int page,
											  const double *areaRect, const std::string &utf8Text,
											  PdfEditResolvedFont &out, std::string &err)
{
	const std::vector<unsigned int> cps = decodeUtf8(utf8Text);
	const int pageCount = pdf_count_pages(ctx, doc);
	PdfEditFontCache &fc = fontCache(doc);
	// 本次解析内按页懒加载并复用字体列表，避免跨页扫描反复 load_page/枚举字体字典
	std::vector<std::vector<PageFontRec>> pageFontLists(static_cast<size_t>(pageCount));
	std::vector<char> pageFontLoaded(static_cast<size_t>(pageCount), 0);
	auto fontsOf = [&](int p) -> const std::vector<PageFontRec> & {
		static const std::vector<PageFontRec> empty;
		if (p < 0 || p >= pageCount) return empty;
		const size_t idx = static_cast<size_t>(p);
		if (!pageFontLoaded[idx]) {
			pageFontLists[idx] = pageFonts(ctx, doc, p);
			pageFontLoaded[idx] = 1;
		}
		return pageFontLists[idx];
	};
	const std::vector<PageFontRec> &fonts = fontsOf(page);

	auto returnEmbedded = [&](const PageFontRec &rec, int sourcePage) -> bool {
		out = PdfEditResolvedFont{};
		out.status = PdfEditFontEmbedded;
		out.coversAll = true;
		out.embeddedReuse = true;
		out.embedPage = sourcePage;
		out.embedResource = rec.resName;
		out.fontName = rec.baseFont;
		out.missingGlyphCount = 0;
		out.request = "@document";
		out.message = "完全匹配：复用文档嵌入字体「" + rec.baseFont + "」，字符充足";
		if (sourcePage != page) {
			out.message += "（来源第 " + std::to_string(sourcePage + 1) + " 页）";
		}
		return true;
	};

	auto returnPartial = [&](const EmbeddedInfo &info, const std::string &baseFont) -> bool {
		const bool serif = isSerifRequest(baseFont);
		std::string tried;
		const std::string fbPath = builtinFontPath(serif, &tried);
		if (fbPath.empty()) {
			err = "内置中文字体缺失（SCPDFSerifSC/SansSC-Regular.ttf）；查找路径: " + tried;
			return false;
		}
		const std::string fbAlias = serif ? "SCPDFSerifSC" : "SCPDFSansSC";
		std::string msg = "部分可用：原嵌入字体「" + baseFont + "」子集缺少 " +
						  std::to_string(info.missing) + " 个字符";
		if (!info.missingSample.empty()) msg += "（" + info.missingSample + "）";
		msg += "，新增文字已整段切换内置近似字体";
		const bool ok = makeFileFont(ctx, doc, fbPath, fbAlias, PdfEditFontPartial, "@document",
									 utf8Text, msg, true, out, err);
		// 头文件契约：status=PARTIAL 时 missingGlyphCount 表示原嵌入子集缺字数，
		// 不能沿用兜底字体的覆盖率（兜底字体通常 coversAll，会把缺字数覆盖成 0）
		if (ok) out.missingGlyphCount = info.missing;
		return ok;
	};

	PageFontRec rec;
	const bool hasPageFont = pickPageFontForArea(ctx, doc, page, areaRect, fonts, rec);
	if (hasPageFont) {
		const std::string recKey = normKey(rec.cleanName);
		const std::string recBaseKey = normKey(rec.baseFont);
		const EmbeddedInfo info = inspectEmbeddedFont(ctx, doc, rec.fontObj, cps, &fc);
		if (info.usable) {
			if (info.coversAll) return returnEmbedded(rec, page);
			// 目标页字体是嵌入子集且缺字：先查其它页是否有同名字体可完整覆盖，
			// 找不到再按“部分可用”整段切内置兜底
			for (int p = 0; p < pageCount; ++p) {
				if (p == page) continue;
				for (const PageFontRec &cand : fontsOf(p)) {
					if (normKey(cand.cleanName) != recKey &&
						normKey(cand.baseFont) != recBaseKey) {
						continue;
					}
					const EmbeddedInfo ci = inspectEmbeddedFont(ctx, doc, cand.fontObj, cps, &fc);
					if (ci.usable && ci.coversAll) return returnEmbedded(cand, p);
				}
			}
			return returnPartial(info, rec.baseFont);
		}

		// 目标页字体未嵌入/不可复用：先找文档内其它页同名字体（可能已嵌入且字符充足）
		bool hasPartial = false;
		EmbeddedInfo partialInfo;
		std::string partialBase;
		for (int p = 0; p < pageCount; ++p) {
			if (p == page) continue;
			for (const PageFontRec &cand : fontsOf(p)) {
				if (normKey(cand.cleanName) != recKey &&
					normKey(cand.baseFont) != recBaseKey) {
					continue;
				}
				const EmbeddedInfo ci = inspectEmbeddedFont(ctx, doc, cand.fontObj, cps, &fc);
				if (!ci.usable) continue;
				if (ci.coversAll) return returnEmbedded(cand, p);
				if (!hasPartial || ci.missing < partialInfo.missing) {
					hasPartial = true;
					partialInfo = ci;
					partialBase = cand.baseFont;
				}
			}
		}
		if (hasPartial) return returnPartial(partialInfo, partialBase);

		// 目标页只有未嵌入字体（如 Helvetica）：若本次文字含非 Latin-1 字符（典型为中文），
		// 本页原字体无法覆盖，仍按“文档优先复用嵌入字体”扫描全文档可完整覆盖的嵌入字体；
		// 纯 Latin-1 文字 + Base14 字体则继续按原名走系统/近似，不拿文档里无关的中文字体覆盖
		bool hasNonLatin1 = false;
		for (unsigned int cp : cps) {
			if (cp > 0xFFu) {
				hasNonLatin1 = true;
				break;
			}
		}
		const std::string baseForScan = info.baseFont.empty() ? rec.baseFont : info.baseFont;
		const std::string scanKey = normKey(baseForScan);
		const bool base14Latin = (scanKey == "helvetica" || scanKey == "helv" ||
								  scanKey == "times" || scanKey == "timesnewroman" ||
								  scanKey == "timesnewromanpsmt" || scanKey == "courier" ||
								  scanKey == "couriernew" || scanKey == "symbol" ||
								  scanKey == "zapfdingbats");
		if (hasNonLatin1 || !base14Latin) {
			for (int p = 0; p < pageCount; ++p) {
				for (const PageFontRec &cand : fontsOf(p)) {
					const EmbeddedInfo ci = inspectEmbeddedFont(ctx, doc, cand.fontObj, cps, &fc);
					if (ci.usable && ci.coversAll) return returnEmbedded(cand, p);
				}
			}
		}

		// 文档其它页没有同名字体 → 按原字体名查系统同名，再近似兜底
		const std::string base = info.baseFont.empty() ? rec.baseFont : info.baseFont;
		std::string sysPath;
		if (!base.empty() && lookupSystemFontCached(base, sysPath, fc)) {
			const std::string alias = aliasForFile(sysPath);
			std::string sysErr;
			if (makeFileFont(ctx, doc, sysPath, alias, PdfEditFontSystem, "@document",
							 utf8Text, "外部匹配：原字体「" + base + "」未嵌入，使用本机同名字体",
							 false, out, sysErr)) {
				return true;
			}
		}
		const bool serif = isSerifRequest(base);
		const std::string fbPath = builtinFontPath(serif);
		if (fbPath.empty()) {
			err = "内置中文字体缺失（SCPDFSerifSC/SansSC-Regular.ttf）";
			return false;
		}
		const std::string fbAlias = serif ? "SCPDFSerifSC" : "SCPDFSansSC";
		return makeFileFont(ctx, doc, fbPath, fbAlias, PdfEditFontApprox, "@document",
							utf8Text, "近似替换：原字体「" + base + "」未嵌入且本机未找到同名，使用内置近似字体",
							false, out, err);
	}

	// 目标页没有任何字体资源（空白页/纯图页）：扫描整个文档里可复用的嵌入字体；
	// 优先能完整覆盖本次文字的字体，其次记录缺字最少的嵌入字体走 PARTIAL 兜底
	bool hasPartial = false;
	EmbeddedInfo partialInfo;
	std::string partialBase;
	int bestMissing = 0x7FFFFFFF;
	for (int p = 0; p < pageCount; ++p) {
		for (const PageFontRec &cand : fontsOf(p)) {
			const EmbeddedInfo ci = inspectEmbeddedFont(ctx, doc, cand.fontObj, cps, &fc);
			if (!ci.usable) continue;
			if (ci.coversAll) return returnEmbedded(cand, p);
			if (!hasPartial || ci.missing < bestMissing) {
				hasPartial = true;
				partialInfo = ci;
				partialBase = cand.baseFont;
				bestMissing = ci.missing;
			}
		}
	}
	if (hasPartial) return returnPartial(partialInfo, partialBase);

	// 文档没有任何可用嵌入字体 → 内置黑体近似兜底
	const std::string p = builtinFontPath(false);
	if (p.empty()) {
		err = "页面无可用嵌入字体，且内置中文字体缺失（SCPDFSansSC-Regular.ttf）";
		return false;
	}
	return makeFileFont(ctx, doc, p, "SCPDFSansSC", PdfEditFontApprox, "@document",
						utf8Text, "文档/页面没有可复用的字体，已使用内置思源黑体（近似替换）",
						false, out, err);
}

bool PdfEditFontProvider::resolveNamedFont(fz_context *ctx, pdf_document *doc, int page,
										   const std::string &name, const std::string &utf8Text,
										   PdfEditResolvedFont &out, std::string &err)
{
	const std::vector<unsigned int> cps = decodeUtf8(utf8Text);
	const std::string wantKey = normKey(cleanFontName(name));
	PdfEditFontCache &fc = fontCache(doc);
	const int pageCount = pdf_count_pages(ctx, doc);
	// 本次解析内按页懒加载字体列表
	std::vector<std::vector<PageFontRec>> pageFontLists(static_cast<size_t>(pageCount));
	std::vector<char> pageFontLoaded(static_cast<size_t>(pageCount), 0);
	auto fontsOf = [&](int p) -> const std::vector<PageFontRec> & {
		static const std::vector<PageFontRec> empty;
		if (p < 0 || p >= pageCount) return empty;
		const size_t idx = static_cast<size_t>(p);
		if (!pageFontLoaded[idx]) {
			pageFontLists[idx] = pageFonts(ctx, doc, p);
			pageFontLoaded[idx] = 1;
		}
		return pageFontLists[idx];
	};

	PageFontRec matched;
	bool hasMatched = false;             // 任意同名记录（用于系统字体候选/衬线分类）
	PageFontRec partialMatched;
	EmbeddedInfo partialInfo;
	bool hasPartial = false;             // 同名嵌入子集（可用但不完整）
	PageFontRec embeddedMatched;
	bool hasEmbedded = false;            // 同名嵌入字体且字符完全覆盖
	int embeddedPage = -1;

	// 优先查当前页，再扫其它页；优先级：嵌入完整 > 嵌入 PARTIAL（缺字最少） > 未嵌入同名
	for (int pass = 0; pass < 2 && !hasEmbedded; ++pass) {
		const int p0 = (pass == 0) ? page : 0;
		const int p1 = (pass == 0) ? page : pageCount - 1;
		for (int p = p0; p <= p1 && !hasEmbedded; ++p) {
			if (pass == 1 && p == page) continue;
			const std::vector<PageFontRec> &fonts = fontsOf(p);
			for (const PageFontRec &rec : fonts) {
				const std::string recKey = normKey(rec.cleanName);
				if (recKey.empty()) continue;
				const bool match = (recKey == wantKey) ||
								   (wantKey.size() >= 3 && recKey.find(wantKey) != std::string::npos) ||
								   (recKey.size() >= 3 && wantKey.find(recKey) != std::string::npos);
				if (!match) continue;
				if (!hasMatched) {
					matched = rec;
					hasMatched = true;
				}
				const EmbeddedInfo info = inspectEmbeddedFont(ctx, doc, rec.fontObj, cps, &fc);
				if (!info.usable) continue;
				if (info.coversAll) {
					embeddedMatched = rec;
					embeddedPage = p;
					hasEmbedded = true;
					break;
				}
				if (!hasPartial || info.missing < partialInfo.missing) {
					partialMatched = rec;
					partialInfo = info;
					hasPartial = true;
				}
			}
		}
	}

	if (hasEmbedded) {
		out = PdfEditResolvedFont{};
		out.status = PdfEditFontEmbedded;
		out.coversAll = true;
		out.embeddedReuse = true;
		out.embedPage = embeddedPage;   // 记录真实来源页；绘制阶段优先从该页复制字体资源
		out.embedResource = embeddedMatched.resName;
		out.fontName = embeddedMatched.baseFont;
		out.request = "@name:" + name;
		out.message = "完全匹配：复用文档嵌入字体「" + embeddedMatched.baseFont + "」，字符充足";
		return true;
	}

	if (hasPartial) {
		const bool serif = isSerifRequest(partialMatched.baseFont);
		const std::string fbPath = builtinFontPath(serif);
		if (fbPath.empty()) {
			err = "内置中文字体缺失（SCPDFSerifSC/SansSC-Regular.ttf）";
			return false;
		}
		std::string msg = "部分可用：原嵌入字体「" + partialMatched.baseFont + "」子集缺少 " +
						  std::to_string(partialInfo.missing) + " 个字符";
		if (!partialInfo.missingSample.empty()) msg += "（" + partialInfo.missingSample + "）";
		msg += "，新增文字已整段切换内置近似字体";
		const bool ok = makeFileFont(ctx, doc, fbPath, serif ? "SCPDFSerifSC" : "SCPDFSansSC",
									 PdfEditFontPartial, "@name:" + name, utf8Text, msg, true, out, err);
		// PARTIAL 的 missingGlyphCount 必须是原嵌入子集缺字数，不能沿用兜底字体的覆盖统计
		if (ok) out.missingGlyphCount = partialInfo.missing;
		return ok;
	}

	// 文档内没有可复用嵌入字体 → 系统同名 → 近似兜底
	std::vector<std::string> candidates;
	candidates.push_back(name);
	if (hasMatched) {
		candidates.push_back(matched.baseFont);
		candidates.push_back(matched.cleanName);
	}
	for (const std::string &cand : candidates) {
		std::string sysPath;
		if (!cand.empty() && lookupSystemFontCached(cand, sysPath, fc)) {
			const std::string alias = aliasForFile(sysPath);
			std::string sysErr;
			if (makeFileFont(ctx, doc, sysPath, alias, PdfEditFontSystem, "@name:" + name,
							 utf8Text, "外部匹配：原字体「" + name + "」未嵌入，使用本机同名字体",
							 false, out, sysErr)) {
				return true;
			}
		}
	}
	const std::string baseForClass = hasMatched ? matched.baseFont : name;
	const bool serif = isSerifRequest(baseForClass);
	const std::string fbPath = builtinFontPath(serif);
	if (fbPath.empty()) {
		std::string tried;
		builtinFontPath(serif, &tried);
		err = "内置中文字体缺失（SCPDFSerifSC/SansSC-Regular.ttf）；查找路径: " + tried;
		return false;
	}
	return makeFileFont(ctx, doc, fbPath, serif ? "SCPDFSerifSC" : "SCPDFSansSC",
						PdfEditFontApprox, "@name:" + name, utf8Text,
						"近似替换：未找到「" + name + "」的同名字体，使用内置" +
							std::string(serif ? "思源宋体" : "思源黑体"),
						false, out, err);
}

bool PdfEditFontProvider::resolve(fz_context *ctx, pdf_document *doc, int page,
								  const double *areaRect, const char *fontRequest,
								  const std::string &utf8Text, PdfEditFontMatch &out, std::string &err)
{
	m_ctx = ctx;
	std::string baseRequest = trimAscii(fontRequest ? std::string(fontRequest) : std::string());
	if (page < 0) {
		err = "page 越界";
		return false;
	}
	if (startsWith(lowerAscii(baseRequest), "@resolved:")) {
		const std::string idPart = baseRequest.substr(10);
		char *endp = nullptr;
		const long id = std::strtol(idPart.c_str(), &endp, 10);
		if (endp == idPart.c_str() || *endp != '\0' || id < 1 || static_cast<size_t>(id) > m_tokens.size()) {
			err = "字体解析令牌无效或已失效: " + baseRequest;
			return false;
		}
		baseRequest = m_tokens[static_cast<size_t>(id - 1)].request;
	}

	PdfEditResolvedFont r;
	if (!resolveInternal(ctx, doc, page, areaRect, baseRequest, utf8Text, r, err)) return false;

	out = PdfEditFontMatch{};
	out.status = r.status;
	out.coversAll = r.coversAll;
	out.embedded = (r.status == PdfEditFontEmbedded);
	out.missingGlyphCount = r.missingGlyphCount;
	switch (r.status) {
	case PdfEditFontEmbedded: out.matchScore = 1.0; break;
	case PdfEditFontSystem:   out.matchScore = 0.85; break;
	case PdfEditFontCustom:   out.matchScore = 1.0; break;
	case PdfEditFontBuiltin:  out.matchScore = 0.95; break;
	case PdfEditFontPartial:  out.matchScore = 0.5; break;
	default:                  out.matchScore = 0.6; break;
	}
	out.fontName = r.fontName;
	out.message = r.message;
	out.request = baseRequest;
	out.token = allocateToken(baseRequest);
	return true;
}

bool PdfEditFontProvider::resolveForDraw(fz_context *ctx, pdf_document *doc, int page,
										 const double *areaRect, const char *fontRequest,
										 const std::string &utf8Text, PdfEditResolvedFont &out,
										 std::string &err)
{
	m_ctx = ctx;
	std::string baseRequest = trimAscii(fontRequest ? std::string(fontRequest) : std::string());
	if (startsWith(lowerAscii(baseRequest), "@resolved:")) {
		const std::string idPart = baseRequest.substr(10);
		char *endp = nullptr;
		const long id = std::strtol(idPart.c_str(), &endp, 10);
		if (endp == idPart.c_str() || *endp != '\0' || id < 1 || static_cast<size_t>(id) > m_tokens.size()) {
			err = "字体解析令牌无效或已失效: " + baseRequest;
			return false;
		}
		baseRequest = m_tokens[static_cast<size_t>(id - 1)].request;
	}
	return resolveInternal(ctx, doc, page, areaRect, baseRequest, utf8Text, out, err);
}

} // namespace scpdf
