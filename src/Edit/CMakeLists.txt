# v3 编辑内核（仅 MuPDF 路径；SC_PDF_ENABLE_EDIT AND mupdf 就绪时才挂入 scpdf_core）
# 注意：MuPDF include 路径与 SCPDF_HAS_EDIT 宏由 src/CMakeLists.txt 以 PUBLIC 属性
# 挂在 scpdf_core 上，本目录新增源文件自动继承，无需在此重复配置。
target_sources(scpdf_core PRIVATE
  PdfEditSession.cpp
  PdfEditSession.h
  PdfEditSave.cpp
  PdfEditSave.h
  PdfEditPageOps.cpp        # M2：页面/文档操作
  PdfEditAnnotOps.cpp       # M4：标注（文本标记/便签/FreeText/Ink/Shape/列举/删除/外观刷新）
  PdfEditContentOps.cpp     # M4~M7：查找与文本几何（M4 已实现 FindText/TextQuadsInRects；表单/脱敏/改字待实现）
  PdfEditGeometry.h         # M4：几何/坐标辅助（header-only）
  PdfEditFlatten.cpp        # M5/M6：标注/表单展平（占位，待实现）
  PdfEditFontProvider.cpp   # M5：内置中文字体/子集化（占位，待实现）
  PdfEditFontProvider.h     # M5 占位头
)

# 桥接层 src/api/PdfModuleEditApi.cpp 通过该 include 找到 Session 头
target_include_directories(scpdf_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
