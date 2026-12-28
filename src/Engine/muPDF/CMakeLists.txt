# MuPDF 适配层
target_sources(scpdf_core PRIVATE
  MuPdfContext.cpp
  MuPdfContext.h
  MuPdfDocument.cpp
  MuPdfDocument.h
  MuPdfErrorMap.cpp
  MuPdfErrorMap.h
  MuPdfPage.cpp
  MuPdfPage.h
  MuPdfPixmap.cpp
  MuPdfPixmap.h
)

target_include_directories(scpdf_core PUBLIC ${SC_PDF_MUPDF_INCLUDE_DIR})
target_link_libraries(scpdf_core PUBLIC ${SC_PDF_MUPDF_LIBRARY})
