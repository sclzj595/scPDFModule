# ------------------------------------------------------------------ 核心静态库 scpdf_core
# 引擎、日志、预览控件、HTML 导出都收在这里；DLL 和独立 viewer 共用
set(SCPDF_CORE_SOURCES
  ui/PdfPreviewWidget.cpp
  ui/edit/PdfEditOverlay.cpp          # M6：编辑工具 overlay（手势/内联文本/表单点击/脱敏选框）
  ui/edit/PdfEditToolController.cpp   # M6：工具状态机与 PdfEditOverlayBackend 抽象
  export/Html2PdfExporter.cpp
)

set(SCPDF_CORE_HEADERS
  ui/PdfPreviewWidget.h
  ui/edit/PdfEditOverlay.h            # M6 overlay 头
  ui/edit/PdfEditToolController.h     # M6 工具控制器/后端抽象头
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
    ${CMAKE_CURRENT_SOURCE_DIR}/View     # PdfViewSession.h（短名 include）
    ${CMAKE_CURRENT_SOURCE_DIR}/export   # Html2PdfExporter.h
    ${CMAKE_CURRENT_SOURCE_DIR}/Logger   # LoggerAdapter.h（DLL 侧 PdfModuleApi.cpp 也能直接用短名）
)

# 版本号进日志启动横幅；引擎开关供 DLL / exe 继承
target_compile_definitions(scpdf_core PUBLIC
  SC_PDF_VERSION="${PROJECT_VERSION}"
)
# M5：源码树内的内置字体回退目录（部署后优先用 <exe>/resources/fonts）
target_compile_definitions(scpdf_core PRIVATE
  SCPDF_FONT_SOURCE_DIR="${SCPDF_FONT_RESOURCE_DIR_CMAKE}"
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
add_subdirectory(View)


# ------------------------------------------------------------------ C API 动态库 scChatPdf
if(SC_PDF_BUILD_DLL)
  set(SC_PDF_DLL_SOURCES
    api/PdfModuleApi.cpp
    api/PdfModuleCore.cpp
  )
  if(SC_PDF_ENABLE_EDIT)
    list(APPEND SC_PDF_DLL_SOURCES api/PdfModuleEditApi.cpp)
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

  # SDK 目录：include/ + lib/ + bin/（DLL + 引擎/Qt 运行时 + poppler-data + ini）+ scChatPdfConfig.cmake
  # 运行时部署命令由 scpdf_register_deploy(scChatPdf) 先挂到同一 POST_BUILD 链上，此处按顺序在其后执行。
  if(SC_PDF_BUILD_SDK AND SC_PDF_SDK_DIR)
    if(MSVC)
      set(SCPDF_IMPLIB_NAME "scChatPdf_${SC_PDF_QT_SUFFIX}.lib")
    else()
      set(SCPDF_IMPLIB_NAME "libscChatPdf_${SC_PDF_QT_SUFFIX}.dll.a")
    endif()
    set(SCPDF_DLL_NAME "scChatPdf_${SC_PDF_QT_SUFFIX}.dll")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/sdk")
    configure_file("${PROJECT_SOURCE_DIR}/cmake/scChatPdfConfig.cmake.in"
                   "${CMAKE_BINARY_DIR}/sdk/scChatPdfConfig.cmake" @ONLY)
    configure_file("${PROJECT_SOURCE_DIR}/cmake/scChatPdfConfigVersion.cmake.in"
                   "${CMAKE_BINARY_DIR}/sdk/scChatPdfConfigVersion.cmake" @ONLY)

    get_filename_component(SCPDF_QT_BIN_DIR "${_qt_cmake_dir}/../../../bin" ABSOLUTE)
    add_custom_command(TARGET scChatPdf POST_BUILD
      COMMAND ${CMAKE_COMMAND}
              "-DSDK_DIR=${SC_PDF_SDK_DIR}"
              "-DINCLUDE_SOURCE_DIR=${PROJECT_SOURCE_DIR}/include"
              "-DDLL_FILE=$<TARGET_FILE:scChatPdf>"
              "-DIMPLIB_FILE=$<TARGET_LINKER_FILE:scChatPdf>"
              "-DDLL_NAME=${SCPDF_DLL_NAME}"
              "-DIMPLIB_NAME=${SCPDF_IMPLIB_NAME}"
              "-DOUTPUT_DIR=${SC_PDF_OUTPUT_DIR}"
              "-DQT_BIN_DIR=${SCPDF_QT_BIN_DIR}"
              "-DCONFIG_FILE=${CMAKE_BINARY_DIR}/sdk/scChatPdfConfig.cmake"
              "-DCONFIG_VERSION_FILE=${CMAKE_BINARY_DIR}/sdk/scChatPdfConfigVersion.cmake"
              "-DFONT_DIR=${SCPDF_FONT_RESOURCE_DIR_CMAKE}"
              -P "${PROJECT_SOURCE_DIR}/cmake/package_sdk.cmake"
      COMMENT "打包 scChatPdf SDK（${SC_PDF_QT_SUFFIX}-${SC_PDF_TOOLCHAIN_SUFFIX}）到 ${SC_PDF_SDK_DIR}")
  endif()
endif()
