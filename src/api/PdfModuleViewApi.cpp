// ============================================================================
// scChatPdf v3 无窗口视图 C API 桥接（include/scChatPdfEditApi.h「无窗口视图」段）
//
// 面向 Electron / QML / 自绘宿主：文档能力全部来自 Engine 层 IPdfDocument
// （PdfEngineFactory 按 engine 参数分发 MuPDF / Poppler），本文件只做
// 句柄校验 / 0-based↔1-based 转换 / 错误码映射 / 内存与坐标口径转换。
//
// 口径约定（与头文件冻结规则一致）：
//   - page 一律 1-based（Engine 层是 0-based，在此 +1/-1）
//   - 坐标一律"页面显示 pt（左上原点，含 /Rotate 与 CropBox）"；搜索命中
//     quad 来自 Engine 层"未旋转 top-left pt"，在此按页 rotation 换算
//   - 渲染输出 RGBA8888（QImage::Format_RGBA8888 字节序，Canvas 直接可用）
//   - DLL 分配的内存（image/hits）用配套 PdfView_FreeImage / PdfEdit_FreeHits
//     释放，分配器统一 std::malloc/std::free（与 FreeBuffer 一致，不跨 CRT）
//
// 线程约定：同一 handle 的所有调用（含 Close）必须发生在同一线程；
// Engine 层 QT_DEBUG 下有 ownerThread 断言兜底。
// ============================================================================

#include "scChatPdfEditApi.h"

#include "PdfEngineFactory.h"
#include "PdfEngineTypes.h"

#include <QImage>
#include <QRectF>
#include <QSizeF>
#include <QString>

#include <cstdlib>
#include <cstring>
#include <memory>

#if SCPDF_HAS_MUPDF || SCPDF_HAS_POPPLER
#define SCPDF_HAS_VIEWDOC 1
#endif

namespace {

void setErr(char *err, int errLen, const char *msg)
{
    if (!err || errLen <= 0) {
        return;
    }
    if (!msg) {
        msg = "";
    }
    std::strncpy(err, msg, static_cast<size_t>(errLen - 1));
    err[errLen - 1] = '\0';
}

void setErrUtf8(char *err, int errLen, const QString &msg)
{
    setErr(err, errLen, msg.toUtf8().constBegin());
}

int unsupported(char *err, int errLen)
{
    setErr(err, errLen, "v3 该接口尚未实现（见 docs/EDIT_V3_SCHEDULE.md M2~M7）");
    return PDF_EDIT_ERR_UNSUPPORTED;
}

#if SCPDF_HAS_VIEWDOC

struct PdfViewSession
{
    std::unique_ptr<scpdf::IPdfDocument> doc;
    scpdf::PdfEngineId pendingEngine = scpdf::PdfEngineId::Auto; // SetEngine 暂存（下次 Open 生效语义）
};

PdfViewSession *session(PdfViewHandle h)
{
    return reinterpret_cast<PdfViewSession *>(h);
}

// PdfErrorCode -> PDF_EDIT_ERR_*
int mapErr(const scpdf::PdfError &e)
{
    switch (e.code) {
    case scpdf::PdfErrorCode::None:            return PDF_EDIT_OK;
    case scpdf::PdfErrorCode::InvalidArgument: return PDF_EDIT_ERR_INVALID_ARG;
    case scpdf::PdfErrorCode::NotOpen:         return PDF_EDIT_ERR_NOT_OPEN;
    case scpdf::PdfErrorCode::OpenFailed:      return PDF_EDIT_ERR_CORRUPT;
    case scpdf::PdfErrorCode::PasswordRequired:return PDF_EDIT_ERR_PASSWORD;
    case scpdf::PdfErrorCode::BadPassword:     return PDF_EDIT_ERR_BAD_PASSWORD;
    case scpdf::PdfErrorCode::Corrupt:         return PDF_EDIT_ERR_CORRUPT;
    case scpdf::PdfErrorCode::Unsupported:     return PDF_EDIT_ERR_UNSUPPORTED;
    case scpdf::PdfErrorCode::RenderFailed:    return PDF_EDIT_ERR_INTERNAL;
    case scpdf::PdfErrorCode::Cancelled:       return PDF_EDIT_ERR_CANCELLED;
    case scpdf::PdfErrorCode::OutOfMemory:     return PDF_EDIT_ERR_OOM;
    default:                                   return PDF_EDIT_ERR_INTERNAL;
    }
}

bool validEngine(int engine)
{
    return engine >= 0 && engine <= 2;
}

// 未旋转 top-left pt 矩形 -> 显示 pt 矩形（/Rotate 顺时针显示；dispW/H = fz_bound_page 显示尺寸）
QRectF toDisplayRect(const QRectF &r, int rot, double dispW, double dispH)
{
    rot = ((rot % 360) + 360) % 360;
    if (rot == 0) {
        return r;
    }
    const bool swap = (rot == 90 || rot == 270);
    const double wu = swap ? dispH : dispW;   // 未旋转页宽
    const double hu = swap ? dispW : dispH;   // 未旋转页高
    switch (rot) {
    case 90:  return QRectF(hu - r.y() - r.height(), r.x(), r.height(), r.width());
    case 180: return QRectF(wu - r.x() - r.width(), hu - r.y() - r.height(), r.width(), r.height());
    case 270: return QRectF(r.y(), wu - r.x() - r.width(), r.height(), r.width());
    }
    return r;
}

void fillQuad(PdfEditQuad &q, const QRectF &r)
{
    q.ul.x = r.left();  q.ul.y = r.top();
    q.ur.x = r.right(); q.ur.y = r.top();
    q.ll.x = r.left();  q.ll.y = r.bottom();
    q.lr.x = r.right(); q.lr.y = r.bottom();
}

#endif // SCPDF_HAS_VIEWDOC

} // namespace

// ---------------------------------------------------------------------------
// 生命周期 / 查询
// ---------------------------------------------------------------------------

PDF_API int PdfView_Open(const char *pdfPath, const char *password, int engine,
                         PdfViewHandle *outHandle, char *err, int errLen)
{
#if SCPDF_HAS_VIEWDOC
    if (!pdfPath || !outHandle) {
        setErr(err, errLen, "参数非法");
        return PDF_EDIT_ERR_INVALID_ARG;
    }
    if (!validEngine(engine)) {
        setErr(err, errLen, "engine 取值非法（0 Auto / 1 Poppler / 2 MuPDF）");
        return PDF_EDIT_ERR_INVALID_ARG;
    }
    scpdf::PdfOpenOptions opt;
    opt.password = password ? QString::fromUtf8(password) : QString();
    opt.engine = static_cast<scpdf::PdfEngineId>(engine);
    scpdf::PdfError perr;
    auto doc = scpdf::PdfEngineFactory::open(QString::fromUtf8(pdfPath), opt, perr);
    if (!doc) {
        setErrUtf8(err, errLen, perr.message.isEmpty() ? QStringLiteral("打开 PDF 失败") : perr.message);
        return mapErr(perr);
    }
    auto *s = new (std::nothrow) PdfViewSession();
    if (!s) {
        setErr(err, errLen, "内存不足");
        return PDF_EDIT_ERR_OOM;
    }
    s->doc = std::move(doc);
    s->pendingEngine = opt.engine;
    *outHandle = reinterpret_cast<PdfViewHandle>(s);
    return PDF_EDIT_OK;
#else
    (void)pdfPath; (void)password; (void)engine; (void)outHandle;
    return unsupported(err, errLen);
#endif
}

PDF_API int PdfView_OpenFromMemory(const void *data, int len, const char *password, int engine,
                                   PdfViewHandle *outHandle, char *err, int errLen)
{
    (void)data; (void)len; (void)password; (void)engine; (void)outHandle;
    return unsupported(err, errLen);
}

PDF_API void PdfView_Close(PdfViewHandle h)
{
#if SCPDF_HAS_VIEWDOC
    delete session(h);
#else
    (void)h;
#endif
}

PDF_API int PdfView_GetPageCount(PdfViewHandle h)
{
#if SCPDF_HAS_VIEWDOC
    PdfViewSession *s = session(h);
    return s && s->doc ? s->doc->pageCount() : 0;
#else
    (void)h;
    return 0;
#endif
}

PDF_API int PdfView_GetPageInfo(PdfViewHandle h, int page, PdfViewPageInfo *out)
{
#if SCPDF_HAS_VIEWDOC
    PdfViewSession *s = session(h);
    if (!s || !s->doc || !out || page < 1 || page > s->doc->pageCount()) {
        return PDF_EDIT_ERR_INVALID_ARG;
    }
    scpdf::PdfError perr;
    QSizeF sz;
    if (!s->doc->pageSize(page - 1, sz, perr)) {
        return mapErr(perr);
    }
    out->h.structSize = static_cast<int>(sizeof(PdfViewPageInfo));
    out->h.version = PDF_EDIT_API_VERSION;
    out->rotation = s->doc->pageRotation(page - 1);
    out->widthPt = sz.width();
    out->heightPt = sz.height();
    // P0 口径：显示尺寸即输出尺寸（未旋转 fitz bounds 已含 /Rotate 与 CropBox）
    out->cropX = 0.0;
    out->cropY = 0.0;
    out->cropWPt = sz.width();
    out->cropHPt = sz.height();
    return PDF_EDIT_OK;
#else
    (void)h; (void)page; (void)out;
    return unsupported(err, errLen);
#endif
}

PDF_API void PdfView_SetEngine(PdfViewHandle h, int engine)
{
#if SCPDF_HAS_VIEWDOC
    PdfViewSession *s = session(h);
    if (s && validEngine(engine)) {
        // 当前 handle 的文档引擎已随 Open 定死；暂存值供后续 OpenFromMemory 重开语义使用
        s->pendingEngine = static_cast<scpdf::PdfEngineId>(engine);
    }
#else
    (void)h; (void)engine;
#endif
}

PDF_API int PdfView_GetEngineName(PdfViewHandle h, char *buf, int bufLen)
{
#if SCPDF_HAS_VIEWDOC
    PdfViewSession *s = session(h);
    if (!s || !s->doc || !buf || bufLen <= 0) {
        return 0;
    }
    const QByteArray utf8 = s->doc->info().engineName.toUtf8();
    int n = qMin<int>(utf8.size(), bufLen - 1);
    std::memcpy(buf, utf8.constData(), static_cast<size_t>(n));
    buf[n] = '\0';
    return n;
#else
    (void)h; (void)buf; (void)bufLen;
    return 0;
#endif
}

// ---------------------------------------------------------------------------
// 渲染 / 查找
// ---------------------------------------------------------------------------

PDF_API int PdfView_RenderPage(PdfViewHandle h, int page, int widthPx, int heightPx,
                               int flags, PdfImageView *out, char *err, int errLen)
{
#if SCPDF_HAS_VIEWDOC
    PdfViewSession *s = session(h);
    if (!s || !s->doc || !out || page < 1 || page > s->doc->pageCount()) {
        setErr(err, errLen, "参数非法（句柄/页码）");
        return PDF_EDIT_ERR_INVALID_ARG;
    }
    if (widthPx <= 0 || heightPx <= 0) {
        setErr(err, errLen, "渲染尺寸非法");
        return PDF_EDIT_ERR_INVALID_ARG;
    }
    scpdf::PdfRenderSpec spec;
    spec.page = page - 1;
    spec.targetSize = QSize(widthPx, heightPx);
    spec.annotations = (flags & 1) != 0;
    spec.antialias = (flags & 2) != 0;
    spec.bandHeightPx = 0;

    scpdf::PdfError perr;
    scpdf::PdfRenderResult result;
    if (!s->doc->render(spec, result, perr)) {
        setErrUtf8(err, errLen, perr.message.isEmpty() ? QStringLiteral("渲染失败") : perr.message);
        return mapErr(perr);
    }
    const QImage rgba = result.image.convertToFormat(QImage::Format_RGBA8888);
    if (rgba.isNull() || rgba.width() <= 0 || rgba.height() <= 0) {
        setErr(err, errLen, "渲染输出为空");
        return PDF_EDIT_ERR_INTERNAL;
    }

    const int stride = rgba.bytesPerLine();
    const size_t bytes = static_cast<size_t>(stride) * rgba.height();
    unsigned char *buf = static_cast<unsigned char *>(std::malloc(bytes));
    if (!buf) {
        setErr(err, errLen, "内存不足");
        return PDF_EDIT_ERR_OOM;
    }
    std::memcpy(buf, rgba.constBits(), bytes);

    out->data = buf;
    out->width = rgba.width();
    out->height = rgba.height();
    out->stride = stride;
    out->format = 0; // RGBA8888
    return PDF_EDIT_OK;
#else
    (void)h; (void)page; (void)widthPx; (void)heightPx; (void)flags; (void)out;
    return unsupported(err, errLen);
#endif
}

PDF_API void PdfView_FreeImage(PdfImageView *view)
{
#if SCPDF_HAS_VIEWDOC
    if (view && view->data) {
        std::free(const_cast<unsigned char *>(view->data));
        view->data = nullptr;
        view->width = 0;
        view->height = 0;
        view->stride = 0;
        view->format = 0;
    }
#else
    (void)view;
#endif
}

PDF_API int PdfView_FindText(PdfViewHandle h, const char *query, int page,
                             int caseSensitive, PdfEditTextHit **outHits, int *outCount,
                             char *err, int errLen)
{
#if SCPDF_HAS_VIEWDOC
    PdfViewSession *s = session(h);
    if (!s || !s->doc || !outHits || !outCount || !query) {
        setErr(err, errLen, "参数非法");
        return PDF_EDIT_ERR_INVALID_ARG;
    }
    *outHits = nullptr;
    *outCount = 0;

    scpdf::PdfError perr;
    QVector<scpdf::PdfSearchHit> found;
    if (!s->doc->search(QString::fromUtf8(query), caseSensitive != 0, found, perr)) {
        // 大小写敏感等引擎不支持的能力不算致命失败：按 0 命中返回
        if (perr.code == scpdf::PdfErrorCode::Unsupported) {
            return PDF_EDIT_OK;
        }
        setErrUtf8(err, errLen, perr.message.isEmpty() ? QStringLiteral("搜索失败") : perr.message);
        return mapErr(perr);
    }

    QVector<scpdf::PdfSearchHit> filtered;
    filtered.reserve(found.size());
    for (const auto &hit : found) {
        if (page < 0 || hit.page == page - 1) {
            filtered.push_back(hit);
        }
    }
    if (filtered.isEmpty()) {
        return PDF_EDIT_OK;
    }

    const int count = filtered.size();
    PdfEditTextHit *hits = static_cast<PdfEditTextHit *>(std::calloc(static_cast<size_t>(count), sizeof(PdfEditTextHit)));
    if (!hits) {
        setErr(err, errLen, "内存不足");
        return PDF_EDIT_ERR_OOM;
    }
    for (int i = 0; i < count; ++i) {
        const auto &src = filtered[i];
        // Engine 层 0-based -> C API 1-based
        hits[i].page = src.page + 1;
        hits[i].quadCount = src.rectsPt.size();
        PdfEditQuad *quads = nullptr;
        if (hits[i].quadCount > 0) {
            quads = static_cast<PdfEditQuad *>(std::calloc(static_cast<size_t>(hits[i].quadCount), sizeof(PdfEditQuad)));
            if (!quads) {
                // 回滚已分配段，避免泄漏
                for (int k = 0; k < i; ++k) {
                    std::free(hits[k].quads);
                }
                std::free(hits);
                setErr(err, errLen, "内存不足");
                return PDF_EDIT_ERR_OOM;
            }
            // 命中 rect 是未旋转 pt，换算到显示 pt
            scpdf::PdfError szErr;
            QSizeF sz;
            const int rot = s->doc->pageRotation(src.page);
            if (!s->doc->pageSize(src.page, sz, szErr)) {
                sz = QSizeF(0, 0);
            }
            for (int q = 0; q < hits[i].quadCount; ++q) {
                fillQuad(quads[q], toDisplayRect(src.rectsPt[q], rot, sz.width(), sz.height()));
            }
        }
        hits[i].quads = quads;
    }
    *outHits = hits;
    *outCount = count;
    return PDF_EDIT_OK;
#else
    (void)h; (void)query; (void)page; (void)caseSensitive; (void)outHits; (void)outCount;
    return unsupported(err, errLen);
#endif
}
