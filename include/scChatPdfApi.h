#ifndef SC_CHAT_PDF_API_H
#define SC_CHAT_PDF_API_H

#include <stdint.h>
#include <stdbool.h>

#ifdef _WIN32
#  if defined(PDF_STATIC)
#    define PDF_API
#  else
#    if defined(PDF_BUILD)
#      define PDF_API extern "C" __declspec(dllexport)
#    else
#      define PDF_API extern "C" __declspec(dllimport)
#    endif
#  endif
#else
#  if defined(PDF_STATIC)
#    define PDF_API extern "C"
#  else
#    define PDF_API extern "C" __attribute__((visibility("default")))
#  endif
#endif

// 句柄
typedef void* PdfHandle;
// winform id
typedef uint64_t PdfWinformId;

// 当前页变化的callback
// backtrack内不要同步调用 Attach/Detach/Destroy，避免在滚动条信号里重入
typedef void (*PdfPageChangedCallback)(int currentPage, void* userData);

// export conf
typedef struct {
	int pageSizeW;
	int pageSizeH;
	int marginTopMm;
	int marginBottomMm;
	int marginLeftMm;
	int marginRightMm;
	int jsDelayMs;      // ECharts渲染等待延迟
	bool landscape;
} PdfExportConf;

// error msg buffer memory max len
#define PDF_ERROR_BUF_LEN 512

#ifdef __cplusplus
extern "C" {
#endif

// PDF module
// 创建PDF模块实例
PDF_API PdfHandle PdfModule_Create();
// 销毁实例，自动卸载预览、清理临时资源
PDF_API void PdfModule_Destroy(PdfHandle h);

/// @brief 导出HTML为PDF
/// @param h PDF模块句柄
/// @param html HTML内容
/// @param outPath 输出PDF路径
/// @param conf 导出配置
/// @param errorMsg 错误信息缓冲区
/// @param errBufLen 错误信息缓冲区长度
/// @return 0 成功，-1 失败
PDF_API int PdfModule_ExportHtmlToPdf(PdfHandle h, const char* html, const char* outPath, const PdfExportConf* conf, char* errorMsg, int errBufLen);

// 预览：挂载到宿主窗口（scChat传入dock空白widget->winId()）
PDF_API int PdfModule_Preview_Attach(PdfHandle h, PdfWinformId hostWid);
// 加载PDF文件
PDF_API int PdfModule_Preview_Load(PdfHandle h, const char* pdfPath, char* errMsg, int errBufLen);
// 卸载预览控件，脱离宿主窗口
PDF_API void PdfModule_Preview_Detach(PdfHandle h);

// 预览控制接口
PDF_API void PdfModule_Preview_ZoomIn(PdfHandle h);
PDF_API void PdfModule_Preview_ZoomOut(PdfHandle h);
PDF_API void PdfModule_Preview_PrevPage(PdfHandle h);
PDF_API void PdfModule_Preview_NextPage(PdfHandle h);
PDF_API int  PdfModule_Preview_GetPageCount(PdfHandle h);
PDF_API int  PdfModule_Preview_GetCurrentPage(PdfHandle h);
PDF_API void PdfModule_Preview_SetPage(PdfHandle h, int pageIdx);
PDF_API bool PdfModule_Preview_SearchText(PdfHandle h, const char* text);

// 预览引擎选择（下次 Preview_Load 生效）
// engine: 0 = Auto（读 exe 同目录 scChatPdf.ini 的 [Engine] type；未配置默认优先 Poppler）
//         1 = Poppler，2 = MuPDF（对应 PdfEngineId 枚举值）
// 指定引擎未编入当前库或不可用时自动回退到可用引擎，无需上层判断
PDF_API void PdfModule_Preview_SetEngine(PdfHandle h, int engine);
// 当前文档实际使用的引擎名（如 "Poppler 24.03.0" / "MuPDF 1.28.2"）
// 写入 UTF-8 缓冲并保证 '\0' 结尾，返回写入字节数；未加载或参数非法返回 0
PDF_API int PdfModule_Preview_GetEngineName(PdfHandle h, char* buf, int bufLen);

/// version 2.0.0  视图  播放  滚动  backtrack 需要在 Attach之后  -- lzj  2026-12-26
// 视图模式（数值与 PdfPreviewWidget::ViewMode 对应）
//   0 = 单页（翻页由上层 Prev/Next/SetPage 驱动，DLL 负责居中/缩放/平移）
//   1 = 纵向连续滚动（DLL 自己处理滚动、懒渲染、当前页计算）
PDF_API void PdfModule_Preview_SetViewMode(PdfHandle h, int mode);
PDF_API int  PdfModule_Preview_GetViewMode(PdfHandle h);

// 缩放百分比：100 = 100%，限制在 10 ~ 800；会退出“适应”模式
PDF_API void PdfModule_Preview_SetZoomPercent(PdfHandle h, int percent);
PDF_API int  PdfModule_Preview_GetZoomPercent(PdfHandle h);

// 适应模式：0 = 保持当前缩放，1 = 适应宽度，2 = 适应整页
// 设置后窗口/viewport 尺寸变化会自动重算；连续模式下 1/2 都按适应宽度处理
// 之后调用 ZoomIn/ZoomOut/SetZoomPercent 会回到“保持当前”
PDF_API void PdfModule_Preview_SetFitMode(PdfHandle h, int mode);

// 跳页：连续模式滚动到该页顶部并更新当前页；单页模式等同 SetPage
PDF_API void PdfModule_Preview_ScrollToPage(PdfHandle h, int pageIdx);

// 当前页变化回调；cb 传 NULL 取消。可在 Attach 前后随时调用
PDF_API void PdfModule_Preview_SetPageChangedCallback(PdfHandle h, PdfPageChangedCallback cb, void* userData);

// 画布底色 0xRRGGBB（页面本身仍白）；传 0xFFFFFFFF 恢复默认白色
PDF_API void PdfModule_Preview_SetCanvasColor(PdfHandle h, unsigned int rgb);

#ifdef __cplusplus
}
#endif

#endif // SC_CHAT_PDF_API_H