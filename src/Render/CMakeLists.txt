# 异步渲染线程层（Phase 2）
# 文件按最终命名放到本目录后自动挂到 scpdf_core；还没建的先跳过，保证 configure 不被卡住
set(_scpdf_render_candidates
  PdfRenderLimits.h
  PdfPageCache.h
  PdfPageCache.cpp
  PdfRenderWorker.h
  PdfRenderWorker.cpp
  PdfRenderService.h
  PdfRenderService.cpp
)

set(_scpdf_render_files "")
foreach(_f IN LISTS _scpdf_render_candidates)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_f}")
    list(APPEND _scpdf_render_files "${CMAKE_CURRENT_SOURCE_DIR}/${_f}")
  endif()
endforeach()

if(_scpdf_render_files)
  target_sources(scpdf_core PRIVATE ${_scpdf_render_files})
endif()