# Electron N-API 插件 scpdf_addon（M3 原型）
# 仅支持 Windows x64 + MSVC 2019 + Qt6（qt65-msvc 预设）；依赖 Node 头文件与 node.lib。
# 可用 -DSC_PDF_NODE_INCLUDE_DIR=<...>/include/node -DSC_PDF_NODE_LIB=<...>/node.lib 显式指定，
# 留空时自动探测 %LOCALAPPDATA%/node-gyp/Cache/<version>/ 下的缓存头与 x64/node.lib。

if(NOT WIN32 OR NOT MSVC OR NOT "${QT_V_MAJOR}" STREQUAL "6")
  message(FATAL_ERROR "SC_PDF_BUILD_ELECTRON_ADDON 仅支持 Windows MSVC + Qt6（如 qt65-msvc 预设）")
endif()

if(NOT SC_PDF_NODE_INCLUDE_DIR OR NOT SC_PDF_NODE_LIB)
  file(GLOB _node_cache_roots LIST_DIRECTORIES true "$ENV{LOCALAPPDATA}/node-gyp/Cache/*")
  list(SORT _node_cache_roots ORDER DESCENDING)
  foreach(_root IN LISTS _node_cache_roots)
    if(NOT SC_PDF_NODE_INCLUDE_DIR AND EXISTS "${_root}/include/node/node_api.h")
      set(SC_PDF_NODE_INCLUDE_DIR "${_root}/include/node")
    endif()
    if(NOT SC_PDF_NODE_LIB AND EXISTS "${_root}/x64/node.lib")
      set(SC_PDF_NODE_LIB "${_root}/x64/node.lib")
    endif()
  endforeach()
endif()

if(NOT SC_PDF_NODE_INCLUDE_DIR OR NOT EXISTS "${SC_PDF_NODE_INCLUDE_DIR}/node_api.h")
  message(FATAL_ERROR
    "找不到 Node 头文件（node_api.h）。\n"
    "  1) 先执行 npx node-gyp install 或下载对应版本 Node headers；\n"
    "  2) 再传 -DSC_PDF_NODE_INCLUDE_DIR=<...>/include/node -DSC_PDF_NODE_LIB=<...>/node.lib")
endif()
if(NOT SC_PDF_NODE_LIB OR NOT EXISTS "${SC_PDF_NODE_LIB}")
  message(FATAL_ERROR "找不到 Node 导入库 node.lib，请传 -DSC_PDF_NODE_LIB=<...>/x64/node.lib")
endif()

message(STATUS "Electron addon: node include=${SC_PDF_NODE_INCLUDE_DIR}, lib=${SC_PDF_NODE_LIB}")

add_library(scpdf_addon MODULE
  addon/scpdf_addon.cpp
  # Windows 延迟加载钩子：node.lib 导入表指向 node.exe，Electron 下需重定向到当前进程镜像
  # （node-gyp 默认编译到每个原生插件里的 win_delay_load_hook.cc）
  addon/win_delay_load_hook.cc
)
target_include_directories(scpdf_addon PRIVATE
  "${SC_PDF_NODE_INCLUDE_DIR}"
  "${PROJECT_SOURCE_DIR}/include"
)
target_compile_definitions(scpdf_addon PRIVATE
  NODE_GYP_MODULE_NAME=scpdf_addon
  HOST_BINARY="node.exe"
)
target_link_libraries(scpdf_addon PRIVATE scChatPdf "${SC_PDF_NODE_LIB}" delayimp)
if(MSVC)
  # node.lib 的全部导入改为延迟加载，由 win_delay_load_hook 解析到宿主进程（Node / Electron 通用）
  target_link_options(scpdf_addon PRIVATE "/DELAYLOAD:node.exe" "/IGNORE:4199")
endif()

set_target_properties(scpdf_addon PROPERTIES
  PREFIX ""
  SUFFIX ".node"
  OUTPUT_NAME "scpdf_addon"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/electron-addon"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/electron-addon"
)

scpdf_apply_common_options(scpdf_addon)

get_filename_component(_qt_bin_dir "${_qt_cmake_dir}/../../../bin" ABSOLUTE)

add_custom_command(TARGET scpdf_addon POST_BUILD
  COMMAND ${CMAKE_COMMAND}
          "-DSDK_DIR=${SC_PDF_ELECTRON_SDK_DIR}"
          "-DPROJECT_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
          "-DADDON_FILE=$<TARGET_FILE:scpdf_addon>"
          "-DDLL_FILE=$<TARGET_FILE:scChatPdf>"
          "-DIMPLIB_FILE=$<TARGET_LINKER_FILE:scChatPdf>"
          "-DOUTPUT_DIR=${SC_PDF_OUTPUT_DIR}"
          "-DQT_BIN_DIR=${_qt_bin_dir}"
          "-DCONFIG_FILE=${CMAKE_BINARY_DIR}/sdk/scChatPdfConfig.cmake"
          "-DCONFIG_VERSION_FILE=${CMAKE_BINARY_DIR}/sdk/scChatPdfConfigVersion.cmake"
          "-DFONT_DIR=${SCPDF_FONT_RESOURCE_DIR_CMAKE}"
          -P "${PROJECT_SOURCE_DIR}/cmake/package_electron_sdk.cmake"
  COMMENT "打包 Electron SDK 到 ${SC_PDF_ELECTRON_SDK_DIR}")
