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
  PdfEditFlatten.cpp        # M5/M6：旧展平占位（M5 POC 走 PdfEditOverlayOps.cpp 的整页栅格化）
  PdfEditFontProvider.cpp   # M5：字体解析（嵌入复用→系统同名→近似→OFL 兜底）+ 字体缓存
  PdfEditFontProvider.h     # M5 字体解析器头
  PdfEditOverlayOps.cpp     # M5：文本框/图片/水印/展平 POC（纯 C++/MuPDF 手写内容流）
  PdfEditOverlayOps.h       # M5 内容叠加头
  PdfEditOverlaySession.cpp # M5：会话层封装（校验/QFile 读图/快照回滚/ResolveTextFont）
)

# 桥接层 src/api/PdfModuleEditApi.cpp 通过该 include 找到 Session 头
target_include_directories(scpdf_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
