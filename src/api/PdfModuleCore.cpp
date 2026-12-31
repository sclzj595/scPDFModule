#include "PdfModuleCore.h"
#include "PdfEditOverlay.h"
#include "PrivateExport.h"

#include <QByteArray>
#include <QEvent>
#include <QString>
#include <QWidget>
#include <cstring>

PdfModuleCore::PdfModuleCore(QObject *parent) : QObject(parent)
{
	m_exporter = new Html2PdfExporter(this);
}

PdfModuleCore::~PdfModuleCore()
{
	detachPreview();
	delete m_exporter;
}

int PdfModuleCore::exportHtmlToPdf(const QString &html, const QString &outPath, const PdfExportConf* conf, char *errBuf, int bufLen)
{
	QString errorMsg;
	bool ok = m_exporter->exportHtmlToPdf(html, outPath, *conf, errorMsg);
	if (!ok) {
		QByteArray ba = errorMsg.toUtf8(); strncpy(errBuf, ba.data(), bufLen-1); errBuf[bufLen-1] = 0; return -1;
	}
	return 0;
}

int PdfModuleCore::attachPreview(PdfWinformId winId)
{
	detachPreview();
	m_hostProxy = QWidget::find((WId)winId);
	if (!m_hostProxy) return -1;

	m_preview = new PdfPreviewWidget();
	m_preview->setEngine(m_engine);

	// ========================================================================
	/// version 2.0.0  author: lzj  2026-12-26
	// [公共位置] 把当前页变化转发到 C backtrack；lambda 实时读成员，注册/取消 backtrack 不用重绑
	// ========================================================================
	m_preview->setPageChangedCallback([this](int page) {
		if (m_pageChangedCb) m_pageChangedCb(page, m_pageChangedUser);
	});
	// ======== [v2.0.0 backtrack 绑定 结束] ========

	m_preview->setParent(m_hostProxy);
	m_preview->setGeometry(m_hostProxy->rect());
	m_preview->show();
	// 跟着宿主控件 resize，预览层始终铺满宿主（绘制时页面再在控件内居中）
	m_hostProxy->installEventFilter(this);
	return 0;
}

void PdfModuleCore::setEngine(scpdf::PdfEngineId engine)
{
	m_engine = engine;
	if (m_preview) m_preview->setEngine(engine);
}

QString PdfModuleCore::engineName() const
{
	return m_preview ? m_preview->engineName() : QString();
}

// ============================================================================
/// version 2.0.0  author: lzj  2026-12-26
// [公共位置] 保存 C backtrack（可空）；实际转发由 attachPreview 里绑定的 lambda 完成
// ============================================================================
void PdfModuleCore::setPageChangedCallback(PdfPageChangedCallback cb, void* userData)
{
	m_pageChangedCb = cb;
	m_pageChangedUser = userData;
}
// ======== [v2.0.0 backtrack 保存 结束] ========

bool PdfModuleCore::eventFilter(QObject* obj, QEvent* event)
{
	if (obj == m_hostProxy && event->type() == QEvent::Resize && m_preview && m_hostProxy) {
		m_preview->setGeometry(m_hostProxy->rect());
	}
	return QObject::eventFilter(obj, event);
}

int PdfModuleCore::loadPdf(const QString &pdfPath, char *errBuf, int bufLen)
{
	if(!m_preview) {
		strncpy(errBuf, "preview not attached", bufLen-1);
		return -1;
	}
	QString err;
	bool ok = m_preview->loadPdf(pdfPath, err);
	if(!ok) {
		QByteArray ba = err.toUtf8();
		strncpy(errBuf, ba.data(), bufLen-1);
		errBuf[bufLen-1] = 0;
		return -1;
	}
	return 0;
}

int PdfModuleCore::loadPreviewFromMemory(const QByteArray &data, char *errBuf, int bufLen)
{
	if (!m_preview) {
		if (errBuf && bufLen > 0) {
			std::strncpy(errBuf, "preview not attached", static_cast<size_t>(bufLen - 1));
			errBuf[bufLen - 1] = 0;
		}
		return -1;
	}
	QString err;
	if (!m_preview->loadFromMemory(data, err)) {
		if (errBuf && bufLen > 0) {
			const QByteArray ba = err.toUtf8();
			std::strncpy(errBuf, ba.constData(), static_cast<size_t>(bufLen - 1));
			errBuf[bufLen - 1] = 0;
		}
		return -1;
	}
	return 0;
}

int PdfModuleCore::reloadPreviewFromMemory(const QByteArray &data, char *errBuf, int bufLen)
{
	if (!m_preview) {
		if (errBuf && bufLen > 0) {
			std::strncpy(errBuf, "preview not attached", static_cast<size_t>(bufLen - 1));
			errBuf[bufLen - 1] = 0;
		}
		return -1;
	}
	QString err;
	if (!m_preview->reloadFromMemory(data, err)) {
		if (errBuf && bufLen > 0) {
			const QByteArray ba = err.toUtf8();
			std::strncpy(errBuf, ba.constData(), static_cast<size_t>(bufLen - 1));
			errBuf[bufLen - 1] = 0;
		}
		return -1;
	}
	return 0;
}

void PdfModuleCore::installEditOverlay(PdfEditOverlay *overlay)
{
	if (m_preview) {
		m_preview->installEditOverlay(overlay);
	} else {
		delete overlay;
	}
}

void PdfModuleCore::removeEditOverlay()
{
	if (m_preview) m_preview->removeEditOverlay();
}

void PdfModuleCore::applyEditTool(int tool, const PdfEditAnnotStyle &style)
{
	if (!m_preview) return;
	PdfEditOverlay *overlay = m_preview->editOverlay();
	if (overlay) overlay->setTool(tool, style);
}

void PdfModuleCore::detachPreview()
{
	if (m_preview) {
		// 先摘除成员指针：预览析构里的 detach hook 会通过 previewWidget() 判断宿主是否还在
		PdfPreviewWidget *preview = m_preview;
		m_preview = nullptr;
		preview->close();
		delete preview;
	}
	if (m_hostProxy) m_hostProxy->removeEventFilter(this);
	m_hostProxy = nullptr;
}
