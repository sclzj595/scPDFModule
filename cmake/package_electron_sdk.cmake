# 打包 Electron SDK 目录（基于 qt65-msvc 构建）：
#   include/ + lib/ + bin/（scChatPdf DLL + Qt6/MuPDF/Poppler 运行时 + poppler-data + ini）
#   + addon/scpdf_addon.node + js/（@scpdf/pdf-core，含 examples/vue3-viewer）
#   + scChatPdfConfig.cmake / scChatPdfConfigVersion.cmake
# 由 sdk/electron/CMakeLists.txt 的 scpdf_addon POST_BUILD 调用。

if(NOT SDK_DIR OR NOT ADDON_FILE OR NOT DLL_FILE OR NOT IMPLIB_FILE OR NOT OUTPUT_DIR)
  message(FATAL_ERROR "package_electron_sdk.cmake: SDK_DIR / ADDON_FILE / DLL_FILE / IMPLIB_FILE / OUTPUT_DIR 必填")
endif()

foreach(_sub include lib bin addon js)
  file(REMOVE_RECURSE "${SDK_DIR}/${_sub}")
  file(MAKE_DIRECTORY "${SDK_DIR}/${_sub}")
endforeach()

file(COPY
  "${PROJECT_SOURCE_DIR}/include/scChatPdfApi.h"
  "${PROJECT_SOURCE_DIR}/include/scChatPdfEditApi.h"
  DESTINATION "${SDK_DIR}/include")
file(COPY "${IMPLIB_FILE}" DESTINATION "${SDK_DIR}/lib")
file(COPY "${DLL_FILE}" DESTINATION "${SDK_DIR}/bin")
file(COPY "${ADDON_FILE}" DESTINATION "${SDK_DIR}/addon")

get_filename_component(_out_dir "${OUTPUT_DIR}" ABSOLUTE)
file(GLOB _runtime_dlls "${_out_dir}/*.dll")
foreach(_dll IN LISTS _runtime_dlls)
  file(COPY "${_dll}" DESTINATION "${SDK_DIR}/bin")
endforeach()

# Qt6 运行时（scChatPdf_qt65.dll / poppler-qt6 的直接依赖；按需拷贝存在的 DLL）
set(_qt_runtime_names
  Qt6Core.dll
  Qt6Gui.dll
  Qt6Widgets.dll
  Qt6Xml.dll
  Qt6Svg.dll
  Qt6Network.dll
  Qt6PrintSupport.dll
)
foreach(_qtname IN LISTS _qt_runtime_names)
  if(EXISTS "${QT_BIN_DIR}/${_qtname}")
    file(COPY "${QT_BIN_DIR}/${_qtname}" DESTINATION "${SDK_DIR}/bin")
  endif()
endforeach()
# 无 QApplication 的 headless 路径通常不需要平台插件；一并放入 qwindows.dll，方便宿主复用同一目录启动 Qt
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

if(EXISTS "${_out_dir}/scChatPdf.ini")
  file(COPY "${_out_dir}/scChatPdf.ini" DESTINATION "${SDK_DIR}/bin")
endif()
if(EXISTS "${_out_dir}/share")
  file(COPY "${_out_dir}/share" DESTINATION "${SDK_DIR}/bin")
endif()
# M5：内置 OFL 中文字体
if(FONT_DIR AND EXISTS "${FONT_DIR}/SCPDFSansSC-Regular.ttf")
  file(MAKE_DIRECTORY "${SDK_DIR}/bin/resources/fonts")
  file(COPY "${FONT_DIR}/" DESTINATION "${SDK_DIR}/bin/resources/fonts")
elseif(EXISTS "${PROJECT_SOURCE_DIR}/resources/fonts/SCPDFSansSC-Regular.ttf")
  file(MAKE_DIRECTORY "${SDK_DIR}/bin/resources/fonts")
  file(COPY "${PROJECT_SOURCE_DIR}/resources/fonts/" DESTINATION "${SDK_DIR}/bin/resources/fonts")
endif()

# @scpdf/pdf-core + Vue3 示例（保持 js/ 目录结构；示例中依赖 file:../.. 指回本包）
file(COPY "${PROJECT_SOURCE_DIR}/sdk/electron/js" DESTINATION "${SDK_DIR}")
if(EXISTS "${PROJECT_SOURCE_DIR}/sdk/electron/README.md")
  file(COPY "${PROJECT_SOURCE_DIR}/sdk/electron/README.md" DESTINATION "${SDK_DIR}")
endif()

if(CONFIG_FILE AND EXISTS "${CONFIG_FILE}")
  file(COPY "${CONFIG_FILE}" DESTINATION "${SDK_DIR}")
endif()
if(CONFIG_VERSION_FILE AND EXISTS "${CONFIG_VERSION_FILE}")
  file(COPY "${CONFIG_VERSION_FILE}" DESTINATION "${SDK_DIR}")
endif()

message(STATUS "Electron SDK 已打包：${SDK_DIR}")
