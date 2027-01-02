#ifndef PDFMODULECORE_H
#define PDFMODULECORE_H

#include <QObject>
#include <QRectF>

#include "Html2PdfExporter.h"
#include "PdfPreviewWidget.h"
#include "scChatPdfApi.h"
#include "scChatPdfEditApi.h"

class PdfEditOverlay;

class PdfModuleCore : public QObject
{
	Q_OBJECT
public:
	PdfModuleCore(QObject *parent = nullptr);
	~PdfModuleCore();

	int exportHtmlToPdf(const QString &html, const QString &outPath, const PdfExportConf* conf, char* errBuf, int bufLen);
	int exportHtmlToPdfEx(const QString &html, const QString &outPath, const PdfExportConf* conf, const PdfExportOptions* opt, char* errBuf, int bufLen);
	int attachPreview(PdfWinformId winId);
	int loadPdf(const QString &pdfPath, char* errBuf, int bufLen);
	// M6：预览内存加载/重载（编辑态预览刷新走 reload，保留当前页/缩放/视图模式）
	int loadPreviewFromMemory(const QByteArray &data, char* errBuf, int bufLen);
	int reloadPreviewFromMemory(const QByteArray &data, char* errBuf, int bufLen);
	void detachPreview();
	// M6：安装/移除编辑 overlay（overlay 由预览控件接管生命周期）与工具切换
	void installEditOverlay(PdfEditOverlay *overlay);
	void removeEditOverlay();
	void applyEditTool(int tool, const PdfEditAnnotStyle &style);

	// 预览引擎选择（Auto / Poppler / MuPDF），attach 前后调用均可，下次 loadPdf 生效
	void setEngine(scpdf::PdfEngineId engine);
	// 当前文档实际使用的引擎名；未加载时为空
	QString engineName() const;

	// ========================================================================
	/// version 2.0.0  author: lzj  2026-12-26
	// [公共接口 - v2.0.0 冻结] 当前页 backtrack 回调，Attach 前后调用均可，Attach 后由预览控件在 UI 线程回调
	// ========================================================================
	void setPageChangedCallback(PdfPageChangedCallback cb, void* userData);
	// ======== [公共接口 - v2.0.0 冻结 结束] ========

	PdfPreviewWidget* previewWidget() const { return m_preview; }

signals:
	// M6 复审：Qt 宿主可通过 PdfModuleCore 接收 overlay 交互错误/待涂黑区域（仅内部 Qt 层信号）
	void editOverlayError(const QString &message);
	void editRedactionReady(int page, const QRectF &rectPage);

protected:
	bool eventFilter(QObject* obj, QEvent* event) override;

private:
	Html2PdfExporter* m_exporter = nullptr;
	PdfPreviewWidget* m_preview = nullptr;
	QWidget* m_hostProxy = nullptr;
	scpdf::PdfEngineId m_engine = scpdf::PdfEngineId::Auto;

	// ---------------- v2.0.0 私有实现区（backtrack 保存，可随实现调整） ----------------
	PdfPageChangedCallback m_pageChangedCb = nullptr;
	void* m_pageChangedUser = nullptr;
	// ---------------- v2.0.0 私有实现区 结束 ----------------
};
#endif