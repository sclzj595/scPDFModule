// tests/fake_wkhtmltopdf.cpp
// 测试用假 wkhtmltopdf：记录调用参数/临时文件路径，模拟成功、失败、慢速、无输出等行为。
// 环境变量（均可选）：
//   SCPDF_FAKE_WK_LOG           追加写日志（UTF-8 文本，每行一条记录）
//   SCPDF_FAKE_WK_CAPTURE_HTML  把收到的临时 HTML 内容复制到该路径（校验编码/内容）
//   SCPDF_FAKE_WK_EXIT          非 0：不写输出，直接按该退出码退出（默认 stderr 或 SCPDF_FAKE_WK_STDERR）
//   SCPDF_FAKE_WK_STDERR        自定义 stderr 文本
//   SCPDF_FAKE_WK_SLEEP_MS      写输出前睡眠毫秒数（模拟渲染耗时/超时）
//   SCPDF_FAKE_WK_NO_OUTPUT     1：退出 0 但不生成输出文件
//   SCPDF_FAKE_WK_BAD_OUTPUT    1：写出非 PDF 文本（校验 %PDF 头检查）

#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <shellapi.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
using Path = std::wstring;

static std::wstring widenAscii(const char *s)
{
	std::wstring w;
	if (!s) return w;
	while (*s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s++)));
	return w;
}

static std::string toUtf8(const std::wstring &w)
{
	if (w.empty()) return std::string();
	const int need = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	if (need <= 0) return std::string();
	std::string out(static_cast<size_t>(need), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), &out[0], need, nullptr, nullptr);
	return out;
}

static Path envValue(const char *name)
{
	const std::wstring wn = widenAscii(name);
	const wchar_t *v = _wgetenv(wn.c_str());
	return v ? Path(v) : Path();
}

#else
using Path = std::string;

static std::string toUtf8(const std::string &s) { return s; }

static Path envValue(const char *name)
{
	const char *v = std::getenv(name);
	return v ? Path(v) : Path();
}
#endif

static std::string utf8(const Path &p)
{
#ifdef _WIN32
	return toUtf8(p);
#else
	return p;
#endif
}

static std::vector<char> readFile(const Path &path)
{
	std::vector<char> data;
#ifdef _WIN32
	FILE *f = _wfopen(path.c_str(), L"rb");
#else
	FILE *f = std::fopen(path.c_str(), "rb");
#endif
	if (!f) return data;
	std::fseek(f, 0, SEEK_END);
	const long sz = std::ftell(f);
	std::fseek(f, 0, SEEK_SET);
	if (sz > 0) {
		data.resize(static_cast<size_t>(sz));
		const size_t rd = std::fread(data.data(), 1, static_cast<size_t>(sz), f);
		data.resize(rd);
	}
	std::fclose(f);
	return data;
}

static bool writeFile(const Path &path, const std::string &content, bool append)
{
#ifdef _WIN32
	FILE *f = _wfopen(path.c_str(), append ? L"ab" : L"wb");
#else
	FILE *f = std::fopen(path.c_str(), append ? "ab" : "wb");
#endif
	if (!f) return false;
	const size_t wr = content.empty() ? 0 : std::fwrite(content.data(), 1, content.size(), f);
	std::fclose(f);
	return wr == content.size();
}

static Path logPath;
static void logLine(const std::string &line)
{
	if (logPath.empty()) return;
	writeFile(logPath, line + "\n", true);
}

static int envInt(const char *name, int def)
{
	const Path v = envValue(name);
	if (v.empty()) return def;
	return std::atoi(utf8(v).c_str());
}

int main(int argc, char **argv)
{
	std::vector<Path> args;
#ifdef _WIN32
	int wargc = 0;
	LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
	if (wargv) {
		for (int i = 1; i < wargc; ++i) args.emplace_back(wargv[i]);
		LocalFree(wargv);
	}
#else
	for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
#endif
	(void)argc;
	(void)argv;

	logPath = envValue("SCPDF_FAKE_WK_LOG");
	logLine("START");
	for (const Path &a : args) logLine("ARG|" + utf8(a));

	if (args.size() < 2) {
		std::fprintf(stderr, "fake_wkhtmltopdf: need input and output paths\n");
		logLine("DONE|bad-args");
		return 64;
	}
	const Path &inPath = args[args.size() - 2];
	const Path &outPath = args[args.size() - 1];

	// 记录临时 HTML 所在目录与输入内容（供测试校验临时目录清理与 UTF-8 写入）
	const Path capture = envValue("SCPDF_FAKE_WK_CAPTURE_HTML");
	const std::vector<char> html = readFile(inPath);
	logLine("INPUT|" + utf8(inPath) + "|" + std::to_string(html.size()));
	if (!capture.empty()) writeFile(capture, std::string(html.begin(), html.end()), false);

	const int exitCode = envInt("SCPDF_FAKE_WK_EXIT", 0);
	if (exitCode != 0) {
		const Path customErr = envValue("SCPDF_FAKE_WK_STDERR");
		const std::string err = customErr.empty() ? std::string("FAKE_WK_STDERR: simulated failure")
												  : utf8(customErr);
		std::fwrite(err.data(), 1, err.size(), stderr);
		std::fprintf(stderr, "\n");
		logLine("EXIT|" + std::to_string(exitCode));
		return exitCode;
	}

	const int sleepMs = envInt("SCPDF_FAKE_WK_SLEEP_MS", 0);
	if (sleepMs > 0) {
		logLine("SLEEP|" + std::to_string(sleepMs));
		std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
	}

	if (envInt("SCPDF_FAKE_WK_NO_OUTPUT", 0) == 1) {
		logLine("DONE|no-output");
		return 0;
	}

	std::string content;
	if (envInt("SCPDF_FAKE_WK_BAD_OUTPUT", 0) == 1) {
		content = "THIS IS NOT A PDF FILE\n";
	} else {
		content = "%PDF-1.4\n% Fake wkhtmltopdf output for scChatPdf tests\n";
		content += "%html-bytes=" + std::to_string(html.size()) + "\n%%EOF\n";
	}
	if (!writeFile(outPath, content, false)) {
		std::fprintf(stderr, "fake_wkhtmltopdf: cannot write output\n");
		logLine("EXIT|65");
		return 65;
	}
	logLine("DONE");
	return 0;
}
