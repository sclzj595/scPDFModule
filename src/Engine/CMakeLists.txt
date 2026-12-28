# 引擎公共接口与工厂
target_sources(scpdf_core PRIVATE
  PdfEngineFactory.cpp
  PdfEngineFactory.h
  IPdfDocument.h
  PdfEngineTypes.h
)

# 适配层按依赖是否就绪决定是否编入
if(_poppler_ok)
  add_subdirectory(poppler)
endif()

if(_mupdf_ok)
  add_subdirectory(muPDF)
endif()
