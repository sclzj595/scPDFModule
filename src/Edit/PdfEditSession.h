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
#include <string>
#include <vector>

struct pdf_document;
struct fz_stream;
class QTimer;

namespace scpdf {

struct RedactPagePlan;   // PdfEditRedactOps.h（M7 脱敏计划，runRedactBatch 参数）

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
	// 取指定矩形内的原文（多行以 '\n' 连接；rect=null 表示整页）——仅供"双击就地编辑"预填
	bool textInRect(int page, const PdfEditRect *rect, QString &outText, QString &err);
	// 文本行度量：字号取命中字符 fz_stext_char::size 的中位数（即真实设置的字号，
	// 与"字框高度 x 0.8"的估算不同，中文字体的字框含很大上下伸部会估大）。
	// rect=null 表示整页；命中区域没有文字时返回 true 且各字段为 0。
	struct TextMetrics {
		double fontSizePt = 0.0;      // 实际字号（页面显示单位 pt）
		double lineHeightPt = 0.0;    // 行高：多行取相邻行顶差，单行取字框高度
		int lineCount = 0;
		int charCount = 0;
		int colorRgb = -1;            // 原文字色（0xRRGGBB，渲染采样）；-1 = 未能判定
	};
	bool textMetricsInRect(int page, const PdfEditRect *rect, TextMetrics &out, QString &err);
	// 就地改字（单点入口，两壳共用）：命中 rect 内的文字行 → 透明删除 → 原位按原字号/原字色/
	// 原行宽度重写。text 为空 = 只删除；超宽在原行宽度内换行；合并为 1 步撤销。
	// rect 用"行框"（一般是 TextMetrics/TextQuadsInRects 取到的行 bbox）。
	bool commitInlineText(int page, const PdfEditRect &rect, const QString &text, QString &err);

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

	// M7 覆盖改字 
	// 坐标均为页面显示坐标 pt（左上原点，含 /Rotate 与 CropBox）；
	// page=-1 仅 redactSearchText/replaceText 表示全部页，其余要求 0-based 指定页。
	bool redactRects(int page, const PdfEditRect *rects, int count, const PdfEditRedactOptions *opt, QString &err);
	bool redactQuads(int page, const PdfEditQuad *quads, int count, const PdfEditRedactOptions *opt, QString &err);
	bool redactSearchText(const QString &query, int page, const PdfEditRedactOptions *opt, QString &err);
	bool replaceText(const QString &oldText, const QString &newText, int page, const PdfEditTextStyle *style, QString &err);
	bool optimize(const PdfEditOptimizeOptions *opt, QString &err);

	// ---- 密码 / 历史字节预算（M7，PdfEditSession.cpp）----
	// SetPasswords：登记后续 Save/ExportBuffer（encryptMode=0 KEEP）沿用的 AES-256 密码/权限；
	// 不改当前工作副本、不记 Undo；ownerPassword 必须非空，userPassword 可空，UTF-8 均 <=127 字节
	bool setPasswords(const char *userPassword, const char *ownerPassword, unsigned int permissions, QString &err);
	// 历史预算：maxSteps<=0 不修改；maxSnapshotBytes<0 由 C API 拦截；0=不限；
	// 撤销/重做栈各自统计，超限按 FIFO 淘汰最旧快照（每个栈至少保留最近 1 步）
	void setHistoryLimit(int maxSteps, int maxSnapshotBytes);
	// 长任务重入保护：执行前 enterLongTask() 置 m_busy（重入返回 BUSY(-12)），
	// 作用域守卫（如 PdfEditRedactSession.cpp 的 LongTaskRelease）退出时调 leaveLongTask() 复位
	bool enterLongTask(QString &err);
	void leaveLongTask() { m_busy = false; }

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

	// ---- 会话层公共前置 / 收尾（M4~M7 各会话文件复用，错误文案与流程单点维护）----
	// 会话未打开统一返回 NOT_OPEN
	bool requireOpen(QString &err)
	{
		if (valid()) return true;
		return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
	}
	// 0-based 指定页校验：越界统一返回 INVALID_ARG（消息带有效范围）
	bool requirePage(int page, QString &err)
	{
		if (page >= 0 && page < m_pageCount) return true;
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
	}
	// 允许 page=-1（表示全部页）的页号校验
	bool requirePageOrAll(int page, QString &err)
	{
		if (page >= -1 && page < m_pageCount) return true;
		return fail(PDF_EDIT_ERR_INVALID_ARG,
					QStringLiteral("page 越界: %1（-1=全部页，否则 0~%2）").arg(page).arg(m_pageCount - 1), err);
	}
	// 成功收尾：lastCode=OK 并清 lastMsg；doneOk 额外清 err 并固定返回 true（便于 `return doneOk(err);`）
	void markOk()
	{
		m_lastCode = PDF_EDIT_OK;
		m_lastMsg.clear();
	}
	bool doneOk(QString &err)
	{
		markOk();
		err.clear();
		return true;
	}
	// 在 fz_try/fz_catch 保护下执行纯内核调用，异常消息写入 opErr（null 归一为空串）
	bool runMuOp(const std::function<bool(std::string &)> &op, std::string &opErr);
	// 长任务进度回调桥：把 progressCancelled 适配为 C 内核用的 int 回调（0=继续 1=取消）
	std::function<int(int, int, const char *)> progressBridge()
	{
		return [this](int done, int total, const char *stage) {
			return progressCancelled(done, total, stage) ? 1 : 0;
		};
	}
	// 失败/取消统一收尾：回滚快照 → 恢复 redo → 取消优先返回 CANCELLED，否则按 what 拼「what失败[: opErr]」
	bool abortMutation(bool cancelled, const QList<QByteArray> &redoKeep, const QString &what,
					   const QString &cancelMsg, const std::string &opErr, int failCode, QString &err);
	// M4：注解写入收尾（失败回滚并按 INTERNAL 报错，成功标记脏页）
	bool finishAnnotCreate(bool ok, const QString &msg, const QString &defaultMsg, int page, QString &err);
	// M7：脱敏批次公共流程（进度首检 → 拍快照 → 内核脱敏 → 失败/取消回滚，成功标脏页并收尾）
	bool runRedactBatch(const std::vector<RedactPagePlan> &plans, int fillRgb, int fill, int removeMetadata,
						const char *stage, int totalSteps, QString &err);
	// 保存/快照序列化前对含注解的页面统一 pdf_update_page（PdfEditAnnotOps.cpp）
	bool updateAnnotationAppearances(QString &err);
	// 修改失败时回滚刚压入的快照，并恢复事务/撤销/预览状态（事务内回滚事务起点并结束事务）
	void rollbackFailedMutation();

	// M7：历史字节预算（长任务重入保护 enterLongTask/leaveLongTask 已公开，见上方）
	void trimHistoryStack(QList<QByteArray> &stack);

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

   	// ---- M7 ----
	qint64 m_maxSnapshotBytes = 0;       // 0=不限（撤销/重做栈各自统计）
	bool m_busy = false;                 // 长任务执行中（重入返回 BUSY(-12)）
	QString m_lastOptimizeKey;           // 已成功 Optimize 的参数指纹（幂等；任何修改/重载后清空）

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
