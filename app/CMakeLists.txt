# 独立预览器 scChatPdfViewer（只通过 C API 链接 scChatPdf 动态库）
set(SC_PDF_VIEWER_SOURCES
  main.cpp
  MainWindow.cpp
)

set(SC_PDF_VIEWER_HEADERS
  MainWindow.h
)

add_executable(scChatPdfViewer ${SC_PDF_VIEWER_SOURCES} ${SC_PDF_VIEWER_HEADERS})

target_link_libraries(scChatPdfViewer PRIVATE scChatPdf Qt${QT_V_MAJOR}::Widgets)
target_include_directories(scChatPdfViewer PRIVATE ${PROJECT_SOURCE_DIR}/include)

scpdf_apply_common_options(scChatPdfViewer)

set_target_properties(scChatPdfViewer PROPERTIES
  OUTPUT_NAME "scChatPdfViewer_${SC_PDF_QT_SUFFIX}"
  RUNTIME_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
  PDB_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
)

if(WIN32)
  set_target_properties(scChatPdfViewer PROPERTIES WIN32_EXECUTABLE ON)
endif()

# 构建后部署（函数定义在根 CMakeLists，POST_BUILD 必须挂在创建目标的目录里）
scpdf_register_deploy(scChatPdfViewer)
