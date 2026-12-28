#ifndef PDF_LOGGER_LEVEL_H
#define PDF_LOGGER_LEVEL_H

namespace scpdf {
    enum class LogLevel : int {
        Trace    = 0,
    	Debug    = 1,
    	Info     = 2,
    	Warning  = 3,
    	Warn     = Warning,     // 兼容 spdlog 的写法；switch 里不要再单独列 case
    	Error    = 4,
    	Critical = 5,
    	Off      = 6
    };

	inline int logLevelToOrdinal(LogLevel lv) noexcept { return static_cast<int>(lv); }
} // namespace scpdf

#endif // PDF_LOGGER_LEVEL_H
