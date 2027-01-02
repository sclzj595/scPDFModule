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
  PdfEditContentOps.cpp     # M4~M7：查找与文本几何（M4 已实现 FindText/TextQuadsInRects；脱敏/改字待 M7）
  PdfEditGeometry.h         # M4：几何/坐标辅助（header-only）
  PdfEditFlatten.cpp        # M5：旧展平占位（M5 POC 走 PdfEditOverlayOps.cpp 的整页栅格化；表单展平走 PdfEditFormOps.cpp）
  PdfEditFormOps.cpp        # M6：表单字段枚举/设值/展平（纯 C++/MuPDF）
  PdfEditFormOps.h          # M6 表单内核头
  PdfEditRenderOps.cpp      # M6：工作副本 RGBA8888 渲染（纯 C++/MuPDF）
  PdfEditRenderOps.h        # M6 渲染内核头
  PdfEditFontProvider.cpp   # M5：字体解析（嵌入复用→系统同名→近似→OFL 兜底）+ 字体缓存
  PdfEditFontProvider.h     # M5 字体解析器头
  PdfEditOverlayOps.cpp     # M5：文本框/图片/水印/展平 POC（纯 C++/MuPDF 手写内容流）
  PdfEditOverlayOps.h       # M5 内容叠加头
  PdfEditOverlaySession.cpp # M5：会话层封装（校验/QFile 读图/快照回滚/ResolveTextFont）
  PdfEditOverlayBridge.cpp  # M6：overlay 手势 → PdfEditSession 后端桥接（Qt 控件层依赖）
  PdfEditOverlayBridge.h    # M6 overlay 桥接头
  PdfEditRedactOps.cpp      # M7：脱敏/改字/Optimize 内核（applyRedactMark/redactDocumentPages/replaceTextInPage/optimizeDocument）
  PdfEditRedactOps.h        # M7 脱敏/改字内核头
  PdfEditRedactDeep.cpp     # M7 增强：脱敏深层资源过滤（软蒙版 Form / Tiling Pattern / Type3 CharProcs）
  PdfEditRedactDeep.h       # M7 深层过滤头
  PdfEditRedactSession.cpp  # M7：会话层封装（RedactRects/RedactQuads/RedactSearchText/ReplaceText/Optimize）
)

# 桥接层 src/api/PdfModuleEditApi.cpp 通过该 include 找到 Session 头
target_include_directories(scpdf_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
