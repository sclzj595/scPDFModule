# v3 编辑内核（仅 MuPDF 路径；SC_PDF_ENABLE_EDIT AND mupdf 就绪时才挂入 scpdf_core）
target_sources(scpdf_core PRIVATE
  PdfEditSession.cpp
  PdfEditSession.h
  PdfEditSave.cpp
  PdfEditSave.h
)

# 桥接层 src/api/PdfModuleEditApi.cpp 通过该 include 找到 Session 头
target_include_directories(scpdf_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
