#ifndef SC_CHAT_PDF_EDIT_API_H
#define SC_CHAT_PDF_EDIT_API_H

// ============================================================================
// scChatPdf v3 编辑 C API（方案：docs/EDIT_V3_PLAN.md，排期：docs/EDIT_V3_SCHEDULE.md）
//
// 冻结约定（与 v2 一致的 ABI 规则）：
//   1. 纯 C ABI，仅新增导出符号，不删改既有符号；v2 头 scChatPdfApi.h 保持字节级冻结。
//   2. 本头文件自 v3.0 冻结（tag v3.0）之后只允许追加，不得改签名/语义。
//      里程碑冻结（tag v1.2.0，2027-01-01）：M0~M6 已落地的接口（PdfView_* 与 M1~M6 的
//      PdfEdit_*）自 v1.2.0 起同样只允许追加；M7 接口（PdfEdit_RedactRects/
//      RedactQuads/RedactSearchText/ReplaceText/Optimize、PdfEdit_SetPasswords）在
//      tag v3.0 落地时已由桩转为真实实现，随后随本头一起冻结。
//   3. 结构体首字段固定 { int structSize; int version; }，调用方填
//      sizeof(结构体) 与 PDF_EDIT_API_VERSION；DLL 按 structSize 做兼容读取。
//   4. DLL 返回的内存（hits/quads/fields/annotations/buffer）必须用配套的
//      PdfEdit_Free* 释放，不得跨 CRT free。
//   5. 字符串一律 UTF-8；路径含中文按 UTF-8 传入。
//   6. 坐标一律"页面显示坐标 pt（左上原点，已含 /Rotate 与 CropBox）"，
//      与 v2 预览/搜索的 quad 一致。
//   7. 编辑会话（PdfEditHandle）须在同一线程创建、使用、销毁；
//      回调在该线程派发；M6 复审起允许回调内同步调用 PdfEdit_Close（C API 延后到最外层
//      API 返回时销毁，Overlay 直调路径排队销毁，见 docs/HOST_INTEGRATION.md），
//      但仍禁止在回调内销毁宿主预览对象。
//
// 实现状态（随排期推进）：
//   - 已实现（M1）：Open/Close/GetPageCount/GetPageInfo/IsModified/LastError/
//                   Undo/Redo/CanUndo/CanRedo/SetHistoryLimit/SetPageRotation/
//                   RotatePage/SetMetadata/Save/ExportBuffer/FreeBuffer
//   - 已实现（M2）：OpenFromMemory/DeletePages/MovePage/InsertBlankPage/InsertPdf/
//                   ExtractPages/SetCropBox/BeginBatch/EndBatch/CancelBatch；
//                   PdfView_*（Open/OpenFromMemory/Close/GetPageCount/GetPageInfo/
//                   SetEngine/GetEngineName/RenderPage/FreeImage/FindText）
//   - 已实现（M4）：PdfEdit_FindText/FreeHits/GetTextQuadsInRects/FreeQuads/
//                   AddTextMarkup/AddTextAnnot/AddFreeText/AddInk/AddShape/
//                   ListAnnotations/FreeAnnotations/DeleteAnnotation；
//                   PdfView_GetTextQuadsInRects（文本行几何仅 MuPDF 引擎实现）
//   - 已实现（M5）：PdfEdit_AddTextBox/AddImage/AddWatermark/FlattenAnnotations（2027-01-02 起矢量烘焙，
//                   PDF_EDIT_FLATTEN_RASTER 可回退整页栅格）/
//                   ResolveTextFont（字体复用/近似/兜底状态 + 保存时子集化）；
//   - 已实现（M6）：ListFormFields/FreeFormFields/SetFormFieldValue/FlattenForm/
//                   RenderPage/PdfModule_Preview_LoadFromMemory/ReloadFromMemory/
//                   BindPreview/SetAutoPreviewRefresh/RefreshPreview/SetTool/GetTool/
//                   SetChangedCallback/SetProgressCallback；Qt 预览控件内置编辑 overlay，
//                   Electron 插件（scpdf_addon.node）已暴露 M4/M5/M6 全量接口：FindText/
//                   GetTextQuadsInRects/AddTextMarkup/AddTextAnnot/AddFreeText/AddInk/AddShape/
//                   ListAnnotations/DeleteAnnotation/AddTextBox/AddImage/AddWatermark/
//                   FlattenAnnotations/ResolveTextFont 及 M6 的表单/渲染（见 sdk/electron/README.md）；
//   - 已实现（M7）：RedactRects/RedactQuads/RedactSearchText/ReplaceText/Optimize/SetPasswords
//                   （脱敏内核 PdfEditRedactOps + 会话层 PdfEditRedactSession；2027-01-02 起
//                   PdfEditRedactDeep 两阶段深层过滤：Tiling Pattern 周期预像 / ExtGState
//                   SMask 软蒙版 Form / Type3 未用 CharProcs 清空）、
//                   SetHistoryLimit 的 maxSnapshotBytes 字节预算 FIFO、长任务忙保护（重入返回 BUSY）与
//                   InsertPdf/Save 进度取消；Electron 插件补齐 6 个 M7 接口
//                   （editRedactRects/editRedactQuads/editRedactSearchText/editReplaceText/editOptimize/editSetPasswords）。
//   - 已追加（v3.0 之后）：PdfModule_Preview_SearchHighlight/GetHitCount/GetCurrentHit/Prev/Next/Clear；
//                   PdfModule_ExportHtmlToPdfEx（HTML 导出依赖治理：wkhtmltopdf 探测顺序/错误诊断/参数扩展/临时文件清理）。
//
//  @author  lzj  2026-12-28（M2 追加 MediaBox 字段与页面操作实现）
//  @author  lzj  2026-12-31（M4 实现查找/文本几何/标注，追加 PdfView_GetTextQuadsInRects 声明）
//  @author  lzj  2026-12-31（M5 实现文本框/图片/水印/展平 POC，追加 PdfEditFontMatchInfo 与 ResolveTextFont）
//  @author  lzj  2026-12-31（M6 实现表单字段/渲染/预览联动/工具模式/回调，仅更新实现状态注释）
//  @author  lzj  2027-01-01（Electron N-API 补齐 M4/M5 暴露，仅更新实现状态注释）
//  @author  lzj  2027-01-01（M0~M6 冻结基线 tag v1.2.0，仅补冻结约定说明）
//  @author  lzj  2027-01-02（M7 转真实实现：脱敏/改字/优化/密码/字节预算/长任务保护；仅更新注释与状态）
//  @author  lzj  2027-01-02（v3.0 之后追加预览搜索高亮/定位 5 接口与 v2 SearchText 高亮定位增强）
//  @author  lzj  2027-01-02（FlattenAnnotations 转矢量烘焙生产实现 + PDF_EDIT_FLATTEN_RASTER 回退；
//                  脱敏补 Pattern/SMask/Type3 深层过滤；仅更新注释、追加 1 个宏）
//  @author  lzj  2027-01-02（追加 PdfExportOptions 与 PdfModule_ExportHtmlToPdfEx：HTML 导出依赖治理）
// ============================================================================

#include "scChatPdfApi.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 结构体版本号（PdfEditHeader.version 填这个）
#define PDF_EDIT_API_VERSION 3

// ---------------------------------------------------------------------------
// 错误码：0 成功，负值失败
// ---------------------------------------------------------------------------
enum {
	PDF_EDIT_OK = 0,
	PDF_EDIT_ERR_INVALID_ARG   = -1,   // 参数非法（越界/空指针/structSize 不足）
	PDF_EDIT_ERR_NOT_OPEN      = -2,   // 会话未打开
	PDF_EDIT_ERR_PASSWORD      = -3,   // 文档需要密码
	PDF_EDIT_ERR_BAD_PASSWORD  = -4,   // 密码错误
	PDF_EDIT_ERR_PERMISSION    = -5,   // 文档权限不允许编辑
	PDF_EDIT_ERR_UNSUPPORTED   = -6,   // 接口未实现 / 引擎未编入当前库
	PDF_EDIT_ERR_IO            = -7,   // 读/写文件失败
	PDF_EDIT_ERR_CORRUPT       = -8,   // PDF 损坏或无法解析
	PDF_EDIT_ERR_CANCELLED     = -9,   // 被取消
	PDF_EDIT_ERR_OOM           = -10,  // 内存不足
	PDF_EDIT_ERR_STATE         = -11,  // 状态不允许（如无可撤销操作）
	PDF_EDIT_ERR_BUSY          = -12,  // 会话忙
	PDF_EDIT_ERR_INTERNAL      = -13   // 其它内部错误
};

// 句柄
typedef void* PdfEditHandle;
typedef void* PdfViewHandle;

// 结构体头部（所有 v3 结构体首字段）
typedef struct { int structSize; int version; } PdfEditHeader;

// ---------------------------------------------------------------------------
// 几何类型：页面显示坐标 pt，左上原点（与 v2 预览/搜索 quad 一致）
// ---------------------------------------------------------------------------
typedef struct { double x, y; } PdfEditPoint;
typedef struct { double x, y, w, h; } PdfEditRect;            // x/y = 左上角
typedef struct { PdfEditPoint ul, ur, ll, lr; } PdfEditQuad;  // 与搜索命中 quad 一致
typedef struct { unsigned char r, g, b, a; } PdfEditColor;    // a: 0~255

// 页面信息（输出结构体，DLL 负责填 header）
typedef struct {
	PdfEditHeader h;
	int    rotation;                 // 0 / 90 / 180 / 270
	double widthPt, heightPt;        // 显示尺寸（含旋转与 CropBox）
	double cropX, cropY;             // CropBox 原点（无 CropBox 时为 0）
	double cropWPt, cropHPt;         // CropBox 尺寸（无 CropBox 时为 0）
	/// 追加字段 MediaBox  用户空间坐标
	double mediaX, mediaY, mediaWPt, mediaHPt;
} PdfEditPageInfo;

// 文本命中（FindText 输出；quads 由 PdfEdit_FreeHits 释放）
typedef struct {
	int page;                        // 命中所在页
	int quadCount;                   // 命中片段数（一个命中可跨多段）
	PdfEditQuad* quads;
} PdfEditTextHit;

// ---------------------------------------------------------------------------
// 保存选项（mode 语义见 PdfEdit_Save 注释）
// ---------------------------------------------------------------------------
typedef struct {
	PdfEditHeader h;
	int          mode;               // 0=Auto（当前阶段等价 Full）1=Full 2=Incremental（失败自动回退 Full）
	int          garbage;            // 0~3，全量时对象回收/去重，默认 2
	int          compress;           // 0/1 流压缩，默认 1
	int          compressImages;     // 0/1
	int          compressFonts;      // 0/1
	int          makeBackup;         // 覆盖已有文件时先写 <out>.bak，默认 1
	int          preserveMetadata;   // 0/1，默认 1
	int          encryptMode;        // 0=保留原加密 1=去加密 2=重设加密(AES-256)
	const char*  userPassword;       // encryptMode==2 时生效
	const char*  ownerPassword;      // encryptMode==2 时生效
	unsigned int permissions;        // PDF_EDIT_PERM_* 位掩码，encryptMode==2 时生效
	int          linearize;          // 0/1 快速 Web 查看
} PdfEditSaveOptions;

// 优化/压缩选项（PdfEdit_Optimize，Phase 3）
typedef struct {
	PdfEditHeader h;
	int maxImageDpi;                 // 超过则降采样（0=不处理）
	int jpegQuality;                 // 1~100（0=不重编码）
	int removeMetadata;              // 0/1
} PdfEditOptimizeOptions;

// ---------------------------------------------------------------------------
// 标注/文本样式（Phase 2；数值语义与 docs/EDIT_V3_PLAN.md §3.6~3.7 一致）
// ---------------------------------------------------------------------------
typedef struct {
	PdfEditHeader h;
	PdfEditColor color;              // 线/填充主色
	PdfEditColor interiorColor;      // 形状填充（a=0 不填充）
	double strokeWidthPt;            // <=0 用默认
	double opacity;                  // 0=用预设默认（高亮 0.5，其余 1.0）；(0,1] 为实际透明度
	int    dash;                     // 0 实线 1 虚线
	double fontSizePt;               // 便签/FreeText 字号
	int    alignment;                // 0 左 1 中 2 右
	double rotationDeg;              // 旋转角
	// M6 复审追加（TEXTBOX 工具用；旧调用方按旧 structSize 传入时按 NULL/0 兼容）
	const char* fontPath;            // 字体请求（语义同 PdfEditTextStyle.fontPath；NULL=内置）
	int    bold;                     // 粗体（0/1；依赖字体）
} PdfEditAnnotStyle;

typedef struct {
	PdfEditHeader h;
	const char* fontPath;            // NULL=内置中文字体；@document；@name:xxx；@resolved:n；或 TTF/OTF/TTC 路径
	double fontSizePt;
	PdfEditColor color;
	int    bold;                     // 依赖字体（内置字体为 Regular）
	int    alignment;                // 0 左 1 中 2 右
	double lineHeight;               // 行高倍数，默认 1.2
	double opacity;                  // 0=用默认 1.0；(0,1] 为实际透明度
	int    autoWrap;                 // 1 自动换行
	int    backgroundRgb;            // -1 无背景；否则 0xRRGGBB
} PdfEditTextStyle;

typedef struct {
	PdfEditHeader h;
	const char* text;                // 文字水印（与 imgPath 二选一）
	const char* imgPath;             // 图片水印（PNG 透明/JPG）
	double fontSizePt;
	PdfEditColor color;
	double opacity;                  // 0=用默认 0.3；(0,1] 为实际透明度
	double rotationDeg;              // 默认 -45
	int    tile;                     // 0 居中单个 1 平铺
	double scale;                    // 图片水印缩放
	int    behindContent;            // 0 内容之上 1 内容之下
} PdfEditWatermarkStyle;

// 字体解析结果（M5，PdfEdit_ResolveTextFont 输出；调用前填 h.structSize = sizeof）
// status: 0 完全匹配(复用嵌入) 1 部分可用(嵌入子集缺字，整段 fallback)
//         2 外部匹配(本机同名字体) 3 近似替换(OFL 内置) 4 自定义字体文件 5 内置字体
typedef struct {
	PdfEditHeader h;
	int    status;
	int    coversAll;                // 1 = 请求文字全部字符都有字形
	int    embedded;                 // 1 = 直接复用文档内嵌入字体
	int    missingGlyphCount;        // 缺字数（status=1 时为原嵌入子集缺字数）
	double matchScore;               // 0~1，粗略匹配度，供 UI 排序/提示
	char   fontName[128];            // 命中字体名（UTF-8）
	char   token[64];                // 传给 PdfEditTextStyle.fontPath 的令牌 "@resolved:<n>"
	char   message[512];             // UI 提示（UTF-8）
} PdfEditFontMatchInfo;

// 文本行度量（就地改字用；调用前填 h.structSize = sizeof）
// fontSizePt 取命中字符的真实字号（fz_stext_char::size 中位数），
// 不要再用"字框高度 x 0.8"估算——中文字体字框含较大上下伸部，会系统性估大。
typedef struct {
	PdfEditHeader h;
	double fontSizePt;               // 实际字号（页面显示单位 pt）；无文字时为 0
	double lineHeightPt;             // 行高（多行取相邻行顶差，单行取字框高度）
	int    lineCount;                // 命中文本行数
	int    charCount;                // 命中字符数
	int    colorRgb;                 // 原文字色 0xRRGGBB（渲染采样；-1 = 未判定，调用方用默认色）
} PdfEditTextMetrics;

// 脱敏选项（真实移除内容）
typedef struct {
	PdfEditHeader h;
	int fillRgb;                     // 0xRRGGBB 填充色，默认 0x000000
	int removeMetadata;              // 0/1 顺带清理元数据
	int fill;                        // 1 填充色块 0 透明删除
} PdfEditRedactOptions;

// 表单字段（ListFormFields 输出）
typedef struct {
	PdfEditHeader h;
	int page;                        // 字段所在页（-1 跨页）
	PdfEditRect rect;                // 字段矩形（页面显示坐标）
	int type;                        // 0 文本 1 复选 2 单选 3 下拉 4 签名
	int readOnly;
	const char* name;                // 字段名（UTF-8）
	const char* value;               // 当前值（UTF-8）
} PdfEditFormFieldInfo;

// 注解信息（ListAnnotations 输出）
typedef struct {
	PdfEditHeader h;
	int page;                        // 所在页
	int annotType;                   // PDF 注解类型枚举值
	PdfEditRect rect;                // 注解矩形（页面显示坐标）
	const char* content;             // 注解文本内容（可为空）
} PdfEditAnnotInfo;

// 权限位（保存 encryptMode==2 时使用，与 PDF 规范权限位一致）
enum {
	PDF_EDIT_PERM_PRINT     = 1 << 2,
	PDF_EDIT_PERM_MODIFY    = 1 << 3,
	PDF_EDIT_PERM_COPY      = 1 << 4,
	PDF_EDIT_PERM_ANNOTATE  = 1 << 5,
	PDF_EDIT_PERM_FORM      = 1 << 8,
	PDF_EDIT_PERM_ASSEMBLE  = 1 << 10,
	PDF_EDIT_PERM_PRINT_HQ  = 1 << 11,
	// 默认全开（含 ACCESSIBILITY 位 1<<9）
	PDF_EDIT_PERM_DEFAULT   = (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) |
							  (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11)
};

// ---------------------------------------------------------------------------
// 生命周期 / 查询
// ---------------------------------------------------------------------------

// 打开 PDF 编辑会话（内存工作副本，不改原文件）。
// password 可传 NULL/""；需要密码而未提供返回 PDF_EDIT_ERR_PASSWORD；
// 密码错误返回 PDF_EDIT_ERR_BAD_PASSWORD；无编辑权限返回 PDF_EDIT_ERR_PERMISSION。
PDF_API int  PdfEdit_Open(const char* pdfPath, const char* password,
						  PdfEditHandle* outHandle, char* err, int errLen);

// 从内存打开（如宿主自下载的字节流）
PDF_API int  PdfEdit_OpenFromMemory(const void* data, int len, const char* password,
									PdfEditHandle* outHandle, char* err, int errLen);

// 关闭并释放会话（未保存的修改丢弃；Undo 历史一并释放）
PDF_API void PdfEdit_Close(PdfEditHandle h);

// 页数；句柄非法返回 0
PDF_API int  PdfEdit_GetPageCount(PdfEditHandle h);

// 页面信息；out->h 由 DLL 填写
PDF_API int  PdfEdit_GetPageInfo(PdfEditHandle h, int page, PdfEditPageInfo* out);

// 1 = 有未保存修改；0 = 与打开/上次保存一致；句柄非法返回 0
PDF_API int  PdfEdit_IsModified(PdfEditHandle h);

// 最近一次失败的错误信息（UTF-8，保证 '\0' 结尾），返回写入字节数；无错误返回 0
PDF_API int  PdfEdit_LastError(PdfEditHandle h, char* buf, int bufLen);

// ---------------------------------------------------------------------------
// 撤销 / 重做
// ---------------------------------------------------------------------------

// 撤销上一步修改；无可撤销返回 PDF_EDIT_ERR_STATE
PDF_API int  PdfEdit_Undo(PdfEditHandle h);
// 重做；无可重做返回 PDF_EDIT_ERR_STATE
PDF_API int  PdfEdit_Redo(PdfEditHandle h);
// 1/0
PDF_API int  PdfEdit_CanUndo(PdfEditHandle h);
PDF_API int  PdfEdit_CanRedo(PdfEditHandle h);
// 历史步数 / 快照字节预算（快照法，默认 20 步、字节不限）。
// maxSteps > 0 生效、<= 0 不修改；maxSnapshotBytes：撤销/重做栈各自允许的快照总字节上限，
// 0 = 不限，< 0 返回 PDF_EDIT_ERR_INVALID_ARG；超限按 FIFO 淘汰最旧快照（每个栈至少保留最近 1 步）。
// 调小预算立即裁剪已有历史，不触发快照序列化。
PDF_API int  PdfEdit_SetHistoryLimit(PdfEditHandle h, int maxSteps, int maxSnapshotBytes);

// 批量事务：Begin 到 End 之间的多次修改合并为一步撤销；Cancel 回滚到 Begin 前
PDF_API int  PdfEdit_BeginBatch(PdfEditHandle h, const char* name);
PDF_API int  PdfEdit_EndBatch(PdfEditHandle h);
PDF_API int  PdfEdit_CancelBatch(PdfEditHandle h);

// ---------------------------------------------------------------------------
// 保存
// ---------------------------------------------------------------------------

// 保存到 outPath。写临时文件 + 原子替换；目标已存在且 makeBackup=1 时先写 <out>.bak。
// mode: 0=Auto（当前阶段等价 Full；后续按改动类型自动选增量）、1=Full、2=Incremental
//       （仅追加型改动安全；失败自动回退 Full）。
// opt 可传 NULL（等价默认：Full、garbage=2、compress=1、makeBackup=1、保留原加密）。
// 加密：encryptMode=0 保留基线的加密状态；若原文档加密但当前工作副本已因 undo/redo/cancelBatch/
// 失败回滚重载为明文，原密码/权限不可恢复，返回 PDF_EDIT_ERR_STATE(-11)，请显式改 1 去加密或 2 重设密码。
// 显式 encryptMode=2 保存成功后，会话记住该次密码/权限，后续 KEEP 按该次设置重新加密输出（即使工作副本
// 仍是旧密文或明文）；encryptMode=1 保存成功后基线视为明文，后续 KEEP 输出明文。
// 若调用过 PdfEdit_SetPasswords，则 encryptMode=0 也按该设置重新加密输出（见 PdfEdit_SetPasswords）。
// 成功后撤销历史清空、IsModified 归零。
PDF_API int  PdfEdit_Save(PdfEditHandle h, const char* outPath,
						  const PdfEditSaveOptions* opt, char* err, int errLen);

// 序列化当前工作副本到内存（不落盘；供宿主做预览刷新/上传）。
// encryptMode 语义与 PdfEdit_Save 相同（含 0=保留原加密时的 STATE 校验）。
// *outData 用 PdfEdit_FreeBuffer 释放。
PDF_API int  PdfEdit_ExportBuffer(PdfEditHandle h, const PdfEditSaveOptions* opt,
								  void** outData, int* outLen, char* err, int errLen);
PDF_API void PdfEdit_FreeBuffer(void* data);

// 设置后续 Save/ExportBuffer（encryptMode=0 KEEP）沿用的 AES-256 密码与权限；独立生效：
// 不修改当前工作副本、不新增 Undo 步、不影响 IsModified。
// 校验：ownerPassword 必须非空（NULL/"" -> INVALID_ARG）；userPassword 可 NULL/""（打开无需密码）；
// 两者 UTF-8 均不超过 127 字节；permissions 取 PDF_EDIT_PERM_* 位掩码。
// 交互：KEEP -> 按本设置重设 AES-256；Save/Export encryptMode=1 -> 明文并清除本记录；
// encryptMode=2 -> 以该次选项覆盖本记录（详见 PdfEdit_Save 注释）。
PDF_API int  PdfEdit_SetPasswords(PdfEditHandle h, const char* userPassword,
								  const char* ownerPassword, unsigned int permissions);

// ---------------------------------------------------------------------------
// 页面 / 文档操作（M2）
// ---------------------------------------------------------------------------

PDF_API int  PdfEdit_DeletePages(PdfEditHandle h, const int* pages, int count);
PDF_API int  PdfEdit_MovePage(PdfEditHandle h, int from, int to);

// 绝对角度：degrees ∈ {0,90,180,270}（已实现的 M1 接口）
PDF_API int  PdfEdit_RotatePage(PdfEditHandle h, int page, int degrees);
PDF_API int  PdfEdit_SetPageRotation(PdfEditHandle h, int page, int degrees);

PDF_API int  PdfEdit_InsertBlankPage(PdfEditHandle h, int at, double widthPt, double heightPt);
// pages 传 NULL/count=0 表示插入全部页
PDF_API int  PdfEdit_InsertPdf(PdfEditHandle h, int at, const char* srcPath,
							   const char* srcPassword, const int* pages, int count,
							   char* err, int errLen);
PDF_API int  PdfEdit_ExtractPages(PdfEditHandle h, const int* pages, int count,
								  const char* outPath, const PdfEditSaveOptions* opt,
								  char* err, int errLen);
PDF_API int  PdfEdit_SetCropBox(PdfEditHandle h, int page, const PdfEditRect* rect); // NULL 重置

// key: "title"/"author"/"subject"/"keywords"/"creator"/"producer"；
// value 传 "" 删除该键。中文自动转 UTF-16BE 写入 Info 字典。
PDF_API int  PdfEdit_SetMetadata(PdfEditHandle h, const char* key, const char* value);

// ---------------------------------------------------------------------------
// 查找与文本几何（M4）
// ---------------------------------------------------------------------------

// page = -1 搜全部页；caseSensitive 仅部分引擎支持；hits 用 PdfEdit_FreeHits 释放
PDF_API int  PdfEdit_FindText(PdfEditHandle h, const char* query, int page,
							  int caseSensitive, PdfEditTextHit** outHits, int* outCount,
							  char* err, int errLen);
PDF_API void PdfEdit_FreeHits(PdfEditTextHit* hits, int count);

// 取页面指定矩形内的文本 quads（框选高亮/涂黑用）；rects 传 NULL/count=0 表示整页；
// quads 用 PdfEdit_FreeQuads 释放
PDF_API int  PdfEdit_GetTextQuadsInRects(PdfEditHandle h, int page,
										 const PdfEditRect* rects, int rectCount,
										 PdfEditQuad** outQuads, int* outCount,
										 char* err, int errLen);
PDF_API void PdfEdit_FreeQuads(PdfEditQuad* quads);

// 取页面指定矩形内的原文（UTF-8，供“双击就地编辑”预填）：rect 传 NULL = 整页；
// 命中字符按 MuPDF 行序拼接，多行以 '\n' 连接。
// 两段式取值：buf==NULL 或 bufLen<=0 时只回填 *outLen（所需字节数，不含终止符），返回 OK；
// 否则按 UTF-8 截断拷贝（最多 bufLen-1 字节）并以 '\0' 结尾，*outLen = 实际写入字节数。
PDF_API int  PdfEdit_GetTextInRect(PdfEditHandle h, int page, const PdfEditRect* rect,
								   char* buf, int bufLen, int* outLen,
								   char* err, int errLen);

// 取页面指定矩形内的文本度量（真实字号/行高）：rect 传 NULL = 整页；
// out 由调用方填 h.structSize = sizeof(PdfEditTextMetrics)，区域无文字时返回 OK 且 fontSizePt=0。
PDF_API int  PdfEdit_GetTextMetricsInRect(PdfEditHandle h, int page, const PdfEditRect* rect,
										  PdfEditTextMetrics* out, char* err, int errLen);

// 就地改字（单点入口，Qt/Electron 两壳共用）：rect 内的文字行 → 透明删除 → 原位按原字号、
// 原字色、原行宽度重写新内容；text 为空串 = 只删除该行；超出原行宽度时在原行宽度内换行；
// 整次操作合并为 1 步撤销。rect 一般传 TextMetrics/GetTextQuadsInRects 取到的行 bbox。
PDF_API int  PdfEdit_CommitInlineText(PdfEditHandle h, int page, const PdfEditRect* rect,
									  const char* text, char* err, int errLen);

// ---------------------------------------------------------------------------
// 标注 / 水印 / 签名（M4~M5）
// ---------------------------------------------------------------------------

// kind: 0 高亮 1 下划线 2 删除线 3 波浪线
PDF_API int  PdfEdit_AddTextMarkup(PdfEditHandle h, int page,
								   const PdfEditQuad* quads, int quadCount,
								   int kind, const PdfEditAnnotStyle* style);
PDF_API int  PdfEdit_AddTextAnnot(PdfEditHandle h, int page, PdfEditPoint at,
								  const char* text, const PdfEditAnnotStyle* style);
PDF_API int  PdfEdit_AddFreeText(PdfEditHandle h, int page, PdfEditRect rect,
								 const char* text, const PdfEditAnnotStyle* style);
// 分段手绘/签名：strokeStarts[k] 为第 k 段起点偏移，段长 = 下一 起点 - 起点
PDF_API int  PdfEdit_AddInk(PdfEditHandle h, int page,
							const PdfEditPoint* points, int pointCount,
							const int* strokeStarts, int strokeCount,
							const PdfEditAnnotStyle* style);
// shape: 0 线 1 箭头 2 矩形 3 椭圆
PDF_API int  PdfEdit_AddShape(PdfEditHandle h, int page, int shape,
							  PdfEditRect rect, const PdfEditAnnotStyle* style);
PDF_API int  PdfEdit_AddImage(PdfEditHandle h, int page, PdfEditRect rect,
							  const char* imgPath, double opacity, int keepAspect); // opacity<=0 用默认 1.0
PDF_API int  PdfEdit_AddWatermark(PdfEditHandle h, const PdfEditWatermarkStyle* style,
								  const int* pages, int pageCount); // pages=NULL/count=0 全部页
PDF_API int  PdfEdit_ListAnnotations(PdfEditHandle h, int page,
									 PdfEditAnnotInfo** out, int* count); // page=-1 全部页
PDF_API void PdfEdit_FreeAnnotations(PdfEditAnnotInfo* list, int count);
PDF_API int  PdfEdit_DeleteAnnotation(PdfEditHandle h, int page, int annotIndex);
// 展平注解（2027-01-02 生产化）：
// flags: 0 = 矢量烘焙（默认）—— 把每个注解的 /AP 外观流作为 Form XObject 按 /Rect 映射
//            烘焙进页面内容流并移除 /Annots（保留矢量与文字，单页体积小）；
//        PDF_EDIT_FLATTEN_RASTER(1) = 整页 2x 栅格化（旧 POC 行为，保真度兜底/兼容）。
// 目标页含表单 Widget 时自动先整表展平（等价 PdfEdit_FlattenForm）再烘焙其余注解；
// 隐藏/NoView 注解不烘焙、Popup/Link 等无外观交互注解仅移除；无注解页跳过；
// 越界页/未知 flags 位 -> INVALID_ARG 且不修改文档。
// 进度回调返回非 0 -> CANCELLED(-9) 并回滚（undo/redo 栈保持调用前状态）；成功合并 1 步 Undo；
// 长任务执行期间重入 -> BUSY(-12)。栅格模式页面超限（单边>8192px 或总像素>64M）-> INTERNAL。
#define PDF_EDIT_FLATTEN_RASTER 0x1
PDF_API int  PdfEdit_FlattenAnnotations(PdfEditHandle h, const int* pages, int pageCount, int flags);

// ---------------------------------------------------------------------------
// 文本框 / 表单 / 脱敏 / 优化（M5~M7）
// ---------------------------------------------------------------------------

PDF_API int  PdfEdit_AddTextBox(PdfEditHandle h, int page, PdfEditRect rect,
								const char* text, const PdfEditTextStyle* style);
// 解析“和原文一样”的字体：fontRequest = NULL/"" 内置；"@document" 复用原文字体；
// "@name:<字体名>" 按名字找（文档嵌入→系统同名→近似）；也可传 TTF/OTF/TTC 路径。
// rect 可选（用于定位原文字体所在区域，NULL 时取页面首段文字）；text 用于字符覆盖检查。
// 返回结果中的 token 记录原始字体请求，可直接作为后续 PdfEditTextStyle.fontPath 传入；
// 令牌在当前文档版本内有效（undo/redo/replaceDoc 后失效），绘制时仍会按目标页与实际文字重新校验覆盖。
PDF_API int  PdfEdit_ResolveTextFont(PdfEditHandle h, int page, const PdfEditRect* rect,
									 const char* fontRequest, const char* text,
									 PdfEditFontMatchInfo* out);
PDF_API int  PdfEdit_ListFormFields(PdfEditHandle h, PdfEditFormFieldInfo** out, int* count);
PDF_API void PdfEdit_FreeFormFields(PdfEditFormFieldInfo* fields, int count);
PDF_API int  PdfEdit_SetFormFieldValue(PdfEditHandle h, const char* fieldName, const char* value);
PDF_API int  PdfEdit_FlattenForm(PdfEditHandle h, int flags);
// 脱敏（真实移除内容，不重排）：Redact 注解 + pdf_apply_redaction 删除相交文本/矢量/图片，
// 再按 opt 填色块（fill=1，fillRgb=0xRRGGBB）或透明删除（fill=0）。
// opt=NULL -> 默认 {fillRgb=0x000000, removeMetadata=0, fill=1}；structSize 不足 -> INVALID_ARG。
// rects/quads 为页面显示坐标 pt（含 /Rotate 与 CropBox）；count<=0、空指针、w/h<=0、退化 quad -> INVALID_ARG；
// page 为 0-based 指定页（RedactSearchText 的 page=-1 表示全部页；忽略大小写与 FindText 默认一致）。
// 每次调用合并 1 步 Undo；进度回调返回非 0 -> CANCELLED(-9) 并完整回滚（undo/redo 栈与调用前一致）；
// 长任务执行期间重入 -> BUSY(-12)。removeMetadata=1 清 trailer /Info 与 catalog /Metadata(XMP)。
// 已知边界：主内容流由 MuPDF pdf_apply_redaction 处理；Pattern 瓦片单元、ExtGState /SMask 软蒙版
// Form 内部、Type3 字形 CharProcs 由 PdfEditRedactDeep 两阶段补充过滤（脱敏前按 CTM 映射局部脱敏
// Pattern/SMask 流，脱敏后清空未被显示引用的 CharProc）。局限：仅为词法级扫描（深度上限 12、
// 单流访问上限 64、任务上限 4096），超过 512 个平铺单元或 1024 个预像矩形时退化为整单元脱敏；
// Type3 仅按单字节编码（/Differences）映射字符码，无 /Differences 的字体保守跳过；仅作用于
// RedactRects/RedactQuads/RedactSearchText（ReplaceText 透明脱敏同链路）。
PDF_API int  PdfEdit_RedactRects(PdfEditHandle h, int page,
								 const PdfEditRect* rects, int count,
								 const PdfEditRedactOptions* opt);
PDF_API int  PdfEdit_RedactQuads(PdfEditHandle h, int page,
								 const PdfEditQuad* quads, int count,
								 const PdfEditRedactOptions* opt);
PDF_API int  PdfEdit_RedactSearchText(PdfEditHandle h, const char* query,
									  int page /*-1=全部*/, const PdfEditRedactOptions* opt);
// 覆盖式改字（不重排）：FindText(oldText, 忽略大小写) 命中 quads -> 逐处透明脱敏 ->
// 原命中外接矩形内叠加 newText（单行；超宽先按比例缩字号，下限原字号 50%，仍超宽裁剪到 bbox）。
// style 可空；fontPath 为空默认 "@document"（原文字体优先，缺字回退走 ResolveTextFont 既有链路）；
// fontSizePt<=0 按首段字高*0.85 估算；newText 为空等价只删除旧词。
// 0 命中 -> OK 且不改会话（不压 Undo、不清 redo）；成功 1 步 Undo；失败/取消回滚并恢复 redo。
PDF_API int  PdfEdit_ReplaceText(PdfEditHandle h, const char* oldText, const char* newText,
								 int page, const PdfEditTextStyle* style);
// 优化（压缩工作副本，一步 Undo）：maxImageDpi>0 按页面有效 DPI 降采样；
// jpegQuality 1~100 只重编「原本有损」的彩色/灰度图为 JPEG（无损图保持 Flate 无损，保护截图文字与 SMask；
// 带 /SMask 主图保留 mask、二值/蒙版图跳过；新图必须更小才替换）；removeMetadata=1 清 Info+XMP；
// 最后按 garbage=3/compress=1 全量重写并明文重开工作副本（原加密文档若需 KEEP 保存请先
// SetPasswords 或 Save/Export 用 encryptMode=2/1）。
// opt=NULL -> 全 0（仅回收/压缩）；maxImageDpi 0~2400、jpegQuality 0~100，负值/越界 -> INVALID_ARG。
// 同一工作副本相同参数重复调用为 no-op（幂等，不重复降质）；任何修改/撤销/重做后重新生效。
// 进度回调可取消（CANCELLED + 回滚）；长任务重入 -> BUSY(-12)。
PDF_API int  PdfEdit_Optimize(PdfEditHandle h, const PdfEditOptimizeOptions* opt,
							  char* err, int errLen);

// ---------------------------------------------------------------------------
// 预览联动 / 编辑工具模式（M6；Qt Widgets 宿主）
// ---------------------------------------------------------------------------

// 从内存加载/重载预览（尽量保留当前页/缩放/视图模式）
PDF_API int  PdfModule_Preview_LoadFromMemory(PdfHandle h, const void* data, int len,
											  char* errMsg, int errBufLen);
PDF_API int  PdfModule_Preview_ReloadFromMemory(PdfHandle h, const void* data, int len,
												char* errMsg, int errBufLen);
// 绑定编辑会话与预览：默认编辑后自动导出 buffer 并刷新预览
PDF_API int  PdfEdit_BindPreview(PdfEditHandle hEdit, PdfHandle hPreview);
PDF_API int  PdfEdit_SetAutoPreviewRefresh(PdfEditHandle hEdit, int enabled);
PDF_API int  PdfEdit_RefreshPreview(PdfEditHandle hEdit);

// 工具模式（手势层内置在预览控件；宿主只切换工具/传样式）
// tool: 0 NONE 1 SELECT_TEXT 2 HIGHLIGHT 3 UNDERLINE 4 STRIKEOUT 5 REDACT_RECT
//       6 NOTE 7 TEXTBOX 8 INK 9 SHAPE_LINE 10 SHAPE_RECT 11 SHAPE_ELLIPSE
//       12 IMAGE 13 FORM_FIELD 14 INLINE_TEXT（就地改字）
//       15 SQUIGGLY 16 SHAPE_ARROW 17 REWRITE（框选后由宿主弹框改写）
//       18 FREE_TEXT（框选后弹输入写 FreeText 注解）
PDF_API int  PdfEdit_SetTool(PdfEditHandle hEdit, int tool, const PdfEditAnnotStyle* annotStyle);
PDF_API int  PdfEdit_GetTool(PdfEditHandle hEdit);

// 变更回调（reason: 0 内容变化 1 undo/redo 状态 2 选区变化 3 待定对象）
typedef void (*PdfEditChangedCallback)(PdfEditHandle hEdit, int reason, void* userData);
PDF_API int  PdfEdit_SetChangedCallback(PdfEditHandle hEdit, PdfEditChangedCallback cb, void* userData);

// 长任务进度（返回 0 继续，非 0 取消）；Save 的取消检查均在写盘前完成，取消不会落盘
typedef int (*PdfEditProgressCallback)(int done, int total, const char* stage, void* userData);
PDF_API int  PdfEdit_SetProgressCallback(PdfEditHandle hEdit, PdfEditProgressCallback cb, void* userData);

// ---------------------------------------------------------------------------
// 无窗口视图（Electron / QML / 自绘宿主；M1 后续 + M4）
// 渲染输出 RGBA8888（与 Canvas ImageData 字节序一致），stride 可能 > width*4；
// 每个 handle 同一时刻只在一个工作线程使用。
// ---------------------------------------------------------------------------

typedef struct {
	const unsigned char* data;       // RGBA8888
	int width;
	int height;
	int stride;                      // 每行字节数
	int format;                      // 0 = RGBA8888
} PdfImageView;

typedef struct {
	PdfEditHeader h;
	int    rotation;
	double widthPt, heightPt;
	double cropX, cropY;
	double cropWPt, cropHPt;
} PdfViewPageInfo;

// page 一律 1-based（1..GetPageCount）；PdfView_FindText 的 page 传 -1（或任意 <0）表示全部页；
// PdfView_GetPageInfo 要求调用方先填 out->h.structSize = sizeof(PdfViewPageInfo)。
// engine: 0 Auto / 1 Poppler / 2 MuPDF（与 PdfModule_Preview_SetEngine 一致）
PDF_API int  PdfView_Open(const char* pdfPath, const char* password, int engine,
						  PdfViewHandle* outHandle, char* err, int errLen);
PDF_API int  PdfView_OpenFromMemory(const void* data, int len, const char* password, int engine,
									PdfViewHandle* outHandle, char* err, int errLen);
PDF_API void PdfView_Close(PdfViewHandle h);
PDF_API int  PdfView_GetPageCount(PdfViewHandle h);
PDF_API int  PdfView_GetPageInfo(PdfViewHandle h, int page, PdfViewPageInfo* out);
PDF_API void PdfView_SetEngine(PdfViewHandle h, int engine);
PDF_API int  PdfView_GetEngineName(PdfViewHandle h, char* buf, int bufLen);

// 渲染整页到新分配 RGBA 缓冲；尺寸由调用方按"显示尺寸×缩放×DPR"算好传入；
// flags: bit0=含注释 bit1=抗锯齿；图像用 PdfView_FreeImage 释放
PDF_API int  PdfView_RenderPage(PdfViewHandle h, int page, int widthPx, int heightPx,
								int flags, PdfImageView* out, char* err, int errLen);
PDF_API void PdfView_FreeImage(PdfImageView* view);
PDF_API int  PdfView_FindText(PdfViewHandle h, const char* query, int page,
							  int caseSensitive, PdfEditTextHit** outHits, int* outCount,
							  char* err, int errLen);

// 取页面指定矩形内的文本行 quads（框选高亮/脱敏用）；rects 传 NULL/count=0 表示整页；
// page 为 1-based；quads 用 PdfEdit_FreeQuads 释放。
// 当前仅 MuPDF 引擎实现（Poppler 返回 PDF_EDIT_ERR_UNSUPPORTED）。
PDF_API int  PdfView_GetTextQuadsInRects(PdfViewHandle h, int page,
										 const PdfEditRect* rects, int rectCount,
										 PdfEditQuad** outQuads, int* outCount,
										 char* err, int errLen);

// 渲染编辑会话当前工作副本的指定页（不落盘；Electron 编辑态预览用）
PDF_API int  PdfEdit_RenderPage(PdfEditHandle hEdit, int page, int widthPx, int heightPx,
								int flags, PdfImageView* out, char* err, int errLen);

// ---------------------------------------------------------------------------
// 预览搜索高亮/定位（v3.0 之后追加；Qt Widgets 宿主）
// 与 v2 PdfModule_Preview_SearchText 共用命中缓存：SearchText 现在也会高亮全部命中并定位第 1 个。
// 命中坐标按页面显示坐标换算，支持单页/连续模式与缩放；换文档/重载/进入编辑或脏页刷新会清空。
// ---------------------------------------------------------------------------
// 搜索全部页（忽略大小写）并高亮命中、滚动定位到第 1 个命中；返回命中总数（>=0）；
// query 为空/未命中/未附加预览返回 0（同时清空旧高亮与命中缓存）；query=NULL 返回 0。
PDF_API int  PdfModule_Preview_SearchHighlight(PdfHandle h, const char* query);
// 当前搜索命中总数；无搜索/无命中返回 0
PDF_API int  PdfModule_Preview_SearchGetHitCount(PdfHandle h);
// 当前命中序号（0-based）；无命中返回 -1
PDF_API int  PdfModule_Preview_SearchGetCurrentHit(PdfHandle h);
// 上一个/下一个命中（循环），定位滚动并重绘高亮；返回新的当前序号（无命中返回 -1）
PDF_API int  PdfModule_Preview_SearchPrev(PdfHandle h);
PDF_API int  PdfModule_Preview_SearchNext(PdfHandle h);
// 清除搜索命中缓存与高亮并重绘；返回 0
PDF_API int  PdfModule_Preview_SearchClear(PdfHandle h);

// ---------------------------------------------------------------------------
// HTML 导出依赖治理（v3.0 之后追加；与 v2 PdfModule_ExportHtmlToPdf 共用导出内核）
// 背景：HTML→PDF 依赖外部 wkhtmltopdf（不随 DLL 分发）。v2 接口保持原签名与语义，
// 从未找到/启动失败/超时/非零退出/产物无效等路径统一给出可诊断的中文错误信息。
// 二进制探测顺序（找不到时错误信息列出已搜索位置）：
//   1) 本结构 wkPath（显式指定；找不到直接失败，不静默回退）
//   2) 环境变量 SCPDF_WKHTMLTOPDF
//   3) scChatPdf.ini [HtmlExport] wkPath（配置文件可用环境变量 SCPDF_CONFIG_INI 指向其它路径）
//   4) 程序目录：<app>/wkhtmltopdf(.exe)、bin/、tools/、wkhtmltopdf/bin/
//   5) 系统 PATH
// ini 其它可选项（[HtmlExport]）：timeoutMs / dpi / zoom / disableSmartShrinking / extraArgs。
// ---------------------------------------------------------------------------
#define PDF_EXPORT_OPT_DISABLE_SMART_SHRINKING 0x1u
typedef struct {
	PdfEditHeader h;
	const char*   wkPath;     // NULL/"" 自动探测（见上）；指定后找不到直接失败
	int           timeoutMs;  // 0=自动（3000 + jsDelayMs + 7000）；>=1000 显式超时；其余非法
	int           dpi;        // 0=不传；1~4800 -> --dpi
	double        zoom;       // 0=不传；(0,10] -> --zoom
	unsigned int  flags;      // bit0 PDF_EXPORT_OPT_DISABLE_SMART_SHRINKING -> --disable-smart-shrinking
	const char*   extraArgs;  // 追加参数（QProcess::splitCommand 解析；位于标准参数后、输入/输出路径前）
} PdfExportOptions;

// HTML 导出（扩展版）。返回 0 成功，-1 失败（errMsg 写入具体原因）。
// conf=NULL 用默认配置（A4 纵向 210x297mm、边距 10mm、jsDelayMs=0）；
// opt=NULL 等价 v2 默认行为（仍读环境变量与 scChatPdf.ini 配置）。
// opt 非空时校验 opt->h.structSize >= sizeof(PdfExportOptions) 且 version == PDF_EDIT_API_VERSION，
// 不满足或字段越界（timeoutMs/dpi/zoom/flags 未知位）-> -1 且 errMsg 说明参数错误。
// 临时 HTML 目录每次调用独立创建并在返回前删除；输出先写同目录临时文件并校验 %PDF 头，
// 成功后才替换 outPath（先备份旧文件，替换失败回滚），失败不破坏已有 outPath。
PDF_API int  PdfModule_ExportHtmlToPdfEx(PdfHandle h, const char* html, const char* outPath,
										 const PdfExportConf* conf, const PdfExportOptions* opt,
										 char* errMsg, int errBufLen);

#ifdef __cplusplus
}
#endif

#endif // SC_CHAT_PDF_EDIT_API_H
