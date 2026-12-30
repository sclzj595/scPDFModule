# v3 无窗口视图层（PdfView_*）：PdfViewSession 挂入 scpdf_core
# PdfViewSession.h / PdfViewSession.cpp 尚未创建时不阻塞 Configure，
# 文件落地后重新 Configure 即自动收录（compile_commands.json 同步带上该 TU）。
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/PdfViewSession.cpp" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/PdfViewSession.h")
  target_sources(scpdf_core PRIVATE
    PdfViewSession.cpp
    PdfViewSession.h
  )
else()
  message(STATUS "v3 View：PdfViewSession.h/.cpp 尚未创建，暂不挂入 scpdf_core")
endif()

# 桥接层 src/api/PdfModuleEditApi.cpp 通过该 include 找到 View Session 头
target_include_directories(scpdf_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})