#include "LoggerAdapter.h"

#include <QtGlobal>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QString>

// spdlog 只在本 TU 出现：公共头里没有任何 spdlog/fmt 符号，宿主不会被污染
#include <spdlog/spdlog.h>
#include <spdlog/async.h>
#include <spdlog/async_logger.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/null_sink.h>

#include <atomic>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// dev
#ifndef SC_PDF_VERSION
#define SC_PDF_VERSION "dev"
#endif

namespace scpdf {

///  这个namespace里面去引用好spdlog的
namespace {

constexpr std::size_t kQueueSize    = 8192;   // 满队列丢最老的，不阻塞生产者
constexpr std::size_t kAsyncThreads = 1;
constexpr const char *kPattern = "%Y-%m-%d %H:%M:%S.%e [%-8l] [t:%t] %v";

spdlog::level::level_enum toSpd(LogLevel level) noexcept
{
	switch (level) {
	case LogLevel::Trace:		return spdlog::level::trace;
	case LogLevel::Debug:		return spdlog::level::debug;
	case LogLevel::Info:		return spdlog::level::info;
	case LogLevel::Warn:		return spdlog::level::warn;
	case LogLevel::Error:		return spdlog::level::err;
	case LogLevel::Critical:		return spdlog::level::critical;
	default:					return spdlog::level::off;
	}
	return spdlog::level::info;
}

LogLevel parseLevel(const QString& raw, LogLevel fallback) noexcept
{
	const QString v = raw.trimmed().toLower();
	return v == "trace" ? LogLevel::Trace
	     : v == "debug" ? LogLevel::Debug
	     : v == "info" ? LogLevel::Info
	     : v == "warn" ? LogLevel::Warn
	     : v == "error" ? LogLevel::Error
	     : v == "critical" ? LogLevel::Critical
	     : v == "off" ? LogLevel::Off
	     : fallback;
}

QString resolveDir(const LogConfig& cfg) 
{
    if (!cfg.logDir.empty())
        return QString::fromStdString(cfg.logDir);

    const QString env = qEnvironmentVariable("SCCHAT_PDF_LOG_DIR");
    if (!env.isEmpty())
        return env;

    QString base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (base.isEmpty())                 // 宿主没设 org/app name
        base = QDir::tempPath();
    return base + QStringLiteral("/logs");
}

QString resolvePrefix(const LogConfig& cfg)
{
    if (!cfg.filePrefix.empty())
        return QString::fromStdString(cfg.filePrefix);
    // 和 CMake 的 QT_SUFFIX 规则保持一致：5.15 -> qt515，6.5 -> qt65
    return QStringLiteral("scChatPdf_qt%1%2").arg(QT_VERSION_MAJOR).arg(QT_VERSION_MINOR);
}

spdlog::filename_t toFileName(const QString& file) noexcept
{
#if defined(_WIN32) && defined(SPDLOG_WCHAR_FILENAMES)
	return file.toStdWString();    // 中文用户名/中文目录必须走宽字符
#else
	return file.toStdString();
#endif
}

/// Qt debug 
thread_local bool t_inBridge = false;
QtMessageHandler g_prevQtHandler = nullptr;

LogLevel fromQtMsgType(QtMsgType type) noexcept
{
    switch (type) {
    case QtDebugMsg:    return LogLevel::Debug;
    case QtInfoMsg:     return LogLevel::Info;
    case QtWarningMsg:  return LogLevel::Warning;
    case QtCriticalMsg: return LogLevel::Error;
    case QtFatalMsg:    return LogLevel::Critical;
    }
    return LogLevel::Info;
}

void qtMessageBridge(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    if (t_inBridge)
        return;                         // 宿主处理器内部再 qDebug：丢弃，绝不回环

    t_inBridge = true;
    if (g_prevQtHandler)
        g_prevQtHandler(type, ctx, msg);   // 控制台/调试器输出照旧
    t_inBridge = false;

    QString body = msg;
    if (ctx.file && *ctx.file) {
        body = QStringLiteral("[qt %1:%2] %3")
                   .arg(QFileInfo(QString::fromUtf8(ctx.file)).fileName())
                   .arg(ctx.line)
                   .arg(msg);
    }

    LoggerAdapter::instance().write(fromQtMsgType(type), "Qt", body);
    if (type == QtFatalMsg)
        LoggerAdapter::instance().flush();   // abort 之前先落地
}

} 	// namespace 

// 结构体里面的实现
struct LoggerAdapter::Impl
{
	mutable std::mutex mutex;
    std::shared_ptr<spdlog::logger> logger;
    QString filePath;
    std::atomic<bool> active{false};
    std::atomic<LogLevel> level{LogLevel::Off};
    bool captureQt = false;

	~Impl() { close(); }

    LogLevel resolveLevel(const LogConfig &cfg) const noexcept
    {
        const QString env = qEnvironmentVariable("SCCHAT_PDF_LOG_LEVEL");
        return env.isEmpty() ? cfg.level : parseLevel(env, cfg.level);
    }

    void applyLevelLocked(LogLevel lv) noexcept
    {
        level.store(lv, std::memory_order_release);
        if (!logger)
            return;
        try {
            logger->set_level(toSpd(lv));   // logger 内部是 atomic，运行期热切安全
        } catch (...) {
        }
    }

    void open(const LogConfig &cfg) noexcept
    {
        std::lock_guard<std::mutex> lk(mutex);

        if (active.load(std::memory_order_acquire)) {   // 幂等：只热更级别
            applyLevelLocked(resolveLevel(cfg));
            return;
        }

        const LogLevel lv = resolveLevel(cfg);
        const QString dir  = resolveDir(cfg);
        const QString file = QDir(dir).filePath(resolvePrefix(cfg) + QStringLiteral(".log"));

        std::vector<spdlog::sink_ptr> sinks;
        try {
            if (!QDir().mkpath(dir))                    // mkpath 递归建，绝对路径才对
                throw std::runtime_error("log dir unavailable");
            sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
                toFileName(file), cfg.maxFileBytes, cfg.maxFiles));
            filePath = file;
        } catch (...) {                                 // 目录不可写：降级，不拖垮业务
            sinks.clear();
            filePath.clear();
        }

        if (sinks.empty())
            sinks.push_back(std::make_shared<spdlog::sinks::null_sink_mt>());

        try {
            if (cfg.async) {
                if (!spdlog::thread_pool())             // 只能初始化一次，否则旧 logger 的 weak_ptr 失效
                    spdlog::init_thread_pool(kQueueSize, kAsyncThreads);
                logger = std::make_shared<spdlog::async_logger>(
                    std::string("scchatpdf"), sinks.begin(), sinks.end(),
                    spdlog::thread_pool(), spdlog::async_overflow_policy::overrun_oldest);
            } else {
                logger = std::make_shared<spdlog::logger>(
                    std::string("scchatpdf"), sinks.begin(), sinks.end());
            }

            logger->set_pattern(kPattern);
            logger->set_level(toSpd(lv));
            logger->flush_on(spdlog::level::err);       // 只对 Error 以上强制落盘：warn 频繁，别每条都阻塞生产者
        } catch (...) {
            logger.reset();
            filePath.clear();
            active.store(false, std::memory_order_release);
            return;
        }

        level.store(lv, std::memory_order_release);
        active.store(true, std::memory_order_release);
    }

    void close() noexcept
    {
        std::shared_ptr<spdlog::logger> dying;
        {
            std::lock_guard<std::mutex> lk(mutex);
            active.store(false, std::memory_order_release);
            dying.swap(logger);
            level.store(LogLevel::Off, std::memory_order_relaxed);
            filePath.clear();
        }
        if (dying) {
            try { dying->flush(); } catch (...) {}
        }
    }
};

LoggerAdapter &LoggerAdapter::instance()
{
	static LoggerAdapter s_instance;    // C++11 magic static，首次调用线程安全
    return s_instance;
}

LoggerAdapter::LoggerAdapter() : d(std::make_unique<Impl>()) {}

LoggerAdapter::~LoggerAdapter()
{
    // 静态析构阶段只做最后 flush；Qt 钩子与线程池交给显式 shutdown()，不在此时碰 Qt 全局状态
    if (d)
        d->close();
    // 注：不在这里调 spdlog::shutdown()，避免与 spdlog 静态对象析构顺序打架
}

void LoggerAdapter::init(const LogConfig &config) noexcept
{
    d->open(config);

    if (config.captureQtMessages && !g_prevQtHandler && QCoreApplication::instance()) {
        g_prevQtHandler = qInstallMessageHandler(qtMessageBridge);
        d->captureQt = true;
    }

    if (initialized()) {
        write(LogLevel::Info, "Boot",
              QStringLiteral("scChatPdf %1 | Qt build %2 | runtime %3 | log %4")
                  .arg(QString::fromLatin1(SC_PDF_VERSION),
                       QString::fromLatin1(QT_VERSION_STR),
                       QString::fromLatin1(qVersion()),
                       logFilePath().isEmpty() ? QStringLiteral("<no file sink>") : logFilePath()));
    }
}

void LoggerAdapter::shutdown() noexcept
{
    if (g_prevQtHandler) {
        if (QCoreApplication::instance())
            qInstallMessageHandler(g_prevQtHandler);
        g_prevQtHandler = nullptr;
    }
    d->captureQt = false;

    d->close();

    // 本 DLL 只有这一个 logger 用线程池；shutdown 会 reset 线程池并 join
    // spdlog 的静态副本是按二进制隔离的，不会动到宿主自己的 spdlog
    try {
        spdlog::shutdown();
    } catch (...) {
    }
}

void LoggerAdapter::flush() noexcept
{
    std::shared_ptr<spdlog::logger> lg;
    {
        std::lock_guard<std::mutex> lk(d->mutex);
        lg = d->logger;
    }
    if (!lg)
        return;
    try { lg->flush(); } catch (...) {}
}

void LoggerAdapter::setLevel(LogLevel level) noexcept
{
    std::lock_guard<std::mutex> lk(d->mutex);
    d->applyLevelLocked(level);
}

LogLevel LoggerAdapter::level() const noexcept
{
    return d->level.load(std::memory_order_acquire);
}

bool LoggerAdapter::enabled(LogLevel level) const noexcept
{
    if (!d->active.load(std::memory_order_acquire))
        return false;                   // 未 init / 已 shutdown：宏一律不进 write
    return static_cast<int>(level) >= static_cast<int>(d->level.load(std::memory_order_relaxed));
}

bool LoggerAdapter::initialized() const noexcept
{
    return d->active.load(std::memory_order_acquire);
}

QString LoggerAdapter::logFilePath() const
{
    std::lock_guard<std::mutex> lk(d->mutex);
    return d->filePath;
}

void LoggerAdapter::write(LogLevel level, const char *tag, const QString &text) noexcept
{
    try {
        const QByteArray utf8 = text.toUtf8();
        writeUtf8(level, tag, utf8.constData(), static_cast<std::size_t>(utf8.size()));
    } catch (...) {
    }
}

void LoggerAdapter::write(LogLevel level, const char *tag, const std::string &utf8Body) noexcept
{
    writeUtf8(level, tag, utf8Body.data(), utf8Body.size());
}

void LoggerAdapter::write(LogLevel level, const char *tag, const char *utf8Body) noexcept
{
    if (!utf8Body)
        return;
    writeUtf8(level, tag, utf8Body, std::strlen(utf8Body));
}

void LoggerAdapter::writeUtf8(LogLevel level, const char *tag, const char *body, std::size_t len) noexcept
{
    if (!body || len == 0)
        return;

    std::shared_ptr<spdlog::logger> lg;
    {
        std::lock_guard<std::mutex> lk(d->mutex);
        lg = d->logger;                 // 取快照：shutdown 换指针不会踩到正在写的线程
    }
    if (!lg)
        return;

    try {
        lg->log(toSpd(level), "[{}] {}", tag ? tag : "app", std::string_view(body, len));
    } catch (...) {                      // 日志永远不许把异常抛回业务
    }
}

} // namespace scpdf