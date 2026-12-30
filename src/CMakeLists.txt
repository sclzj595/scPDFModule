# ------------------------------------------------------------------ 核心静态库 scpdf_core
# 引擎、日志、预览控件、HTML 导出都收在这里；DLL 和独立 viewer 共用
set(SCPDF_CORE_SOURCES
  ui/PdfPreviewWidget.cpp
  ui/edit/PdfEditOverlay.cpp          # M6：编辑工具 overlay（占位，待实现）
  ui/edit/PdfEditToolController.cpp   # M6：工具状态机（占位，待实现）
  export/Html2PdfExporter.cpp
)

set(SCPDF_CORE_HEADERS
  ui/PdfPreviewWidget.h
  ui/edit/PdfEditOverlay.h            # M6 占位头
  ui/edit/PdfEditToolController.h     # M6 占位头
  export/Html2PdfExporter.h
  PrivateExport.h
)

add_library(scpdf_core STATIC ${SCPDF_CORE_SOURCES} ${SCPDF_CORE_HEADERS})
add_library(scpdf_core::scpdf_core ALIAS scpdf_core)

# 每一层的目录都挂到 PUBLIC：源码统一写 #include "Header.h" 短名即可；
# src 根同时保留，所以 "ui/PdfPreviewWidget.h" 这种带层名的写法也能用
target_include_directories(scpdf_core
  PUBLIC
    ${PROJECT_SOURCE_DIR}/include        # scChatPdfApi.h
    ${CMAKE_CURRENT_SOURCE_DIR}          # src 根：PrivateExport.h 及带层名的相对路径
    ${CMAKE_CURRENT_SOURCE_DIR}/Engine   # IPdfDocument.h / PdfEngineTypes.h / PdfEngineFactory.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Render   # PdfRenderLimits.h / PdfRenderService.h 等
    ${CMAKE_CURRENT_SOURCE_DIR}/ui       # PdfPreviewWidget.h
    ${CMAKE_CURRENT_SOURCE_DIR}/ui/edit  # PdfEditOverlay.h / PdfEditToolController.h（短名 include）
    ${CMAKE_CURRENT_SOURCE_DIR}/export   # Html2PdfExporter.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Logger   # LoggerAdapter.h（DLL 侧 PdfModuleApi.cpp 也能直接用短名）
)

# 版本号进日志启动横幅；引擎开关供 DLL / exe 继承
target_compile_definitions(scpdf_core PUBLIC
  SC_PDF_VERSION="${PROJECT_VERSION}"
)
if(_poppler_ok)
  target_compile_definitions(scpdf_core PUBLIC SCPDF_HAS_POPPLER=1)
else()
  target_compile_definitions(scpdf_core PUBLIC SCPDF_HAS_POPPLER=0)
endif()
if(_mupdf_ok)
  target_compile_definitions(scpdf_core PUBLIC SCPDF_HAS_MUPDF=1)
else()
  target_compile_definitions(scpdf_core PUBLIC SCPDF_HAS_MUPDF=0)
endif()

target_link_libraries(scpdf_core PUBLIC
  Qt${QT_V_MAJOR}::Core
  Qt${QT_V_MAJOR}::Gui
  Qt${QT_V_MAJOR}::Widgets
  Threads::Threads
)

scpdf_apply_common_options(scpdf_core)

# 子模块：各自把源码 / 头 / 依赖挂到 scpdf_core 上
add_subdirectory(Render)
add_subdirectory(Engine)
if(SC_PDF_ENABLE_LOGGER)
  add_subdirectory(Logger)
endif()

# v3 编辑内核：MuPDF 就绪才编真实实现，否则桩（SCPDF_HAS_EDIT=0）
if(SC_PDF_ENABLE_EDIT AND _mupdf_ok)
  add_subdirectory(Edit)
  target_compile_definitions(scpdf_core PUBLIC SCPDF_HAS_EDIT=1)
else()
  if(SC_PDF_ENABLE_EDIT)
    message(STATUS "v3 编辑 API：MuPDF 未就绪（SC_PDF_MUPDF_ROOT），PdfEdit_* 编为桩（返回 UNSUPPORTED）")
  endif()
  target_compile_definitions(scpdf_core PUBLIC SCPDF_HAS_EDIT=0)
endif()

# v3 无窗口视图层（PdfView_*）：PdfViewSession 挂入 scpdf_core
# [TEMP-DISABLED 渲染修复验证期间排除：View 为 M2 半成品（PdfPageInfo 未定义），验证后恢复]
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.enable_view")
  add_subdirectory(View)
else()
  message(STATUS "View/ 临时排除（M2 半成品），建 .enable_view 文件可恢复")
endif()


# ------------------------------------------------------------------ C API 动态库 scChatPdf
if(SC_PDF_BUILD_DLL)
  set(SC_PDF_DLL_SOURCES
    api/PdfModuleApi.cpp
    api/PdfModuleCore.cpp
  )
  if(SC_PDF_ENABLE_EDIT)
    list(APPEND SC_PDF_DLL_SOURCES api/PdfModuleEditApi.cpp)
    list(APPEND SC_PDF_DLL_SOURCES api/PdfModuleViewApi.cpp)
  endif()
  set(SC_PDF_DLL_HEADERS
    api/PdfModuleCore.h
  )

  add_library(scChatPdf SHARED ${SC_PDF_DLL_SOURCES} ${SC_PDF_DLL_HEADERS})
  add_library(scChatPdf::scChatPdf ALIAS scChatPdf)

  target_link_libraries(scChatPdf PRIVATE scpdf_core)

  # PDF_API 靠这个宏切到 dllexport，只挂 DLL target，不要传给 scpdf_core
  target_compile_definitions(scChatPdf PRIVATE PDF_BUILD)

  set_target_properties(scChatPdf PROPERTIES
    OUTPUT_NAME "scChatPdf_${SC_PDF_QT_SUFFIX}"
    RUNTIME_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
    LIBRARY_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
    ARCHIVE_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
    PDB_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
  )

  if(WIN32)
    set_target_properties(scChatPdf PROPERTIES PREFIX "")
  endif()

  scpdf_apply_common_options(scChatPdf)
  scpdf_register_deploy(scChatPdf)

  # SDK 目录：头 + 导入库 + DLL（运行时 DLL/共享数据沿用 scpdf_register_deploy 的产物目录，
  # 宿主按 README「产物与部署」整目录拷贝；M3 再补完整打包与 scChatPdfConfig.cmake）
  if(SC_PDF_BUILD_SDK AND SC_PDF_SDK_DIR)
    add_custom_command(TARGET scChatPdf POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory
              "${SC_PDF_SDK_DIR}/include" "${SC_PDF_SDK_DIR}/lib" "${SC_PDF_SDK_DIR}/bin"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "${PROJECT_SOURCE_DIR}/include/scChatPdfApi.h" "${SC_PDF_SDK_DIR}/include/"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "${PROJECT_SOURCE_DIR}/include/scChatPdfEditApi.h" "${SC_PDF_SDK_DIR}/include/"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "$<TARGET_FILE:scChatPdf>" "${SC_PDF_SDK_DIR}/bin/"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "$<TARGET_LINKER_FILE:scChatPdf>" "${SC_PDF_SDK_DIR}/lib/"
      COMMENT "同步 SDK（头/导入库/DLL）到 ${SC_PDF_SDK_DIR}")
  endif()
endif()
