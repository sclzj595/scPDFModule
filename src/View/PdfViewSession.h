#ifndef PDF_VIEW_SESSION_H
#define PDF_VIEW_SESSION_H

// no winform Session
// 复用IPdfDocument  同步

#include "scChatPdfEditApi.h"

#include "PdfEngineTypes.h"
#include "IPdfDocument.h"

#include <QTemporaryFile>
#include <QVector>
#include <memory>

namespace scpdf {

class PdfViewSession
{
public:
	PdfViewSession();
	~PdfViewSession();

	PdfViewSession(const PdfViewSession&) = delete;
	PdfViewSession &operator=(const PdfViewSession&) = delete;

	// engine 配置
	bool open(const QString &path, const QString &password, int engine, QString& err);
	// 内存打开 autoRemove  跟随session的生命周期  调用buffer就释放了
	// 后续要拓展  再去IPdfDocument拓展  fz_open_memory()
	bool openFromMemory(const QByteArray &data, const QString &password, int engine, QString& err);
	void close();
	bool valid() const { return m_doc != nullptr; }
	int pageCount() const { return m_doc ? m_doc->pageCount() : 0; }
	bool getPageInfo(int page, PdfViewPageInfo &out, QString& err);

	// 文本搜索：page = -1 全部页，否则 0-based 指定页；quads 已按 /Rotate 换算到显示坐标 pt（左上原点）
	struct TextHit {
		int page = 0;                    // 0-based
		QVector<PdfEditQuad> quads;
	};
	bool findText(const QString &query, int page, bool caseSensitive, QVector<TextHit> &hits, QString &err);

	// 框选区域文本行 quads（显示坐标 pt；rects 为空=整页；仅 MuPDF，Poppler 返回 UNSUPPORTED）
	bool textQuadsInRects(int page, const PdfEditRect *rects, int rectCount, QVector<PdfEditQuad> &outQuads, QString &err);

	// 热重载切换引擎
	bool setEngine(int engine);
	QString engineName() const { return m_engineName; }

	// 渲染 RGBA8888  缓冲 malloc，stride 可能 > width*4，由桥接层 FreeImage 释放  flags: bit0=含注释 bit1=抗锯齿
	bool renderPage(int page, int widthPx, int heightPx, int flags, unsigned char **outData, int *outStride, int *outW, int *outH, QString &err);

	// brige 回填   最近的err  PDF_EDIT_ERR_* 与 UTF-8 消息
	int lastErrorCode() const { return m_lastCode; }
	QString lastErrorMessage() const { return m_lastMsg; }

private:
	bool openPath(const QString &path, const QString &password, int engine, QString &err);
	bool fail(int code, const QString &msg, QString &err);

	std::unique_ptr<IPdfDocument> m_doc;
	std::unique_ptr<QTemporaryFile> m_tmpFile;   // openFromMemory 落盘，随会话销毁
	QString m_engineName;                        // 实际引擎名（open 成功后更新）
	QString m_path;                              // 当前文档路径（setEngine 热切换用）
	QString m_password;                          // 当前文档密码（setEngine 热切换用）
	int m_lastCode = PDF_EDIT_OK;
	QString m_lastMsg;

};

} // namespace scpdf

#endif //PDF_VIEW_SESSION_H