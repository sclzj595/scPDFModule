#ifndef PDF_EDIT_SESSION_H
#define PDF_EDIT_SESSION_H

// v3 编辑会话：MuPDF pdf_document 的内存工作副本
//
// 线程规则（与 MuPdfDocument 相同）：会话必须在创建它的线程使用与销毁。
// 所有修改只作用于内存对象，不触碰原文件；保存走 PdfEditSave 的原子写。

#include "scChatPdfEditApi.h"

#include "muPDF/MuPdfContext.h"
#include "PdfEditFontProvider.h"
#include "PdfEditFormOps.h"
#include "PdfEditRenderOps.h"

#include <QByteArray>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <vector>

struct pdf_document;
struct fz_stream;
class QTimer;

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

	// ---- 表单 / 编辑态渲染（M6，PdfEditFormOps.cpp + PdfEditRenderOps.cpp）----
	// 枚举表单字段：同名多 widget 按字段名去重；无表单返回空且 true
	bool listFormFields(std::vector<FormFieldRecord> &out, QString &err);
	// 设置字段值：更新同名全部 widget 并刷新外观；只读/签名/非法值返回对应错误码
	bool setFormFieldValue(const QString &fieldName, const QString &value, QString &err);
	// 按页面显示坐标精确命中实际 widget（overlay 表单点击用；不依赖合并后的字段矩形）
	FormHitStatus findFormFieldAt(int page, double x, double y,
								  QString &name, QString &value, int &type, QString &err);
	// 单选/下拉字段可选值（UTF-8 文本；用于 overlay 选择框而非自由输入）
	bool formFieldOptions(const QString &fieldName, QVector<QString> &options, QString &err);
	bool formFieldDisplayValue(const QString &fieldName, const QString &rawValue,
							   QString &display, QString &err);
	// 展平表单：MuPDF pdf_bake_document 矢量烘焙（widgets 转页面内容并移除 AcroForm）
	bool flattenForm(int flags, QString &err);
	// 渲染工作副本指定页为 RGBA8888（page 0-based；缓冲由调用方 free）
	bool renderPage(int page, int widthPx, int heightPx, int flags,
					EditRenderBuffer &out, QString &err);

	// ---- 预览联动 / 工具 / 回调（M6）----
	using PreviewReloadFn = std::function<bool(const QByteArray &, QString &)>;
	// 脏页钩子：返回 true 表示预览已用会话渲染器局部重绘指定页（免整篇序列化/重载）
	using PreviewDirtyFn = std::function<bool(const QVector<int> &)>;
	// 绑定预览刷新钩子（C API 层传入捕获 QPointer<PdfModuleCore> 的 lambda）
	bool bindPreview(PreviewReloadFn reload, QString &err);
	void setPreviewDirtySink(PreviewDirtyFn fn) { m_previewDirtyFn = std::move(fn); }
	// 解绑前脏页回写检查：预览仍绑定本会话渲染器时才整篇重载（宿主已加载新文档则跳过）
	void setPreviewFlushCheck(std::function<bool()> fn) { m_previewFlushCheck = std::move(fn); }
	void unbindPreview();
	// 宿主加载了其它文档时仅解除绑定（不向旧预览回写脏页/不触发刷新）
	void detachPreviewBinding();
	// 打开自动刷新时若存在未刷新的脏页/结构变更，会立即补刷一次
	void setAutoPreviewRefresh(bool enabled);
	// 预览侧清理钩子（移除 overlay/释放桥接对象；unbind/close 时调用一次）
	void setPreviewCleanup(std::function<void()> cleanup) { m_previewCleanup = std::move(cleanup); }
	bool autoPreviewRefresh() const { return m_autoPreviewRefresh; }
	bool hasPreview() const { return static_cast<bool>(m_previewReload); }
	// 立即刷新预览：内容级变更优先走脏页局部刷新；页树/结构变更或显式强制时走明文整篇重载
	bool refreshPreview(QString &err);
	// 工具状态（0~13，见 scChatPdfEditApi.h）；style 可空保留默认
	bool setTool(int tool, const PdfEditAnnotStyle *annotStyle, QString &err);
	int tool() const { return m_tool; }
	const PdfEditAnnotStyle &toolAnnotStyle() const { return m_toolStyle; }
	// 工具状态变化时通知预览 overlay（QPointer 捕获在桥接层保证安全）
	void setToolSink(std::function<void(int, const PdfEditAnnotStyle &)> sink);
	// 变更回调（reason: 0 内容变化 1 undo/redo 状态 2 选区变化）
	void setChangedCallback(PdfEditChangedCallback cb, void *userData);
	void notifyChanged(int reason);
	// 当前是否处于宿主回调（Changed/Progress）内（供 C API 判断 Close 是否需要延后销毁）
	bool inCallback() const { return m_callbackDepth > 0; }
	// C API 句柄包装指针（回调返回给宿主的 PdfEditHandle；直接使用 Session 时为空则回退 this）
	void setPublicHandle(void *handle) { m_publicHandle = handle; }
	// 长任务进度回调（返回非 0 取消）
	void setProgressCallback(PdfEditProgressCallback cb, void *userData);
	bool progressCancelled(int done, int total, const char *stage);
	// 批量事务结束/回滚后补发一次变更与预览刷新
	void markModified();                  // 内容变化：全部页脏（非结构变更）
	void markModifiedPage(int page);      // 指定 0-based 页内容变化
	void markStructureModified();         // 页树/旋转/裁剪等结构变化：下次整篇重载
	void markSelectionChanged();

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
	// 修改失败时回滚刚压入的快照，并恢复事务/撤销/预览状态（事务内回滚事务起点并结束事务）
	void rollbackFailedMutation();

	// 结构变更之后  重读页树
	bool refreshPageCount();
	// 预览防抖定时器（100ms 单次触发；懒创建，close/析构释放）
	void schedulePreviewRefresh();
	void stopPreviewTimer();
	// 预览脏状态助手
	void markModifiedInternal(int dirtyPage, bool structure);
	void invalidatePreviewAll(bool structure);
	void clearPreviewDirty();
	QVector<int> dirtyPageList() const;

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
	bool m_documentEncrypted = false;   // 当前工作副本是否加密（重载明文快照后为 false）
	bool m_sourceEncrypted = false;     // 当前基线/原文档是否加密（决定 KEEP 保存语义）
	// 显式重设加密保存成功后记住的基线密码/权限：后续 KEEP 按上次保存的设置重新加密输出
	bool m_baselineReencrypted = false;
	QByteArray m_baselineUserPwd;
	QByteArray m_baselineOwnerPwd;
	unsigned int m_baselinePermissions = PDF_EDIT_PERM_DEFAULT;
	QString m_password;

	int m_lastCode = PDF_EDIT_OK;
	QString m_lastMsg;

	// ---- M6：预览联动 / 工具 / 回调（私有实现区）----
	PreviewReloadFn m_previewReload;
	PreviewDirtyFn m_previewDirtyFn;
	std::function<bool()> m_previewFlushCheck;
	std::function<void()> m_previewCleanup;
	QTimer *m_previewTimer = nullptr;
	bool m_autoPreviewRefresh = true;
	bool m_previewDirty = false;
	bool m_structureDirty = false;       // 页数/尺寸/旋转/裁剪变化：需要整篇重载
	bool m_allPagesDirty = false;        // 所有页内容脏（可走脏页钩子或整篇重载）
	bool m_forceFullPreview = false;     // unbind/显式强制走整篇重载
	QSet<int> m_dirtyPages;              // 内容级脏页（0-based）
	bool m_batchChanged = false;
	bool m_inNotify = false;
	int m_callbackDepth = 0;             // 宿主回调嵌套深度（Changed/Progress）
	void *m_publicHandle = nullptr;
	QByteArray m_toolFontPath;           // m_toolStyle.fontPath 的持有缓冲

	PdfEditChangedCallback m_changedCb = nullptr;
	void *m_changedUser = nullptr;
	PdfEditProgressCallback m_progressCb = nullptr;
	void *m_progressUser = nullptr;

	int m_tool = 0;
	PdfEditAnnotStyle m_toolStyle{};
	std::function<void(int, const PdfEditAnnotStyle &)> m_toolSink;
};

} // namespace scpdf

#endif // PDF_EDIT_SESSION_H
