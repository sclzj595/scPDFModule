#ifndef PDF_LOGGER_ADAPTER_H
#define PDF_LOGGER_ADAPTER_H

#include "LoggerLevel.h"

#include <QString>

#include <cstddef>
#include <memory>
#include <string>

namespace scpdf {


struct LogConfig {
	std::string logDir;                     // 空：SCCHAT_PDF_LOG_DIR → AppLocalDataLocation/logs
    std::string filePrefix;                 // 空：scChatPdf_qt<主><次>
	size_t maxFileBytes = 5u * 1024 * 1024;
	size_t maxFiles = 3;
	LogLevel level = LogLevel::Info;	
	bool async = true;                      // 异步 + overrun_oldest：UI 线程永不等日志
    bool captureQtMessages = false;         // 接管 qDebug/qWarning，先链给原处理器
};


class LoggerAdapter {
public:
	// 全局嘛 直接给单例
	static LoggerAdapter &instance();

	void init(const LogConfig &config) noexcept;
	void shutdown() noexcept;
	void flush() noexcept;

	// 配置
	void setLevel(LogLevel level) noexcept;
	LogLevel level() const noexcept;
	bool enabled(LogLevel level) const noexcept;
	bool initialized() const noexcept;
    QString logFilePath() const;                   // 空 = 已降级为不落盘

	// 三个重载只为了让 QString / std::string / 字面量都能直接进宏，且互不歧义
    void write(LogLevel level, const char *tag, const QString &text) noexcept;
    void write(LogLevel level, const char *tag, const std::string &utf8Body) noexcept;
    void write(LogLevel level, const char *tag, const char *utf8Body) noexcept;
    
private:
    LoggerAdapter();
    ~LoggerAdapter();                              // pimpl 不完整类型：析构必须 out-of-line
    LoggerAdapter(const LoggerAdapter &) = delete;
    LoggerAdapter &operator=(const LoggerAdapter &) = delete;

	void writeUtf8(LogLevel level, const char *tag, const char *utf8Body, std::size_t len) noexcept;

	struct Impl;
	std::unique_ptr<Impl> d;
};

} // namespace scpdf

// 环境条件 
// 条件为0 __VA_ARGS__ 为空  整段不求值  QString 拼接 临时分配不生效
#ifndef SCPDF_LOG_MIN_LEVEL
#define SCPDF_LOG_MIN_LEVEL 0	 // 0 全开  release 就提升到2
#endif

#define SCPDF_LOG_AT(level, tag, expr)                                          \
    do {                                                                        \
        if (static_cast<int>(level) >= (SCPDF_LOG_MIN_LEVEL)) {                 \
            ::scpdf::LoggerAdapter &_scLog = ::scpdf::LoggerAdapter::instance();\
            const ::scpdf::LogLevel _scLv = (level);                            \
            if (_scLog.enabled(_scLv))                                          \
                _scLog.write(_scLv, (tag), (expr));                             \
        }                                                                       \
    } while (0)

#define SCPDF_LOGT(tag, expr) SCPDF_LOG_AT(::scpdf::LogLevel::Trace, tag, expr)
#define SCPDF_LOGD(tag, expr) SCPDF_LOG_AT(::scpdf::LogLevel::Debug, tag, expr)
#define SCPDF_LOGI(tag, expr) SCPDF_LOG_AT(::scpdf::LogLevel::Info, tag, expr)
#define SCPDF_LOGW(tag, expr) SCPDF_LOG_AT(::scpdf::LogLevel::Warning, tag, expr)
#define SCPDF_LOGE(tag, expr) SCPDF_LOG_AT(::scpdf::LogLevel::Error, tag, expr)
#define SCPDF_LOGC(tag, expr) SCPDF_LOG_AT(::scpdf::LogLevel::Critical, tag, expr)

#endif // PDF_LOGGER_ADAPTER_H