cmake_minimum_required(VERSION 3.16)

project(scChatPdf VERSION 1.3.0 LANGUAGES CXX)

# 工具链后缀：SDK 目录名与产物区分（qt65-mingw / qt65-msvc）
if(MSVC)
  set(SC_PDF_TOOLCHAIN_SUFFIX "msvc")
elseif(MINGW)
  set(SC_PDF_TOOLCHAIN_SUFFIX "mingw")
else()
  string(TOLOWER "${CMAKE_CXX_COMPILER_ID}" SC_PDF_TOOLCHAIN_SUFFIX)
endif()

# 一次配置产出一套。qt514 / qt515 / qt65 用三个独立 build 目录，
# 产物名从 Qt 版本推导，不在这里写死。

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC OFF)   # 无 .ui
set(CMAKE_AUTORCC OFF)

# 给 clangd / IDE 用，不影响构建产物
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release RelWithDebInfo MinSizeRel)
endif()

# Linux 上按 $ORIGIN 找同目录依赖，Windows 忽略
if(UNIX AND NOT APPLE)
  set(CMAKE_INSTALL_RPATH "$ORIGIN")
  set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)
endif()


# ------------------------------------------------------------------ 选项
set(SC_PDF_QT_MAJOR "AUTO" CACHE STRING "Qt 主版本：AUTO / 5 / 6")
set_property(CACHE SC_PDF_QT_MAJOR PROPERTY STRINGS AUTO 5 6)

set(SC_PDF_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin" CACHE PATH "DLL 输出目录")
set(SC_PDF_INSTALL_TO "" CACHE PATH "构建后把 DLL 额外拷到该目录（scChat 主程序目录）")
set(SC_PDF_ENGINE_INI "${CMAKE_CURRENT_SOURCE_DIR}/config/scChatPdf.ini" CACHE FILEPATH "引擎配置模板：产物目录没有 scChatPdf.ini 时拷一份（不覆盖已有配置）")

set(SC_POPPLER_ROOT "" CACHE PATH "poppler-qt 安装前缀（含 include/、lib/、bin/）")
set(SC_POPPLER_INCLUDE_DIR "" CACHE PATH "包含 poppler/ 的 include 根；留空自动探测")
set(SC_POPPLER_LIBRARY "" CACHE FILEPATH "poppler-qt 库文件；留空自动探测")

set(SC_PDF_MUPDF_ROOT "" CACHE PATH "MuPDF 安装前缀（含 include/、lib/）")
set(SC_PDF_MUPDF_INCLUDE_DIR "" CACHE PATH "包含 mupdf/fitz.h 的 include 根；留空自动探测")
set(SC_PDF_MUPDF_LIBRARY "" CACHE FILEPATH "MuPDF 库文件；留空自动探测")

set(SC_PDF_WKHTMLTOPDF "" CACHE FILEPATH "wkhtmltopdf 可执行文件，配置后随构建拷到产物目录")

option(SC_PDF_POPPLER_REQUIRED "找不到 poppler-qt 时中止配置" ON)
option(SC_PDF_MUPDF_REQUIRED   "找不到 MuPDF 时中止配置" OFF)
option(SC_PDF_RELEASE_PDB     "Release 也生成 PDB" ON)
option(SC_PDF_POPPLER_SHIM    "缺聚合头时生成 poppler/Poppler.h 转发头" ON)

# —— 内置日志：LoggerAdapter.cpp 是唯一 include spdlog 的 TU ——
option(SC_PDF_ENABLE_LOGGER   "编译内置 Logger（LoggerAdapter + 内置 spdlog）" ON)
set(SC_PDF_RELEASE_LOG_MIN_LEVEL "2" CACHE STRING "Release 编译期日志下限：0 全开 / 2 只留 Info 及以上")
set_property(CACHE SC_PDF_RELEASE_LOG_MIN_LEVEL PROPERTY STRINGS 0 1 2 3 4)

option(SC_PDF_COPY_POPPLER_RUNTIME "构建后把 poppler 运行时 DLL 拷到产物目录" ON)
option(SC_PDF_COPY_MUPDF_RUNTIME   "构建后把 MuPDF 运行时 DLL 拷到产物目录" ON)
option(SC_PDF_COPY_POPPLER_DATA    "构建后把 poppler-data 拷到产物目录 share/poppler（中文 CMap）" ON)
set(SC_PDF_POPPLER_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/poppler/poppler-data-0.4.12" CACHE PATH "poppler-data 解压目录（含 cMap/ cidToUnicode/ 等）")
set(SC_PDF_MINGW_RUNTIME_DIR "" CACHE PATH "MSVC 预设用：MinGW 的 libgcc/libstdc++/libwinpthread 所在 bin 目录（第三方 DLL 是 MinGW 编的）；留空自动找 Qt 的 mingw1120_64")
option(SC_PDF_STRICT_CONFORMANCE "MSVC 加 /permissive-（关闭私有扩展）" OFF)
option(SC_PDF_LTO "Release 启用 LTO" OFF)

set(SC_PDF_FONT_RESOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts" CACHE PATH "内置 OFL 中文字体目录（SCPDFSansSC/SerifSC，随 DLL 部署到 resources/fonts）")
file(TO_CMAKE_PATH "${SC_PDF_FONT_RESOURCE_DIR}" SCPDF_FONT_RESOURCE_DIR_CMAKE)

option(SC_PDF_BUILD_DLL    "构建 C API 动态库 scChatPdf" ON)
option(SC_PDF_BUILD_VIEWER "构建独立预览器 scChatPdfViewer（需 app/ 代码就绪）" ON)
option(SC_PDF_BUILD_TESTS  "构建 Qt 预览控件自动化测试（tests/，默认关闭）" OFF)
option(SC_PDF_DEPLOY_QT    "对 scChatPdfViewer 执行 windeployqt" OFF)

# —— v3 编辑 API（docs/EDIT_V3_PLAN.md）——
option(SC_PDF_ENABLE_EDIT "构建 v3 编辑 API（PdfEdit_*/PdfView_*；MuPDF 缺失时编为桩，统一返回 UNSUPPORTED）" ON)
option(SC_PDF_BUILD_SDK   "构建后生成 SDK 目录（include/lib/bin + scChatPdfConfig.cmake，供独立宿主项目消费，不入库）" ON)
set(SC_PDF_SDK_DIR "" CACHE PATH "SDK 输出目录；留空时用 <repo>/dist/scChatPdf-sdk-<qtSuffix>-<toolchain>")
option(SC_PDF_BUILD_ELECTRON_ADDON "构建 Electron N-API 插件并打包 Electron SDK（仅 Windows MSVC + Qt6）" OFF)
set(SC_PDF_NODE_INCLUDE_DIR "" CACHE PATH "Node 头文件目录（含 node_api.h）；留空自动探测 node-gyp 缓存")
set(SC_PDF_NODE_LIB "" CACHE FILEPATH "Node 导入库 node.lib；留空自动探测 node-gyp 缓存")
set(SC_PDF_ELECTRON_SDK_DIR "" CACHE PATH "Electron SDK 输出目录；留空时用 <repo>/dist/scpdf-sdk-electron-win-x64")


# ------------------------------------------------------------------ Qt
if(SC_PDF_QT_MAJOR STREQUAL "AUTO")
  if(Qt6_DIR)
    set(SC_PDF_QT_MAJOR 6)
  elseif(Qt5_DIR)
    set(SC_PDF_QT_MAJOR 5)
  else()
    find_package(Qt6 QUIET COMPONENTS Core Gui Widgets)
    if(Qt6_FOUND)
      set(SC_PDF_QT_MAJOR 6)
    else()
      find_package(Qt5 QUIET COMPONENTS Core Gui Widgets)
      if(Qt5_FOUND)
        set(SC_PDF_QT_MAJOR 5)
      else()
        message(FATAL_ERROR
          "CMAKE_PREFIX_PATH 下没找到 Qt6，也没找到 Qt5。\n"
          "  用 -DCMAKE_PREFIX_PATH=<Qt 前缀> 指定，例如 "
          "-DCMAKE_PREFIX_PATH=F:/Qt/5.15.2/msvc2019_64\n"
          "  同时装了多套 Qt 时建议显式 -DSC_PDF_QT_MAJOR=5 或 6")
      endif()
    endif()
  endif()
endif()

if(NOT SC_PDF_QT_MAJOR MATCHES "^[56]$")
  message(FATAL_ERROR "SC_PDF_QT_MAJOR 只能是 AUTO / 5 / 6，当前为 '${SC_PDF_QT_MAJOR}'")
endif()

find_package(Qt${SC_PDF_QT_MAJOR} QUIET COMPONENTS Core Gui Widgets)
if(NOT Qt${SC_PDF_QT_MAJOR}_FOUND)
  message(FATAL_ERROR
    "未找到 Qt${SC_PDF_QT_MAJOR}。\n"
    "  用 -DCMAKE_PREFIX_PATH=<Qt 前缀> 指定，例如 "
    "-DCMAKE_PREFIX_PATH=F:/Qt/5.15.2/msvc2019_64\n"
    "  也可以直接 -DQt${SC_PDF_QT_MAJOR}_DIR=<前缀>/lib/cmake/Qt${SC_PDF_QT_MAJOR}")
endif()

set(_qt_version "${Qt${SC_PDF_QT_MAJOR}_VERSION}")
string(REPLACE "." ";" _qt_parts "${_qt_version}")
list(GET _qt_parts 0 QT_V_MAJOR)
list(GET _qt_parts 1 QT_V_MINOR)

# 5.14 -> qt514，5.15 -> qt515，6.5 -> qt65
set(SC_PDF_QT_SUFFIX "qt${QT_V_MAJOR}${QT_V_MINOR}")
set(_qt_cmake_dir "${Qt${SC_PDF_QT_MAJOR}_DIR}")

# SDK 目录默认值（SC_PDF_BUILD_SDK=ON 且未显式指定时）
if(SC_PDF_BUILD_SDK AND NOT SC_PDF_SDK_DIR)
  set(SC_PDF_SDK_DIR "${PROJECT_SOURCE_DIR}/dist/scChatPdf-sdk-${SC_PDF_QT_SUFFIX}-${SC_PDF_TOOLCHAIN_SUFFIX}")
endif()
if(SC_PDF_BUILD_ELECTRON_ADDON AND NOT SC_PDF_ELECTRON_SDK_DIR)
  set(SC_PDF_ELECTRON_SDK_DIR "${PROJECT_SOURCE_DIR}/dist/scpdf-sdk-electron-win-x64")
endif()

# spdlog 的异步线程池用 std::thread；Linux/MinGW 需要 -pthread
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)


# ------------------------------------------------------------------ 内置中文字体资源（M5）
if(SC_PDF_ENABLE_EDIT)
  if(EXISTS "${SCPDF_FONT_RESOURCE_DIR_CMAKE}/SCPDFSansSC-Regular.ttf" AND
     EXISTS "${SCPDF_FONT_RESOURCE_DIR_CMAKE}/SCPDFSerifSC-Regular.ttf")
    message(STATUS "内置 OFL 中文字体: ${SCPDF_FONT_RESOURCE_DIR_CMAKE}")
  else()
    message(FATAL_ERROR
      "M5 内置中文字体缺失：${SCPDF_FONT_RESOURCE_DIR_CMAKE}\n"
      "  需要 SCPDFSansSC-Regular.ttf / SCPDFSerifSC-Regular.ttf（OFL，见 resources/fonts/OFL.txt）；"
      "可用 -DSC_PDF_FONT_RESOURCE_DIR=<目录> 指定。")
  endif()
endif()


# ------------------------------------------------------------------ 公共编译选项
# scpdf_core / DLL / exe 共用同一份，避免选项漂移
function(scpdf_apply_common_options target)
  if(MSVC)
    # 源码里有中文注释，缺 /utf-8 会按系统代码页解析并报 C4819
    # /Zc:__cplusplus 让 __cplusplus 报真实值（fmt/spdlog 的分支判断依赖它）
    target_compile_options(${target} PRIVATE /utf-8 /W4 /Zc:__cplusplus /bigobj)
    if(CMAKE_GENERATOR MATCHES "Visual Studio")
      target_compile_options(${target} PRIVATE /MP)   # VS 下并行编译；Ninja 自身并行，不加
    endif()
    if(SC_PDF_STRICT_CONFORMANCE)
      target_compile_options(${target} PRIVATE /permissive-)
    endif()
    if(SC_PDF_RELEASE_PDB)
      target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:/Zi>)
      target_link_options(${target} PRIVATE $<$<CONFIG:Release>:/DEBUG>)
    endif()
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra)
  endif()
endfunction()


# ------------------------------------------------------------------ poppler-qt
set(_pop_inc)
set(_pop_lib)
set(_pop_link_dirs)

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(PC_POPPLER QUIET "poppler-qt${QT_V_MAJOR}")
  if(PC_POPPLER_FOUND)
    set(_pop_inc      ${PC_POPPLER_INCLUDE_DIRS})
    set(_pop_link_dirs ${PC_POPPLER_LIBRARY_DIRS})
    set(_pop_lib      ${PC_POPPLER_LINK_LIBRARIES})
  endif()
endif()

if(NOT _pop_inc)
  # 上面把 SC_POPPLER_INCLUDE_DIR 声明成了空 CACHE 变量，find_path 会把它当成“已赋值”直接跳过，
  # 所以空串时先 unset 掉 CACHE，让它真的去搜
  if(SC_POPPLER_INCLUDE_DIR STREQUAL "")
    unset(SC_POPPLER_INCLUDE_DIR CACHE)
  endif()
  find_path(SC_POPPLER_INCLUDE_DIR
    NAMES poppler/Poppler.h
    HINTS ${SC_POPPLER_ROOT} ${SC_POPPLER_ROOT}/include
    PATH_SUFFIXES "" poppler/qt${QT_V_MAJOR} include/poppler/qt${QT_V_MAJOR})
endif()

# 官方头是 poppler-qt5.h / poppler-qt6.h，源码写的是 <poppler/Poppler.h>
if(NOT SC_POPPLER_INCLUDE_DIR)
  find_path(SC_POPPLER_OFFICIAL_INCLUDE_DIR
    NAMES poppler-qt${QT_V_MAJOR}.h
    HINTS ${SC_POPPLER_ROOT} ${SC_POPPLER_ROOT}/include
    PATH_SUFFIXES "poppler/qt${QT_V_MAJOR}" "include/poppler/qt${QT_V_MAJOR}" ".")
endif()

if(NOT _pop_lib)
  if(SC_POPPLER_LIBRARY STREQUAL "")
    unset(SC_POPPLER_LIBRARY CACHE)
  endif()
  find_library(SC_POPPLER_LIBRARY
    NAMES poppler-qt${QT_V_MAJOR}
    HINTS ${SC_POPPLER_ROOT} ${SC_POPPLER_ROOT}/lib ${SC_POPPLER_ROOT}/lib64
    PATH_SUFFIXES "" lib)
endif()

set(_pop_missing "")
if(NOT _pop_inc AND NOT SC_POPPLER_INCLUDE_DIR AND NOT SC_POPPLER_OFFICIAL_INCLUDE_DIR)
  string(APPEND _pop_missing "header ")
endif()
if(NOT _pop_lib AND NOT SC_POPPLER_LIBRARY)
  string(APPEND _pop_missing "lib ")
endif()

# MSVC 吃不掉 MinGW 的 .dll.a，提前给出人话
if(MSVC AND SC_POPPLER_LIBRARY MATCHES "\\.dll\\.a$")
  message(FATAL_ERROR
    "SC_POPPLER_LIBRARY 指向 MinGW 导入库：${SC_POPPLER_LIBRARY}\n"
    "  MSVC 只能链 .lib，请换 MSVC 构建的 poppler-qt。")
endif()

if(_pop_missing AND SC_PDF_POPPLER_REQUIRED)
  message(FATAL_ERROR
    "poppler-qt${QT_V_MAJOR} 不完整（缺 ${_pop_missing}）。\n"
    "  接入方式（三选一）：\n"
    "   1) 预编译包/自编译，然后 -DSC_POPPLER_ROOT=<前缀，含 include/ lib/ bin/>\n"
    "   2) 分开指定 -DSC_POPPLER_INCLUDE_DIR=<含 poppler-qt${QT_V_MAJOR}.h 的目录> "
    "-DSC_POPPLER_LIBRARY=<poppler-qt${QT_V_MAJOR}.lib>\n"
    "   3) vcpkg：-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake "
    "-DVCPKG_TARGET_TRIPLET=x64-windows，"
    "再把 installed/x64-windows 传给 -DSC_POPPLER_ROOT（需该 port 带 Qt 绑定）\n"
    "  只想先验证工程结构可加 -DSC_PDF_POPPLER_REQUIRED=OFF")
elseif(_pop_missing)
  message(WARNING "poppler-qt${QT_V_MAJOR} 未找到，链接阶段会失败")
endif()

set(_shim_root "")
if(NOT _pop_inc AND NOT SC_POPPLER_INCLUDE_DIR AND SC_POPPLER_OFFICIAL_INCLUDE_DIR)
  if(SC_PDF_POPPLER_SHIM)
    set(_shim_root "${CMAKE_BINARY_DIR}/generated/poppler-shim")
    file(MAKE_DIRECTORY "${_shim_root}/poppler")
    file(WRITE "${_shim_root}/poppler/Poppler.h"
"// 构建期生成，勿提交。源码固定写 <poppler/Poppler.h>，此处转到官方头。
#pragma once
#include <poppler-qt${QT_V_MAJOR}.h>
")
    set(SC_POPPLER_INCLUDE_DIR "${_shim_root}")
  else()
    message(FATAL_ERROR "只找到 poppler-qt${QT_V_MAJOR}.h，未找到 poppler/Poppler.h，且转发生成已关闭")
  endif()
endif()

# 运行时 DLL 一般躺在 lib 同级 bin 下
set(_pop_lib_dir "")
if(SC_POPPLER_LIBRARY)
  get_filename_component(_pop_lib_dir "${SC_POPPLER_LIBRARY}" DIRECTORY)
endif()

set(_poppler_ok FALSE)
if(NOT _pop_missing)
  set(_poppler_ok TRUE)
endif()


# ------------------------------------------------------------------ MuPDF
if(NOT SC_PDF_MUPDF_INCLUDE_DIR)
  if(SC_PDF_MUPDF_INCLUDE_DIR STREQUAL "")
    unset(SC_PDF_MUPDF_INCLUDE_DIR CACHE)
  endif()
  find_path(SC_PDF_MUPDF_INCLUDE_DIR
    NAMES mupdf/fitz.h
    HINTS ${SC_PDF_MUPDF_ROOT} ${SC_PDF_MUPDF_ROOT}/include
  )
endif()

if(NOT SC_PDF_MUPDF_LIBRARY)
  if(SC_PDF_MUPDF_LIBRARY STREQUAL "")
    unset(SC_PDF_MUPDF_LIBRARY CACHE)
  endif()
  find_library(SC_PDF_MUPDF_LIBRARY
    NAMES mupdf libmupdf mupdf_64
    HINTS ${SC_PDF_MUPDF_ROOT} ${SC_PDF_MUPDF_ROOT}/lib ${SC_PDF_MUPDF_ROOT}/lib64
    PATH_SUFFIXES "" lib
  )
endif()

set(_mupdf_ok FALSE)
if(SC_PDF_MUPDF_INCLUDE_DIR AND SC_PDF_MUPDF_LIBRARY)
  set(_mupdf_ok TRUE)
endif()

if(NOT _mupdf_ok AND SC_PDF_MUPDF_REQUIRED)
  message(FATAL_ERROR
    "MuPDF 不完整（include=${SC_PDF_MUPDF_INCLUDE_DIR} lib=${SC_PDF_MUPDF_LIBRARY}）。\n"
    "  用 -DSC_PDF_MUPDF_ROOT=<前缀，含 include/ lib/> 指定，"
    "或 -DSC_PDF_MUPDF_INCLUDE_DIR=... -DSC_PDF_MUPDF_LIBRARY=...")
elseif(NOT _mupdf_ok)
  message(WARNING "MuPDF 未找到，跳过 muPDF 引擎（-DSC_PDF_MUPDF_ROOT=<前缀> 指定）")
endif()


# ------------------------------------------------------------------ 内置日志自检
if(SC_PDF_ENABLE_LOGGER)
  set(_logger_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/Logger")
  if(NOT EXISTS "${_logger_dir}/LoggerAdapter.cpp")
    message(FATAL_ERROR "SC_PDF_ENABLE_LOGGER=ON，但 ${_logger_dir}/LoggerAdapter.cpp 不存在")
  endif()
  if(NOT EXISTS "${_logger_dir}/resource/spdlog/spdlog.h")
    message(FATAL_ERROR "内置 spdlog 头缺失：${_logger_dir}/resource/spdlog/spdlog.h")
  endif()
endif()


# ------------------------------------------------------------------ 构建后部署（函数）
# add_custom_command(TARGET ...) 只能在创建目标的那个目录里注册：
# scChatPdf 在 src/、scChatPdfViewer 在 app/ 里 add_library/add_executable，
# 所以这里定义成函数，由这两个子目录的 CMakeLists 在目标创建后调用。
function(scpdf_register_deploy target)
  set(_deploy_dests "$<TARGET_FILE_DIR:${target}>")
  if(SC_PDF_INSTALL_TO)
    list(APPEND _deploy_dests "${SC_PDF_INSTALL_TO}")
  endif()

  # 主目标 = 第一个存在的产物（DLL 优先，没有 DLL 时才是 viewer）
  set(_is_primary FALSE)
  if(target STREQUAL "scChatPdf")
    set(_is_primary TRUE)
  elseif(target STREQUAL "scChatPdfViewer" AND NOT TARGET scChatPdf)
    set(_is_primary TRUE)
  endif()

  if(_is_primary)
    if(SC_PDF_WKHTMLTOPDF)
      if(EXISTS "${SC_PDF_WKHTMLTOPDF}")
        # findWkBinary() 走 QCoreApplication::applicationDirPath()，即宿主 exe 目录
        foreach(_dst IN LISTS _deploy_dests)
          add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${SC_PDF_WKHTMLTOPDF}" "${_dst}"
            COMMENT "同步 wkhtmltopdf 到 ${_dst}")
        endforeach()
      else()
        message(WARNING "SC_PDF_WKHTMLTOPDF 指向的文件不存在：${SC_PDF_WKHTMLTOPDF}")
      endif()
    endif()

    if(EXISTS "${SCPDF_FONT_RESOURCE_DIR_CMAKE}/SCPDFSansSC-Regular.ttf")
      foreach(_dst IN LISTS _deploy_dests)
        add_custom_command(TARGET ${target} POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E make_directory "${_dst}/resources/fonts"
          COMMAND ${CMAKE_COMMAND} -E copy_directory
                  "${SCPDF_FONT_RESOURCE_DIR_CMAKE}" "${_dst}/resources/fonts"
          COMMENT "同步内置 OFL 中文字体到 ${_dst}/resources/fonts")
      endforeach()
    else()
      message(WARNING "内置中文字体目录不存在，M5 文本框/水印运行时会缺字体：${SCPDF_FONT_RESOURCE_DIR_CMAKE}")
    endif()

    if(WIN32)
      # 候选列表按优先级收集：poppler 本体 → poppler 依赖 → mupdf；
      # 最后按文件名去重（同名的 freetype/jpeg/openjp2 DLL 在两边都有，只保留先出现的）
      set(_runtime_dll_candidates "")
      set(_runtime_dlls "")
      set(_runtime_dll_names "")
      set(_runtime_dll_source "")

      if(SC_PDF_COPY_POPPLER_RUNTIME AND _pop_lib_dir)
        get_filename_component(_pop_prefix "${_pop_lib_dir}" DIRECTORY)
        file(GLOB _pop_dlls "${_pop_lib_dir}/*.dll" "${_pop_prefix}/bin/*.dll")
        if(_pop_dlls)
          list(APPEND _runtime_dll_candidates ${_pop_dlls})
          set(_runtime_dll_source "${_runtime_dll_source} poppler")
        else()
          message(WARNING "SC_POPPLER_LIBRARY 同目录及 ../bin 下没找到 DLL，运行时会缺依赖")
        endif()

        # poppler 依赖的第三方运行时（freetype / jpeg / openjp2 / zlib）
        get_filename_component(_pop_parent "${_pop_prefix}" DIRECTORY)
        if(MSVC)
          set(_pop_deps_bin "${_pop_parent}/deps-msvc/bin")
        else()
          set(_pop_deps_bin "${_pop_parent}/deps/bin")
        endif()
        file(GLOB _pop_extra_dlls "${_pop_deps_bin}/*.dll")
        if(_pop_extra_dlls)
          list(APPEND _runtime_dll_candidates ${_pop_extra_dlls})
          set(_runtime_dll_source "${_runtime_dll_source} poppler-deps")
        else()
          message(WARNING "poppler 第三方运行时目录没找到 DLL：${_pop_deps_bin}")
        endif()
      endif()

      if(SC_PDF_COPY_MUPDF_RUNTIME AND _mupdf_ok AND SC_PDF_MUPDF_LIBRARY)
        get_filename_component(_mupdf_lib_dir "${SC_PDF_MUPDF_LIBRARY}" DIRECTORY)
        get_filename_component(_mupdf_prefix "${_mupdf_lib_dir}" DIRECTORY)
        file(GLOB _mupdf_dlls "${_mupdf_lib_dir}/*.dll" "${_mupdf_prefix}/bin/*.dll")
        if(_mupdf_dlls)
          list(APPEND _runtime_dll_candidates ${_mupdf_dlls})
          set(_runtime_dll_source "${_runtime_dll_source} mupdf")
        else()
          message(WARNING "MuPDF 前缀下没找到运行时 DLL：${_mupdf_prefix}/bin")
        endif()
      endif()

      foreach(_f IN LISTS _runtime_dll_candidates)
        get_filename_component(_fname "${_f}" NAME)
        if(NOT _fname IN_LIST _runtime_dll_names)
          list(APPEND _runtime_dlls "${_f}")
          list(APPEND _runtime_dll_names "${_fname}")
        endif()
      endforeach()

      # poppler-qt5 还依赖 Qt5Xml，windeployqt 不扫描第三方 DLL，这里从 Qt bin 补上
      if(QT_V_MAJOR EQUAL 5)
        get_filename_component(_qt_runtime_bin "${_qt_cmake_dir}/../../../bin" ABSOLUTE)
        if(EXISTS "${_qt_runtime_bin}/Qt5Xml.dll")
          list(APPEND _runtime_dlls "${_qt_runtime_bin}/Qt5Xml.dll")
          list(APPEND _runtime_dll_names "Qt5Xml.dll")
        endif()
      endif()

      # MSVC 构建：第三方依赖 DLL（freetype/harfbuzz/graphite2/openjp2…）是 MinGW 编的，
      # windeployqt 只带 MSVC 运行库，这三个 MinGW 运行时需要手动补齐
      if(MSVC)
        set(_mingw_rt_dir "${SC_PDF_MINGW_RUNTIME_DIR}")
        if(NOT _mingw_rt_dir)
          foreach(_hint "F:/Apps/QT/Tools/mingw1120_64/bin")
            if(EXISTS "${_hint}/libgcc_s_seh-1.dll")
              set(_mingw_rt_dir "${_hint}")
              break()
            endif()
          endforeach()
        endif()
        if(_mingw_rt_dir)
          foreach(_rt libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll)
            if(EXISTS "${_mingw_rt_dir}/${_rt}" AND NOT _rt IN_LIST _runtime_dll_names)
              list(APPEND _runtime_dlls "${_mingw_rt_dir}/${_rt}")
              list(APPEND _runtime_dll_names "${_rt}")
            endif()
          endforeach()
        else()
          message(WARNING "SC_PDF_MINGW_RUNTIME_DIR 未配置且没找到 mingw1120_64，第三方 DLL 所需的 libgcc/libstdc++ 未部署")
        endif()
      endif()

      if(_runtime_dlls)
        foreach(_dst IN LISTS _deploy_dests)
          add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_dst}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_runtime_dlls} "${_dst}"
            COMMENT "同步引擎运行时 DLL 到 ${_dst}（${_runtime_dll_source}）")
        endforeach()
      endif()

      # poppler-data：Windows 下 poppler 从 poppler 所在目录的 ../share/poppler 找 CMap
      if(SC_PDF_COPY_POPPLER_DATA)
        if(EXISTS "${SC_PDF_POPPLER_DATA_DIR}/cMap" AND EXISTS "${SC_PDF_POPPLER_DATA_DIR}/unicodeMap")
          foreach(_dst IN LISTS _deploy_dests)
            add_custom_command(TARGET ${target} POST_BUILD
              COMMAND ${CMAKE_COMMAND} -E make_directory "${_dst}/share/poppler"
              COMMENT "同步 poppler-data 到 ${_dst}/share/poppler"
              COMMAND ${CMAKE_COMMAND} -E copy_directory
                      "${SC_PDF_POPPLER_DATA_DIR}/cMap" "${_dst}/share/poppler/cMap"
              COMMAND ${CMAKE_COMMAND} -E copy_directory
                      "${SC_PDF_POPPLER_DATA_DIR}/cidToUnicode" "${_dst}/share/poppler/cidToUnicode"
              COMMAND ${CMAKE_COMMAND} -E copy_directory
                      "${SC_PDF_POPPLER_DATA_DIR}/nameToUnicode" "${_dst}/share/poppler/nameToUnicode"
              COMMAND ${CMAKE_COMMAND} -E copy_directory
                      "${SC_PDF_POPPLER_DATA_DIR}/unicodeMap" "${_dst}/share/poppler/unicodeMap")
          endforeach()
        else()
          message(WARNING "SC_PDF_POPPLER_DATA_DIR 下没有 cMap/unicodeMap，跳过 poppler-data 部署：${SC_PDF_POPPLER_DATA_DIR}")
        endif()
      endif()

      # 引擎配置模板 scChatPdf.ini：只在产物目录还没有时放一份，用户改过的不会被覆盖
      if(SC_PDF_ENGINE_INI AND EXISTS "${SC_PDF_ENGINE_INI}")
        foreach(_dst IN LISTS _deploy_dests)
          add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                    "-DSRC=${SC_PDF_ENGINE_INI}"
                    "-DDST=${_dst}/scChatPdf.ini"
                    -P "${PROJECT_SOURCE_DIR}/cmake/copy_if_absent.cmake"
            COMMENT "放置默认 scChatPdf.ini（若产物目录不存在）")
        endforeach()
      endif()
    endif()
  endif()

  # 可选：windeployqt 给 viewer 部署 Qt 运行时
  if(SC_PDF_DEPLOY_QT AND WIN32 AND target STREQUAL "scChatPdfViewer")
    get_filename_component(_qt_bin_dir "${_qt_cmake_dir}/../../../bin" ABSOLUTE)
    find_program(SC_PDF_WINDEPLOYQT NAMES windeployqt windeployqt.exe
      HINTS "${_qt_bin_dir}")
    if(SC_PDF_WINDEPLOYQT)
      add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${SC_PDF_WINDEPLOYQT}" --no-translations --compiler-runtime
                "$<TARGET_FILE:${target}>"
        COMMENT "windeployqt 部署 Qt 运行时")
    else()
      message(WARNING "未找到 windeployqt，跳过 Qt 运行时部署")
    endif()
  endif()

  if(SC_PDF_INSTALL_TO)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${SC_PDF_INSTALL_TO}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "$<TARGET_FILE:${target}>" "${SC_PDF_INSTALL_TO}"
      COMMENT "部署 ${target} 到 ${SC_PDF_INSTALL_TO}")
    if(MSVC)
      add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_PDB_FILE:${target}>" "${SC_PDF_INSTALL_TO}"
        COMMENT "部署 ${target} PDB 到 ${SC_PDF_INSTALL_TO}")
    endif()
  endif()
endfunction()


# ------------------------------------------------------------------ 子目录
add_subdirectory(src)

if(SC_PDF_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
  add_subdirectory(tests)
endif()

if(SC_PDF_BUILD_VIEWER)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/app/main.cpp")
    add_subdirectory(app)
  else()
    message(WARNING "app/main.cpp 不存在，跳过 scChatPdfViewer（SC_PDF_BUILD_VIEWER=OFF 可关闭该提示）")
  endif()
endif()

# Electron N-API 插件（M3 原型，仅 Windows MSVC + Qt6）
if(SC_PDF_BUILD_ELECTRON_ADDON)
  add_subdirectory(sdk/electron)
endif()

# LTO 对所有产物统一生效
if(SC_PDF_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _ipo_ok OUTPUT _ipo_msg)
  if(_ipo_ok)
    foreach(_t scpdf_core scChatPdf scChatPdfViewer)
      if(TARGET ${_t})
        set_target_properties(${_t} PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
      endif()
    endforeach()
  else()
    message(WARNING "LTO 不可用：${_ipo_msg}")
  endif()
endif()


# 构建后部署：scpdf_register_deploy() 定义在“子目录”一节之前，
# 由 src/、app/ 的 CMakeLists 在创建目标后各自调用
# （add_custom_command(TARGET ...) 只能挂在创建目标的那个目录里）。

include(GNUInstallDirs)
if(TARGET scChatPdf)
  install(TARGETS scChatPdf
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
if(TARGET scChatPdfViewer)
  install(TARGETS scChatPdfViewer
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
install(FILES include/scChatPdfApi.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})


message(STATUS "")
message(STATUS "scChatPdf ${PROJECT_VERSION}")
message(STATUS "  Qt        ${QT_V_MAJOR}.${QT_V_MINOR}  ${_qt_cmake_dir}")
message(STATUS "  targets   scpdf_core + scChatPdf_${SC_PDF_QT_SUFFIX} + scChatPdfViewer_${SC_PDF_QT_SUFFIX}")
message(STATUS "  build     DLL=${SC_PDF_BUILD_DLL}  VIEWER=${SC_PDF_BUILD_VIEWER}")
message(STATUS "  output    ${SC_PDF_OUTPUT_DIR}/<config>")
message(STATUS "  std       C++${CMAKE_CXX_STANDARD}  ${CMAKE_CXX_COMPILER_ID}")
if(_pop_lib)
  message(STATUS "  poppler   ${_pop_lib}")
elseif(SC_POPPLER_LIBRARY)
  message(STATUS "  poppler   ${SC_POPPLER_LIBRARY}")
else()
  message(STATUS "  poppler   <未找到>")
endif()
if(_mupdf_ok)
  message(STATUS "  mupdf     ${SC_PDF_MUPDF_LIBRARY}")
else()
  message(STATUS "  mupdf     <未找到，已跳过>")
endif()
if(_shim_root)
  message(STATUS "  shim      ${_shim_root}")
endif()
if(SC_PDF_ENABLE_LOGGER)
  message(STATUS "  logger    ON  spdlog ${_logger_dir}/resource  Release>=${SC_PDF_RELEASE_LOG_MIN_LEVEL}")
else()
  message(STATUS "  logger    OFF")
endif()
if(SC_PDF_DEPLOY_QT)
  message(STATUS "  deployqt  ON")
endif()
if(SC_PDF_INSTALL_TO)
  message(STATUS "  deploy    ${SC_PDF_INSTALL_TO}")
endif()
message(STATUS "")
