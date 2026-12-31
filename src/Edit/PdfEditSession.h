#ifndef PDF_EDIT_SESSION_H
#define PDF_EDIT_SESSION_H

// v3 编辑会话：MuPDF pdf_document 的内存工作副本
//
// 线程规则（与 MuPdfDocument 相同）：会话必须在创建它的线程使用与销毁。
// 所有修改只作用于内存对象，不触碰原文件；保存走 PdfEditSave 的原子写。

#include "scChatPdfEditApi.h"

#include "muPDF/MuPdfContext.h"
#include "PdfEditFontProvider.h"

#include <QByteArray>
#include <QString>
#include <QVector>

struct pdf_document;
struct fz_stream;

namespace scpdf {

class PdfEditSession
{
public:
	PdfEditSession();
	~PdfEditSession();

	PdfEditSession(const PdfEditSession &) = delete;
	PdfEditSession &operator=(const PdfEditSession &) = delete;

	// ---- 生命周期 ----
	// 打开文件（读入内存 → pdf_open_document_with_stream）；
	// 校验密码与 FZ_PERMISSION_EDIT；成功后 m_baseline = 原始字节。
	bool open(const QString &path, const QString &password, QString &err);
	void close();
	bool valid() const { return m_doc != nullptr; }

	// ---- 查询 ----
	int pageCount() const { return m_pageCount; }
	bool isModified() const { return m_modified; }
	bool getPageInfo(int page, PdfEditPageInfo &out, QString &err);

	// 最近一次失败的错误（PDF_EDIT_ERR_* 与 UTF-8 消息），供桥接层回填
	int lastErrorCode() const { return m_lastCode; }
	QString lastErrorMessage() const { return m_lastMsg; }

	// ---- 修改（M1 核心）----
	// 绝对角度 0/90/180/270
	bool setPageRotation(int page, int degrees, QString &err);
	// key: title/author/subject/keywords/creator/producer；value 空 = 删除
	bool setMetadata(const QString &key, const QString &value, QString &err);

	// M2 页面操作
	// 文档操作（M2，实现在 PdfEditPageOps.cpp）  pages 按任意顺序传入，内部规范化（升序、去重、越界报错）
	bool deletePages(const int* pages, int count, QString &err);
	bool movePage(int from, int to, QString &err);
	bool insertBlankPage(int at, double widthPt, double heightPt, QString &err);
	// 打开源PDF   跟工作副本不是一个 graft 页面对象后插入；pages=NULL/count=0 表示全部页
	bool insertPdf(int at, const QString &srcPath, const QString &srcPassword, const int* pages, int count, QString &err);
	// 提取 不修改 工作副本 new 新tmp doc  graft 序列化  原子写入进outPath
	bool extractPages(const int* pages, int count, const QString &outPath, const PdfEditSaveOptions &opt, QString &err);
	// rect -> 显示pt  左上的原点  定位  nullptr 就是重置 CropBox
	bool setCropBox(int page, const PdfEditRect* rect, QString &err);

	// memory里面去打开 M1 收尾的
	// data 从 brige  deep  copy  （fz_open_memory  挂引用  这层buffer）
	bool openFromMemory(const QByteArray &data, const QString &password, QString &err);

	// 事务
	// 压一次  参考mysql 事务  失败就回滚  成功就清空redo
	bool beginBatch(const char* name, QString &err);
	bool endBatch(QString &err);
	bool cancelBatch(QString &err);     // 弹出事务前快照  重置  = 回滚

	// ---- 撤销 / 重做（快照法）----
	bool undo();
	bool redo();
	bool canUndo() const { return !m_undo.isEmpty(); }
	bool canRedo() const { return !m_redo.isEmpty(); }
	void setMaxSteps(int steps) { m_maxSteps = steps < 1 ? 1 : steps; }
	int maxSteps() const { return m_maxSteps; }

	// ---- 查找与文本几何（M4，PdfEditContentOps.cpp）----
	// 页号为 0-based；-1 表示全部页。quads 为页面显示坐标 pt（含 /Rotate 与 CropBox）。
	struct TextHit {
		int page = -1;                  // 0-based
		QVector<PdfEditQuad> quads;     // 一个命中可跨多段（换行/跨样式）
	};
	// caseSensitive=true 精确匹配（FZ_SEARCH_EXACT），false 忽略大小写（FZ_SEARCH_IGNORE_CASE）
	bool findText(const QString &query, int page, bool caseSensitive, QVector<TextHit> &hits, QString &err);
	// 取指定矩形内的文本行 quad（按文本行聚合；rects=null/count<=0 表示整页）
	bool textQuadsInRects(int page, const PdfEditRect *rects, int rectCount, QVector<PdfEditQuad> &outQuads, QString &err);

	// ---- 标注（M4，PdfEditAnnotOps.cpp）----
	// kind: 0 高亮 1 下划线 2 删除线 3 波浪线；quads 显示坐标
	bool addTextMarkup(int page, const PdfEditQuad *quads, int quadCount, int kind, const PdfEditAnnotStyle *style, QString &err);
	// 便签：at = 图标左上角（显示坐标），图标固定 20×20pt
	bool addTextAnnot(int page, PdfEditPoint at, const QString &text, const PdfEditAnnotStyle *style, QString &err);
	// FreeText：rect 显示坐标；style.fontSizePt / alignment / rotationDeg 生效
	bool addFreeText(int page, PdfEditRect rect, const QString &text, const PdfEditAnnotStyle *style, QString &err);
	// 多笔画手绘：strokeStarts[k] 为第 k 段在 points 中的起点偏移
	bool addInk(int page, const PdfEditPoint *points, int pointCount, const int *strokeStarts, int strokeCount, const PdfEditAnnotStyle *style, QString &err);
	// shape: 0 线 1 箭头 2 矩形 3 椭圆；线/箭头取 rect 左上→右下
	bool addShape(int page, int shape, PdfEditRect rect, const PdfEditAnnotStyle *style, QString &err);
	// 注解列表：page=-1 全部页；rect 为显示坐标；content 为 UTF-8 文本
	struct AnnotInfo {
		int page = -1;
		int annotType = 0;
		PdfEditRect rect{};
		QString content;
	};
	bool listAnnotations(int page, QVector<AnnotInfo> &out, QString &err);
	// 删除注解：annotIndex 为该页注解顺序号（0-based，与 ListAnnotations 单页顺序一致）
	bool deleteAnnotation(int page, int annotIndex, QString &err);

	// ---- 内容叠加（M5，PdfEditOverlaySession.cpp + PdfEditOverlayOps.cpp）----
	// 文本框：rect 显示坐标（左上原点）；text UTF-8；style 为空用默认样式
	bool addTextBox(int page, PdfEditRect rect, const QString &text, const PdfEditTextStyle *style, QString &err);
	// 图片：imgPath 本地路径（Qt QFile 读入，规避 Windows 中文路径）；rect 显示坐标
	bool addImage(int page, PdfEditRect rect, const QString &imgPath, double opacity, int keepAspect, QString &err);
	// 水印：文字/图片二选一；pages=nullptr/count=0 全部页，页码 0-based
	bool addWatermark(const PdfEditWatermarkStyle *style, const int *pages, int pageCount, QString &err);
	// 展平注解 POC：整页 2x 栅格化后删除 /Annots（原文字保留，仅注解烘焙进页面）
	bool flattenAnnotations(const int *pages, int pageCount, int flags, QString &err);
	// 字体解析状态查询（不修改文档）：out 由调用方填 h.structSize 后传入
	bool resolveTextFont(int page, const PdfEditRect *rect, const char *fontRequest,
						 const QString &text, PdfEditFontMatchInfo &out, QString &err);

	// ---- 序列化 / 保存 ----
	// 按调用方选项序列化当前工作副本（Save 与 ExportBuffer 共用）
	// subsetFonts=true 时先明文重开临时文档执行 pdf_subset_fonts 再按 opt 写出；
	// 快照/撤销/重做传 false（保留完整字形，避免 undo 后缺字）。
	bool serializeCurrent(const PdfEditSaveOptions &opt, QByteArray &out, QString &err, bool subsetFonts = false);
	// 原子写文件；成功后清空历史、基线更新、IsModified 归零
	bool saveToFile(const QString &path, const PdfEditSaveOptions &opt, QString &err);

private:
	// 从字节流装载 pdf_document（含密码/权限校验开关）
	bool replaceDocFromData(const QByteArray &data, bool needAuth, QString &err);
	// 变更前序列化当前状态压入撤销栈、清空重做栈；失败则拒绝本次修改
	bool snapshotBeforeMutation(QString &err);
	// 快照序列化选项：明文（去加密）、garbage=0，保证重载无需密码且对象忠实
	PdfEditSaveOptions snapshotOptions() const;
	void closeDoc();
	bool fail(int code, const QString &msg, QString &err);
	// 保存/快照序列化前对含注解的页面统一 pdf_update_page（PdfEditAnnotOps.cpp）
	bool updateAnnotationAppearances(QString &err);
	// 注解修改失败时回滚刚压入的快照（事务内回滚事务起点并结束事务）
	void rollbackFailedMutation();

	// 结构变更之后  重读页树
	bool refreshPageCount();

	MuPdfContext m_ctx;
	PdfEditFontProvider m_fonts;        // M5：字体缓存/解析令牌；closeDoc 时必须先于 m_doc 释放
	pdf_document *m_doc = nullptr;
	fz_stream *m_stream = nullptr;      // 文档另持有的流引用，析构时最后释放
	QByteArray m_currentData;           // fz_open_memory 引用的字节缓冲，必须先于流/文档释放
	QByteArray m_baseline;              // 打开/上次保存时刻的基线字节

	QList<QByteArray> m_undo;
	QList<QByteArray> m_redo;
	int m_maxSteps = 20;

	bool m_inBatch = false;

	int m_pageCount = 0;
	bool m_modified = false;
	bool m_documentEncrypted = false;   // 打开时原 PDF 是否加密（保留加密保存时跳过子集化）
	QString m_password;

	int m_lastCode = PDF_EDIT_OK;
	QString m_lastMsg;
};

} // namespace scpdf

#endif // PDF_EDIT_SESSION_H
