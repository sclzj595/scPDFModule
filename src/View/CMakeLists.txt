# v3 无窗口视图层（PdfView_*）：PdfViewSession 挂入 scpdf_core
target_sources(scpdf_core PRIVATE
  PdfViewSession.cpp
  PdfViewSession.h
)

# 桥接层 src/api/PdfModuleEditApi.cpp 通过该 include 找到 View Session 头
target_include_directories(scpdf_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})