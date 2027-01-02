# Qt 预览控件自动化测试（默认关闭，-DSC_PDF_BUILD_TESTS=ON 启用）
# 直接链接 scpdf_core，离屏（QT_QPA_PLATFORM=offscreen）跑 PdfPreviewWidget 异步渲染回归
add_executable(scChatPdfPreviewAsyncTest qt_preview_async_test.cpp)

target_link_libraries(scChatPdfPreviewAsyncTest PRIVATE
  scpdf_core
  Qt${QT_V_MAJOR}::Widgets
)

scpdf_apply_common_options(scChatPdfPreviewAsyncTest)

set_target_properties(scChatPdfPreviewAsyncTest PROPERTIES
  OUTPUT_NAME "scChatPdfPreviewAsyncTest_${SC_PDF_QT_SUFFIX}"
  RUNTIME_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
  PDB_OUTPUT_DIRECTORY "${SC_PDF_OUTPUT_DIR}"
)

# HTML 导出冒烟（tests/smoke_html_export.py）用假 wkhtmltopdf：只放构建目录 testbin，不打包进 SDK
add_executable(scpdf_fake_wkhtmltopdf fake_wkhtmltopdf.cpp)
set_target_properties(scpdf_fake_wkhtmltopdf PROPERTIES
  OUTPUT_NAME "fake_wkhtmltopdf"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/testbin"
  PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/testbin"
)
if(MSVC)
  target_compile_options(scpdf_fake_wkhtmltopdf PRIVATE /utf-8)
endif()
