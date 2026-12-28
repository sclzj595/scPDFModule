#ifndef PDFMODULECORE_H
#define PDFMODULECORE_H

#include <QObject>

#include "Html2PdfExporter.h"
#include "PdfPreviewWidget.h"
#include "scChatPdfApi.h"

class PdfModuleCore : public QObject
{
	Q_OBJECT
public:
	PdfModuleCore(QObject *parent = nullptr);
	~PdfModuleCore();

	int exportHtmlToPdf(const QString &html, const QString &outPath, const PdfExportConf* conf, char* errBuf, int bufLen);
	int attachPreview(PdfWinformId winId);
	int loadPdf(const QString &pdfPath, char* errBuf, int bufLen);
	void detachPreview();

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