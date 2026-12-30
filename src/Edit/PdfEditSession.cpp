#include "PdfEditSession.h"
#include "PdfEditSave.h"

#include "muPDF/MuPdfErrorMap.h"

#include <QFile>
#include <QThread>

#include <mupdf/pdf.h>

namespace scpdf {

namespace {

// 元数据键 → Info 字典标准键
bool metadataKeyName(const QString &key, pdf_obj **out)
{
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("title"))          { *out = PDF_NAME(Title);    return true; }
    if (k == QLatin1String("author"))         { *out = PDF_NAME(Author);   return true; }
    if (k == QLatin1String("subject"))        { *out = PDF_NAME(Subject);  return true; }
    if (k == QLatin1String("keywords"))       { *out = PDF_NAME(Keywords); return true; }
    if (k == QLatin1String("creator"))        { *out = PDF_NAME(Creator);  return true; }
    if (k == QLatin1String("producer"))       { *out = PDF_NAME(Producer); return true; }
    return false;
}

} // namespace

PdfEditSession::PdfEditSession()
{
}

PdfEditSession::~PdfEditSession()
{
    close();
}

bool PdfEditSession::fail(int code, const QString &msg, QString &err)
{
    m_lastCode = code;
    m_lastMsg = msg;
    err = msg;
    return false;
}

void PdfEditSession::closeDoc()
{
    if (m_doc) {
        fz_drop_document(m_ctx.get(), reinterpret_cast<fz_document *>(m_doc));
        m_doc = nullptr;
    }
    if (m_stream) {
        fz_drop_stream(m_ctx.get(), m_stream);
        m_stream = nullptr;
    }
    // 流/文档已释放，缓冲可以安全清空
    m_currentData = QByteArray();
    m_pageCount = 0;
}

void PdfEditSession::close()
{
    closeDoc();
    m_undo.clear();
    m_redo.clear();
    m_inBatch = false;
    m_modified = false;
    m_baseline = QByteArray();
    m_lastCode = PDF_EDIT_OK;
    m_lastMsg.clear();
}

bool PdfEditSession::replaceDocFromData(const QByteArray &data, bool needAuth, QString &err)
{
    fz_context *c = m_ctx.get();

    // 先释放旧文档/旧流，再更新被流引用的字节缓冲
    closeDoc();

    fz_stream *stm = nullptr;
    pdf_document *doc = nullptr;
    int failed = 0;
    fz_var(stm);
    fz_var(doc);

    fz_try(c) {
        stm = fz_open_memory(c, reinterpret_cast<const unsigned char *>(data.constData()),
                             static_cast<size_t>(data.size()));
        doc = pdf_open_document_with_stream(c, stm);
    }
    fz_catch(c) {
        failed = 1;
        const PdfError pe = caughtMuPdfError(c, PdfErrorCode::OpenFailed, "pdf-open");
        err = pe.message;
    }

    if (failed || !doc) {
        if (stm) fz_drop_stream(c, stm);
        return fail(PDF_EDIT_ERR_CORRUPT,
                    err.isEmpty() ? QStringLiteral("不是有效的PDF文件") : err, err);
    }

    if (needAuth) {
        int needs = 0;
        int accepted = 0;
        int canEdit = 1;
        int failed = 0;
        fz_var(needs);
        fz_var(accepted);
        fz_var(canEdit);
        fz_var(failed);
        fz_try(c) {
            needs = pdf_needs_password(c, doc);
        }
        fz_catch(c) {
            failed = 1;
        }
        if (failed) {
            fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
            fz_drop_stream(c, stm);
            return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("读取文档状态失败"), err);
        }

        if (needs) {
            if (m_password.isEmpty()) {
                fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
                fz_drop_stream(c, stm);
                return fail(PDF_EDIT_ERR_PASSWORD, QStringLiteral("文档需要密码"), err);
            }
            const QByteArray pwd = m_password.toUtf8();
            accepted = 0;
            failed = 0;
            fz_try(c) {
                accepted = pdf_authenticate_password(c, doc, pwd.constData());
            }
            fz_catch(c) {
                failed = 1;
            }
            if (failed || !accepted) {
                fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
                fz_drop_stream(c, stm);
                return fail(PDF_EDIT_ERR_BAD_PASSWORD,
                            failed ? QStringLiteral("密码认证失败") : QStringLiteral("密码错误"), err);
            }
        }

        // 无编辑权限直接拒绝（权限禁止不是可回退错误）
        canEdit = 1;
        fz_try(c) {
            canEdit = pdf_has_permission(c, doc, FZ_PERMISSION_EDIT);
        }
        fz_catch(c) {
            canEdit = 1;    // 无法判定时放行，保存阶段再拦
        }
        if (!canEdit) {
            fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
            fz_drop_stream(c, stm);
            return fail(PDF_EDIT_ERR_PERMISSION, QStringLiteral("文档权限不允许编辑"), err);
        }
    }

    // 接管：文档内部另持有流的引用，这份 m_stream 引用最后释放
    m_doc = doc;
    m_stream = stm;
    m_currentData = data;   // fz_open_memory 引用该缓冲，必须保持存活

    int pages = 0;
    failed = 0;
    fz_var(pages);
    fz_var(failed);
    fz_try(c) {
        pages = fz_count_pages(c, reinterpret_cast<fz_document *>(m_doc));
    }
    fz_catch(c) {
        failed = 1;
    }
    if (failed || pages <= 0) {
        closeDoc();
        return fail(PDF_EDIT_ERR_CORRUPT, QStringLiteral("文档页数错误"), err);
    }
    m_pageCount = pages;
    return true;
}

bool PdfEditSession::open(const QString &path, const QString &password, QString &err)
{
    close();
    m_password = password;
    m_lastCode = PDF_EDIT_OK;
    m_lastMsg.clear();

    if (!m_ctx.valid()) {
        return fail(PDF_EDIT_ERR_OOM, QStringLiteral("fz_new_context 失败"), err);
    }

    // 文件读取走 Qt（中文/宽字符路径稳定），字节交给 MuPDF 内存流
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return fail(PDF_EDIT_ERR_IO,
                    QStringLiteral("无法读取文件: %1").arg(f.errorString()), err);
    }
    const QByteArray fileData = f.readAll();
    f.close();
    if (fileData.isEmpty()) {
        return fail(PDF_EDIT_ERR_IO, QStringLiteral("文件为空或读取失败"), err);
    }

    m_baseline = fileData;
    if (!replaceDocFromData(fileData, /*needAuth=*/true, err)) {
        // close() 会清 lastCode/lastMsg，先保存再恢复，保证桥接层拿到真实错误码
        const int code = m_lastCode;
        const QString msg = m_lastMsg;
        close();
        m_lastCode = code;
        m_lastMsg = msg;
        return false;
    }

    m_undo.clear();
    m_redo.clear();
    m_modified = false;
    return true;
}

bool PdfEditSession::getPageInfo(int page, PdfEditPageInfo &out, QString &err)
{
    if (!valid()) {
        return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    }
    if (page < 0 || page >= m_pageCount) {
        return fail(PDF_EDIT_ERR_INVALID_ARG,
                    QStringLiteral("page 越界: %1").arg(page), err);
    }

    out.h.structSize = static_cast<int>(sizeof(PdfEditPageInfo));
    out.h.version = PDF_EDIT_API_VERSION;
    out.rotation = 0;
    out.widthPt = 0.0;
    out.heightPt = 0.0;
    out.cropX = out.cropY = out.cropWPt = out.cropHPt = 0.0;
    out.mediaX = out.mediaY = out.mediaWPt = out.mediaHPt = 0.0;

    fz_context *c = m_ctx.get();

    // 显示尺寸（含旋转与 CropBox）
    fz_page *pg = nullptr;
    int failed = 0;
    fz_var(pg);
    fz_try(c) {
        pg = fz_load_page(c, reinterpret_cast<fz_document *>(m_doc), page);
        const fz_rect b = fz_bound_page(c, pg);
        out.widthPt = static_cast<double>(b.x1 - b.x0);
        out.heightPt = static_cast<double>(b.y1 - b.y0);
    }
    fz_always(c) {
        if (pg) fz_drop_page(c, pg);
    }
    fz_catch(c) {
        failed = 1;
    }
    if (failed) {
        return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("读取页面信息失败"), err);
    }

    // /Rotate、CropBox、MediaBox（MediaBox 为用户空间坐标）
    int failedRot = 0;
    fz_try(c) {
        pdf_obj *po = pdf_lookup_page_obj(c, m_doc, page);
        if (po) {
            int r = pdf_dict_get_inheritable_int(c, po, PDF_NAME(Rotate));
            r = ((r % 360) + 360) % 360;
            out.rotation = (r == 90 || r == 180 || r == 270) ? r : 0;

            const fz_rect media = pdf_dict_get_inheritable_rect(c, po, PDF_NAME(MediaBox));
            if (media.x0 < media.x1 && media.y0 < media.y1) {
                out.mediaX = static_cast<double>(media.x0);
                out.mediaY = static_cast<double>(media.y0);
                out.mediaWPt = static_cast<double>(media.x1 - media.x0);
                out.mediaHPt = static_cast<double>(media.y1 - media.y0);
            }

            const fz_rect crop = pdf_dict_get_inheritable_rect(c, po, PDF_NAME(CropBox));
            if (crop.x0 < crop.x1 && crop.y0 < crop.y1) {
                out.cropX = static_cast<double>(crop.x0);
                out.cropY = static_cast<double>(crop.y0);
                out.cropWPt = static_cast<double>(crop.x1 - crop.x0);
                out.cropHPt = static_cast<double>(crop.y1 - crop.y0);
            }
        }
    }
    fz_catch(c) {
        failedRot = 1;
    }
    if (failedRot) {
        return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("读取页面属性失败"), err);
    }
    return true;
}

PdfEditSaveOptions PdfEditSession::snapshotOptions() const
{
    PdfEditSaveOptions o = pdfEditDefaultSaveOptions();
    o.encryptMode = 1;      // 去加密：快照为明文，重载无需密码
    o.garbage = 0;          // 忠实保留对象，不做回收
    o.makeBackup = 0;       // 快照不落盘
    return o;
}

bool PdfEditSession::snapshotBeforeMutation(QString &err)
{
    // 事务内合并为一步撤销：只在 beginBatch 时压一次起点快照，中间修改不再压栈/清重做
    if (m_inBatch) {
        return true;
    }
    QByteArray snap;
    if (!serializeCurrent(snapshotOptions(), snap, err)) {
        return false;   // serializeCurrent 已写 lastCode/lastMsg
    }
    m_undo.append(snap);
    while (m_undo.size() > m_maxSteps) {
        m_undo.removeFirst();
    }
    m_redo.clear();
    return true;
}

bool PdfEditSession::setPageRotation(int page, int degrees, QString &err)
{
    if (!valid()) {
        return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    }
    if (degrees != 0 && degrees != 90 && degrees != 180 && degrees != 270) {
        return fail(PDF_EDIT_ERR_INVALID_ARG,
                    QStringLiteral("rotation 只能是 0/90/180/270，当前: %1").arg(degrees), err);
    }
    if (page < 0 || page >= m_pageCount) {
        return fail(PDF_EDIT_ERR_INVALID_ARG,
                    QStringLiteral("page 越界: %1").arg(page), err);
    }

    if (!snapshotBeforeMutation(err)) {
        return false;
    }

    fz_context *c = m_ctx.get();
    int failed = 0;
    fz_try(c) {
        pdf_obj *po = pdf_lookup_page_obj(c, m_doc, page);
        if (!po) {
            failed = 1;
        } else {
            pdf_dict_put_int(c, po, PDF_NAME(Rotate), degrees);
        }
    }
    fz_catch(c) {
        failed = 1;
    }

    if (failed) {
        // 修改未生效，回退刚压入的快照（事务内不逐操作压栈，由事务统一回滚）
        if (!m_inBatch && !m_undo.isEmpty()) m_undo.removeLast();
        return fail(PDF_EDIT_ERR_INTERNAL,
                    QStringLiteral("写入页旋转失败（page=%1）").arg(page), err);
    }
    m_modified = true;
    return true;
}

bool PdfEditSession::setMetadata(const QString &key, const QString &value, QString &err)
{
    if (!valid()) {
        return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    }

    pdf_obj *nameKey = nullptr;
    if (!metadataKeyName(key, &nameKey)) {
        return fail(PDF_EDIT_ERR_INVALID_ARG,
                    QStringLiteral("不支持的元数据键: %1（支持 title/author/subject/keywords/creator/producer）")
                        .arg(key), err);
    }

    if (!snapshotBeforeMutation(err)) {
        return false;
    }

    fz_context *c = m_ctx.get();
    int failed = 0;
    fz_try(c) {
        pdf_obj *trailer = pdf_trailer(c, m_doc);
        pdf_obj *info = pdf_dict_gets(c, trailer, "Info");
        if (!info) {
            info = pdf_new_dict(c, m_doc, 8);
            pdf_dict_put(c, trailer, PDF_NAME(Info), info);
            pdf_drop_obj(c, info);
        }
        if (value.isEmpty()) {
            pdf_dict_del(c, info, nameKey);
        } else {
            const QByteArray utf8 = value.toUtf8();
            pdf_obj *s = pdf_new_text_string(c, utf8.constData());  // 自动编码 UTF-16BE
            pdf_dict_put(c, info, nameKey, s);
            pdf_drop_obj(c, s);
        }
    }
    fz_catch(c) {
        failed = 1;
    }

    if (failed) {
        if (!m_inBatch && !m_undo.isEmpty()) m_undo.removeLast();
        return fail(PDF_EDIT_ERR_INTERNAL, QStringLiteral("写入元数据失败"), err);
    }
    m_modified = true;
    return true;
}

bool PdfEditSession::serializeCurrent(const PdfEditSaveOptions &opt, QByteArray &out, QString &err)
{
    if (!valid()) {
        return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    }
    if (!pdfEditSerialize(m_ctx.get(), m_doc, opt, out, err)) {
        return fail(PDF_EDIT_ERR_INTERNAL, err, err);
    }
    return true;
}

bool PdfEditSession::saveToFile(const QString &path, const PdfEditSaveOptions &opt, QString &err)
{
    // 事务进行中禁止保存：Save 会清空撤销栈，与未提交事务冲突
    if (m_inBatch) {
        return fail(PDF_EDIT_ERR_BUSY, QStringLiteral("事务进行中，请先 EndBatch 或 CancelBatch"), err);
    }
    QByteArray data;
    if (!serializeCurrent(opt, data, err)) {
        return false;
    }
    if (!pdfEditAtomicWrite(path, data, opt.makeBackup != 0, err)) {
        return fail(PDF_EDIT_ERR_IO, err, err);
    }
    // 保存成功：历史重置、基线更新（保存后的状态即新基线）
    m_undo.clear();
    m_redo.clear();
    m_baseline = data;
    m_modified = false;
    return true;
}

bool PdfEditSession::undo()
{
    QString err;
    if (!valid()) {
        fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
        return false;
    }
    if (m_inBatch) {
        fail(PDF_EDIT_ERR_BUSY, QStringLiteral("事务进行中，不能撤销"), err);
        return false;
    }
    if (m_undo.isEmpty()) {
        fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有可撤销的操作"), err);
        return false;
    }

    // 当前状态压入重做栈
    QByteArray cur;
    if (!serializeCurrent(snapshotOptions(), cur, err)) {
        return false;
    }

    const QByteArray target = m_undo.takeLast();
    m_redo.append(cur);
    while (m_redo.size() > m_maxSteps) {
        m_redo.removeFirst();
    }

    if (!replaceDocFromData(target, /*needAuth=*/false, err)) {
        return false;
    }
    // 撤销到底（undo 空了）就回到了基线状态
    m_modified = !m_undo.isEmpty();
    return true;
}

bool PdfEditSession::redo()
{
    QString err;
    if (!valid()) {
        fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
        return false;
    }
    if (m_inBatch) {
        fail(PDF_EDIT_ERR_BUSY, QStringLiteral("事务进行中，不能重做"), err);
        return false;
    }
    if (m_redo.isEmpty()) {
        fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有可重做的操作"), err);
        return false;
    }

    QByteArray cur;
    if (!serializeCurrent(snapshotOptions(), cur, err)) {
        return false;
    }

    const QByteArray target = m_redo.takeLast();
    m_undo.append(cur);
    while (m_undo.size() > m_maxSteps) {
        m_undo.removeFirst();
    }

    if (!replaceDocFromData(target, /*needAuth=*/false, err)) {
        return false;
    }
    m_modified = true;
    return true;
}

bool PdfEditSession::openFromMemory(const QByteArray &data, const QString &password, QString &err)
{
    close();
    m_password = password;
    m_lastCode = PDF_EDIT_OK;
    m_lastMsg.clear();

    if (!m_ctx.valid()) {
        return fail(PDF_EDIT_ERR_OOM, QStringLiteral("fz_new_context 失败"), err);
    }
    if (data.isEmpty()) {
        return fail(PDF_EDIT_ERR_IO, QStringLiteral("内存数据为空"), err);
    }

    // 基线保留原始字节；replaceDocFromData 把 data 赋给 m_currentData，fz_open_memory 引用的缓冲保持存活
    m_baseline = data;
    if (!replaceDocFromData(data, /*needAuth=*/true, err)) {
        const int code = m_lastCode;
        const QString msg = m_lastMsg;
        close();
        m_lastCode = code;
        m_lastMsg = msg;
        return false;
    }

    m_undo.clear();
    m_redo.clear();
    m_inBatch = false;
    m_modified = false;
    return true;
}

bool PdfEditSession::beginBatch(const char *name, QString &err)
{
    if (!valid()) {
        return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    }
    if (m_inBatch) {
        return fail(PDF_EDIT_ERR_STATE, QStringLiteral("已有进行中的事务"), err);
    }

    // 事务开始：压一份起点快照；事务内的修改由 snapshotBeforeMutation 守卫合并为一步撤销
    if (!snapshotBeforeMutation(err)) {
        return false;
    }
    m_inBatch = true;
    (void)name;     // 事务名预留：当前只由调用方自标识，不入库
    return true;
}

bool PdfEditSession::endBatch(QString &err)
{
    if (!valid()) {
        return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    }
    if (!m_inBatch) {
        return fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有进行中的事务"), err);
    }
    m_inBatch = false;
    return true;
}

bool PdfEditSession::cancelBatch(QString &err)
{
    if (!valid()) {
        return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    }
    if (!m_inBatch) {
        return fail(PDF_EDIT_ERR_STATE, QStringLiteral("没有进行中的事务"), err);
    }
    m_inBatch = false;

    // 弹出事务起点快照并重载，等价于回滚到 BeginBatch 之前
    if (m_undo.isEmpty()) {
        return fail(PDF_EDIT_ERR_STATE, QStringLiteral("事务快照缺失"), err);
    }
    const QByteArray target = m_undo.takeLast();
    m_redo.clear();
    if (!replaceDocFromData(target, /*needAuth=*/false, err)) {
        return false;
    }
    m_modified = !m_undo.isEmpty();
    return true;
}

bool PdfEditSession::refreshPageCount()
{
    if (!m_doc) {
        m_lastCode = PDF_EDIT_ERR_NOT_OPEN;
        m_lastMsg = QStringLiteral("会话未打开");
        return false;
    }

    fz_context *c = m_ctx.get();
    int pages = 0;
    int failed = 0;
    fz_var(pages);
    fz_try(c) {
        pages = pdf_count_pages(c, m_doc);
    }
    fz_catch(c) {
        failed = 1;
    }
    if (failed || pages < 1) {
        m_lastCode = PDF_EDIT_ERR_INTERNAL;
        m_lastMsg = QStringLiteral("重新读取页数失败");
        return false;
    }
    m_pageCount = pages;
    return true;
}

} // namespace scpdf
