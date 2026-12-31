# 打包 Qt/原生宿主 SDK 目录（头文件 + 导入库 + DLL + 引擎/Qt 运行时 + poppler-data + ini + CMake 配置）
# 由 src/CMakeLists.txt 的 scChatPdf POST_BUILD 调用；只清理自己管理的子目录，不删 SDK_DIR 下其它文件。
#
# 输入变量：
#   SDK_DIR             目标 SDK 目录
#   INCLUDE_SOURCE_DIR  源码 include/ 目录
#   DLL_FILE            主 DLL 完整路径
#   IMPLIB_FILE         导入库完整路径
#   DLL_NAME            主 DLL 文件名
#   IMPLIB_NAME         导入库文件名
#   OUTPUT_DIR          构建产物目录（含运行时 DLL / share / scChatPdf.ini）
#   CONFIG_FILE         scChatPdfConfig.cmake 路径（可选）
#   CONFIG_VERSION_FILE scChatPdfConfigVersion.cmake 路径（可选）

if(NOT SDK_DIR OR NOT INCLUDE_SOURCE_DIR OR NOT DLL_FILE OR NOT IMPLIB_FILE)
  message(FATAL_ERROR "package_sdk.cmake: SDK_DIR / INCLUDE_SOURCE_DIR / DLL_FILE / IMPLIB_FILE 必填")
endif()

foreach(_sub include lib bin)
  file(REMOVE_RECURSE "${SDK_DIR}/${_sub}")
  file(MAKE_DIRECTORY "${SDK_DIR}/${_sub}")
endforeach()

file(COPY
  "${INCLUDE_SOURCE_DIR}/scChatPdfApi.h"
  "${INCLUDE_SOURCE_DIR}/scChatPdfEditApi.h"
  DESTINATION "${SDK_DIR}/include")

file(COPY "${IMPLIB_FILE}" DESTINATION "${SDK_DIR}/lib")
file(COPY "${DLL_FILE}" DESTINATION "${SDK_DIR}/bin")

get_filename_component(_out_dir "${OUTPUT_DIR}" ABSOLUTE)
file(GLOB _runtime_dlls "${_out_dir}/*.dll")
foreach(_dll IN LISTS _runtime_dlls)
  get_filename_component(_name "${_dll}" NAME)
  if(NOT _name STREQUAL "${DLL_NAME}")
    file(COPY "${_dll}" DESTINATION "${SDK_DIR}/bin")
  endif()
endforeach()

if(EXISTS "${_out_dir}/scChatPdf.ini")
  file(COPY "${_out_dir}/scChatPdf.ini" DESTINATION "${SDK_DIR}/bin")
endif()
if(EXISTS "${_out_dir}/share")
  file(COPY "${_out_dir}/share" DESTINATION "${SDK_DIR}/bin")
endif()
# M5：内置 OFL 中文字体（SCPDFSansSC/SerifSC + OFL.txt）
if(FONT_DIR AND EXISTS "${FONT_DIR}/SCPDFSansSC-Regular.ttf")
  file(MAKE_DIRECTORY "${SDK_DIR}/bin/resources/fonts")
  file(COPY "${FONT_DIR}/" DESTINATION "${SDK_DIR}/bin/resources/fonts")
elseif(EXISTS "${_out_dir}/resources/fonts")
  file(COPY "${_out_dir}/resources/fonts" DESTINATION "${SDK_DIR}/bin/resources")
endif()

# Qt 运行时（含 Qt5/Qt6 常见直接依赖 + platforms/qwindows.dll + MinGW 运行时 DLL）：
# Qt 宿主本身提供同 kit 的 Qt 开发库；这里补进 SDK bin，保证仅用 SDK 目录也能加载运行与冒烟。
if(QT_BIN_DIR AND EXISTS "${QT_BIN_DIR}")
  set(_qt_runtime_names
    Qt6Core.dll Qt6Gui.dll Qt6Widgets.dll Qt6Xml.dll Qt6Svg.dll Qt6Network.dll Qt6PrintSupport.dll
    Qt5Core.dll Qt5Gui.dll Qt5Widgets.dll Qt5Xml.dll Qt5Svg.dll Qt5Network.dll Qt5PrintSupport.dll
    libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll
  )
  foreach(_qtname IN LISTS _qt_runtime_names)
    if(EXISTS "${QT_BIN_DIR}/${_qtname}")
      file(COPY "${QT_BIN_DIR}/${_qtname}" DESTINATION "${SDK_DIR}/bin")
    endif()
  endforeach()
  set(_qt_qwindows "")
  if(EXISTS "${QT_BIN_DIR}/platforms/qwindows.dll")
    set(_qt_qwindows "${QT_BIN_DIR}/platforms/qwindows.dll")
  else()
    get_filename_component(_qt_plugins_dir "${QT_BIN_DIR}/../plugins" ABSOLUTE)
    if(EXISTS "${_qt_plugins_dir}/platforms/qwindows.dll")
      set(_qt_qwindows "${_qt_plugins_dir}/platforms/qwindows.dll")
    endif()
  endif()
  if(_qt_qwindows)
    file(MAKE_DIRECTORY "${SDK_DIR}/bin/platforms")
    file(COPY "${_qt_qwindows}" DESTINATION "${SDK_DIR}/bin/platforms")
  endif()
endif()

if(CONFIG_FILE AND EXISTS "${CONFIG_FILE}")
  file(COPY "${CONFIG_FILE}" DESTINATION "${SDK_DIR}")
endif()
if(CONFIG_VERSION_FILE AND EXISTS "${CONFIG_VERSION_FILE}")
  file(COPY "${CONFIG_VERSION_FILE}" DESTINATION "${SDK_DIR}")
endif()

message(STATUS "scChatPdf SDK 已打包：${SDK_DIR}（${IMPLIB_NAME} / ${DLL_NAME}）")
