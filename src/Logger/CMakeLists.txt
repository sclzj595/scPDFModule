# 内置日志（LoggerAdapter.cpp 是唯一 include spdlog 的 TU）
set(_logger_dir "${CMAKE_CURRENT_SOURCE_DIR}")

target_sources(scpdf_core PRIVATE
  LoggerAdapter.cpp
  LoggerAdapter.h
  LoggerLevel.h
)

target_include_directories(scpdf_core PRIVATE ${_logger_dir})
# 第三方头按系统头处理，别让 /W4 把 spdlog/fmt 的告警算到我们账上
target_include_directories(scpdf_core SYSTEM PRIVATE "${_logger_dir}/resource")

# Release 把 trace/debug 的调用点整体裁掉，Debug 全开；头里的宏也要用，所以 PUBLIC
target_compile_definitions(scpdf_core PUBLIC
  "SCPDF_LOG_MIN_LEVEL=$<IF:$<CONFIG:Release>,${SC_PDF_RELEASE_LOG_MIN_LEVEL},0>"
  SCPDF_ENABLE_LOGGER=1
)

# spdlog/fmt 的模板噪音集中在这一个 TU，按第三方头收拾
if(MSVC)
  set_source_files_properties("${_logger_dir}/LoggerAdapter.cpp" PROPERTIES
    COMPILE_OPTIONS "/wd4127;/wd4456;/wd4457;/wd4458;/wd4459")
endif()

if(WIN32)
  # 中文用户名/中文目录：filename_t 必须是 wstring，否则 _fsopen 按 ANSI 打开失败
  # 只影响这一个 TU，避免误伤其它编译器/平台的 ODR
  set_source_files_properties("${_logger_dir}/LoggerAdapter.cpp" PROPERTIES
    COMPILE_DEFINITIONS "SPDLOG_WCHAR_FILENAMES")
endif()
