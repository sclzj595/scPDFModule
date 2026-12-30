#include "PdfEditSession.h"
#include "PdfEditSave.h"

#include "muPDF/MuPdfErrorMap.h"

#include <QFile>
#include <QList>

#include <mupdf/pdf.h>

#include <algorithm>

/// 页面操作 / doc关键
/// @author  lzj  2026-12-28
// 全部遵循 M1 变更模板 —— 校验参数 → snapshotBeforeMutation → fz_try 修改
// → 失败弹出刚压入的快照并报错；成功置 m_modified 并 refreshPageCount。
// 例外：extractPages 不改工作副本，无需快照。
// 注：批量事务内 snapshotBeforeMutation 不再逐操作压栈；事务内某步失败 → 回滚到事务起点并结束事务。

namespace scpdf {

namespace {

// 任意顺序 可能重复 可能越界  → 升序去重 → 越界报错
bool normalizePageList(const int *pages, int count, int pageMax, QList<int> &out, int &code, QString &msg)
{
    out.clear();
    if (!pages || count <= 0) {
        code = PDF_EDIT_ERR_INVALID_ARG;
        msg = QStringLiteral("pages 为空或 count <= 0");
        return false;
    }
    for (int i = 0; i < count; ++i) {
        const int p = pages[i];
        if (p < 0 || p >= pageMax) {
            code = PDF_EDIT_ERR_INVALID_ARG;
            msg = QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(p).arg(pageMax - 1);
            return false;
        }
        out.append(p);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return true;
}

//  页面显示坐标（左上原点，含 /Rotate 与 CropBox） → MuPDF fz_rect  
// 矩阵变化  变换后自动归一化 
// 用例必须覆盖 Rotate 0/90/180/270 + CropBox 偏移 + 非零 MediaBox 原点。
bool displayRectToUserRect(fz_context *c, pdf_document *doc, int page, const PdfEditRect &in, fz_rect &out)
{
    pdf_obj *po = pdf_lookup_page_obj(c, doc, page);
    if (!po)    return false;
    // pdf_page_obj_transform_box 给出 PDF 用户空间 → 页面显示坐标(fitz) 的矩阵，取逆得到显示坐标 → 用户空间
    fz_matrix pageCtm;
    pdf_page_obj_transform_box(c, po, nullptr, &pageCtm, FZ_CROP_BOX);
    const fz_matrix inv = fz_invert_matrix(pageCtm);
    const fz_rect display = fz_make_rect(static_cast<float>(in.x), static_cast<float>(in.y), static_cast<float>(in.x + in.w), static_cast<float>(in.y + in.h));
    out = fz_transform_rect(display, inv);
    return true;
}

// 打开源PDF graft   getFile memory pwd
// 权限策略：认证成功即放行（graft 需要的是解密后的对象）；
// 不强制源文档 EDIT 权限，读取类操作由文档打开方负责授权判断。
// data 由调用方持有并保证活到 graft 结束（fz_open_memory 只挂引用，不拷贝）。
pdf_document *openSourceDocument(fz_context *c, const QByteArray &data, const QString &password, fz_stream **outStream, int &code, QString &msg)
{
    *outStream = nullptr;
    fz_stream *stm = nullptr;
    pdf_document *doc = nullptr;
    int failed = 0;
    fz_var(stm);
    fz_var(doc);

    fz_try(c) {
        stm = fz_open_memory(c, reinterpret_cast<const unsigned char *>(data.constData()), static_cast<size_t>(data.size()));
        doc = pdf_open_document_with_stream(c, stm);
    }
    fz_catch(c) {
        failed = 1;
        const PdfError pe = caughtMuPdfError(c, PdfErrorCode::OpenFailed, "open-source");
        code = PDF_EDIT_ERR_CORRUPT;
        msg = pe.message;
    }
    if (failed || !doc) {
        if (stm) fz_drop_stream(c, stm);
        if (msg.isEmpty()) {
            code = PDF_EDIT_ERR_CORRUPT;
            msg = QStringLiteral("无法解析源PDF");
        }
        return nullptr;
    }

    // 密码校验（不要求 EDIT 权限）
    int needs = 0;
    failed = 0;
    fz_var(needs);
    fz_try(c) {
        needs = pdf_needs_password(c, doc);
    }
    fz_catch(c) {
        failed = 1;
        const PdfError pe = caughtMuPdfError(c, PdfErrorCode::Internal, "source-password");
        code = PDF_EDIT_ERR_CORRUPT;
        msg = pe.message;
    }
    if (failed) {
        fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
        fz_drop_stream(c, stm);
        return nullptr;
    }
    if (needs) {
        if (password.isEmpty()) {
            fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
            fz_drop_stream(c, stm);
            code = PDF_EDIT_ERR_PASSWORD;
            msg = QStringLiteral("源PDF需要密码");
            return nullptr;
        }
        const QByteArray pwd = password.toUtf8();
        int accepted = 0;
        failed = 0;
        fz_var(accepted);
        fz_try(c) {
            accepted = pdf_authenticate_password(c, doc, pwd.constData());
        }
        fz_catch(c) {
            failed = 1;
            const PdfError pe = caughtMuPdfError(c, PdfErrorCode::BadPassword, "source-auth");
            msg = pe.message;
        }
        if (failed || !accepted) {
            fz_drop_document(c, reinterpret_cast<fz_document *>(doc));
            fz_drop_stream(c, stm);
            code = PDF_EDIT_ERR_BAD_PASSWORD;
            if (msg.isEmpty()) msg = QStringLiteral("源PDF密码错误");
            return nullptr;
        }
    }

    *outStream = stm;
    return doc;
}

} // namespace

bool PdfEditSession::deletePages(const int *pages, int count, QString &err)
{
    if (!valid())    return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    
    QList<int> list;
    int code = PDF_EDIT_OK;
    QString msg;
    if (!normalizePageList(pages, count, m_pageCount, list, code, msg))     return fail(code, msg, err);
    if (list.size() >= m_pageCount)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("不能删除全部页面（至少保留 1 页）"), err);
    if (!snapshotBeforeMutation(err))     return false;
    
    fz_context *c = m_ctx.get();
    int failed = 0;
    QString mupMsg;
    fz_try(c) {
        // 降序删除，前面的下标保持有效
        for (int i = list.size() - 1; i >= 0; --i)    pdf_delete_page(c, m_doc, list.at(i));
    }
    fz_catch(c) {
        failed = 1;
        mupMsg = caughtMuPdfError(c, PdfErrorCode::Internal, "delete-pages").message;
    }

    if (!failed && !refreshPageCount()) {
        failed = 1;
        mupMsg = m_lastMsg;
    }
    if (failed) {
        QString ignored;
        if (!m_undo.isEmpty())    replaceDocFromData(m_undo.takeLast(), /*needAuth=*/false, ignored);
        m_inBatch = false;
        return fail(PDF_EDIT_ERR_INTERNAL, mupMsg.isEmpty() ? QStringLiteral("删除页面失败") : mupMsg, err);
    }

    m_modified = true;
    return true;
}

bool PdfEditSession::movePage(int from, int to, QString &err)
{
    if (!valid())     return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    
    if (from < 0 || from >= m_pageCount)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("from 越界: %1（有效范围 0~%2）").arg(from).arg(m_pageCount - 1), err);
    if (to < 0 || to >= m_pageCount)        return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("to 越界: %1（有效范围 0~%2）").arg(to).arg(m_pageCount - 1), err);
    if (from == to)                         return true;
    if (!snapshotBeforeMutation(err))       return false;
    
    fz_context *c = m_ctx.get();
    pdf_obj *page = nullptr;
    int failed = 0;
    QString mupMsg;
    fz_var(page);
    fz_try(c) {
        page = pdf_keep_obj(c, pdf_lookup_page_obj(c, m_doc, from));
        pdf_delete_page(c, m_doc, from);
        // to 为移动完成后的最终下标（0-based）
        pdf_insert_page(c, m_doc, to, page);
    }
    fz_always(c)    if (page) pdf_drop_obj(c, page);
    fz_catch(c) {
        failed = 1;
        mupMsg = caughtMuPdfError(c, PdfErrorCode::Internal, "move-page").message;
    }

    if (!failed && !refreshPageCount()) {
        failed = 1;
        mupMsg = m_lastMsg;
    }
    if (failed) {
        QString ignored;
        if (!m_undo.isEmpty())   replaceDocFromData(m_undo.takeLast(), /*needAuth=*/false, ignored);
        
        m_inBatch = false;
        return fail(PDF_EDIT_ERR_INTERNAL, mupMsg.isEmpty() ? QStringLiteral("移动页面失败") : mupMsg, err);
    }

    m_modified = true;
    return true;
}

bool PdfEditSession::insertBlankPage(int at, double widthPt, double heightPt, QString &err)
{
    if (!valid())                    return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    if (at < 0 || at > m_pageCount)  return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("at 越界: %1（有效范围 0~%2）").arg(at).arg(m_pageCount), err);
    
    // (0, 14400] pt：14400pt = 200in，PDF 规范页面尺寸上限
    if (!(widthPt > 0.0) || !(heightPt > 0.0) || widthPt > 14400.0 || heightPt > 14400.0)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("页面宽高必须在 (0, 14400] pt 范围"), err);

    if (!snapshotBeforeMutation(err))    return false;
    
    fz_context *c = m_ctx.get();
    pdf_obj *page = nullptr;
    int failed = 0;
    QString mupMsg;
    fz_var(page);
    fz_try(c) {
        const fz_rect box = fz_make_rect(0.0f, 0.0f, static_cast<float>(widthPt), static_cast<float>(heightPt));
        page = pdf_add_page(c, m_doc, box, 0, nullptr, nullptr);
        pdf_insert_page(c, m_doc, at, page);
    }
    fz_always(c)  if (page) pdf_drop_obj(c, page);
    fz_catch(c) {
        failed = 1;
        mupMsg = caughtMuPdfError(c, PdfErrorCode::Internal, "insert-blank").message;
    }

    if (!failed && !refreshPageCount()) {
        failed = 1;
        mupMsg = m_lastMsg;
    }
    if (failed) {
        QString ignored;
        if (!m_undo.isEmpty())   replaceDocFromData(m_undo.takeLast(), /*needAuth=*/false, ignored);
        
        m_inBatch = false;
        return fail(PDF_EDIT_ERR_INTERNAL, mupMsg.isEmpty() ? QStringLiteral("插入空白页失败") : mupMsg, err);
    }

    m_modified = true;
    return true;
}

bool PdfEditSession::insertPdf(int at, const QString &srcPath, const QString &srcPassword, const int *pages, int count, QString &err)
{
    if (!valid())    return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    if (at < 0 || at > m_pageCount)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("at 越界: %1（有效范围 0~%2）").arg(at).arg(m_pageCount), err);
    if (srcPath.isEmpty())    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("srcPath 为空"), err);
    if (!pages && count > 0)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("pages 为空但 count > 0"), err);

    // 源文件走 Qt 读取（中文路径稳定）；fileData 活到 graft 结束（fz_open_memory 挂引用）
    QFile f(srcPath);
    if (!f.open(QIODevice::ReadOnly))    return fail(PDF_EDIT_ERR_IO, QStringLiteral("无法读取源文件: %1").arg(f.errorString()), err);
    const QByteArray fileData = f.readAll();
    f.close();
    if (fileData.isEmpty())    return fail(PDF_EDIT_ERR_IO, QStringLiteral("源文件为空或读取失败"), err);

    fz_context *c = m_ctx.get();
    fz_stream *srcStream = nullptr;
    int code = PDF_EDIT_OK;
    QString msg;
    pdf_document *srcDoc = openSourceDocument(c, fileData, srcPassword, &srcStream, code, msg);
    if (!srcDoc)    return fail(code, msg, err);

    int srcCount = 0;
    int failed = 0;
    fz_var(srcCount);
    fz_var(failed);
    fz_try(c) {
        srcCount = pdf_count_pages(c, srcDoc);
    }
    fz_catch(c) {
        failed = 1;
        msg = caughtMuPdfError(c, PdfErrorCode::Corrupt, "source-pages").message;
    }
    if (failed || srcCount <= 0) {
        fz_drop_document(c, reinterpret_cast<fz_document *>(srcDoc));
        fz_drop_stream(c, srcStream);
        return fail(PDF_EDIT_ERR_CORRUPT, msg.isEmpty() ? QStringLiteral("源PDF页数错误") : msg, err);
    }

    // pages=NULL/count=0：插入全部页；否则规范化（升序去重 + 越界报错）
    QList<int> list;
    if (!pages || count <= 0) {
        for (int i = 0; i < srcCount; ++i)    list.append(i);
    } else {
        int ncode = PDF_EDIT_OK;
        QString nmsg;
        if (!normalizePageList(pages, count, srcCount, list, ncode, nmsg)) {
            fz_drop_document(c, reinterpret_cast<fz_document *>(srcDoc));
            fz_drop_stream(c, srcStream);
            return fail(ncode, nmsg, err);
        }
    }

    if (!snapshotBeforeMutation(err)) {
        fz_drop_document(c, reinterpret_cast<fz_document *>(srcDoc));
        fz_drop_stream(c, srcStream);
        return false;
    }

    pdf_graft_map *map = nullptr;
    failed = 0;
    QString mupMsg;
    fz_var(map);
    fz_try(c) {
        map = pdf_new_graft_map(c, m_doc);
        // 同一份 graft map：多页共享资源只拷贝一次；at + i 保持传入顺序
        for (int i = 0; i < list.size(); ++i)    pdf_graft_mapped_page(c, map, at + i, srcDoc, list.at(i));
    }
    fz_always(c)    if (map) pdf_drop_graft_map(c, map);
    fz_catch(c) {
        failed = 1;
        mupMsg = caughtMuPdfError(c, PdfErrorCode::Internal, "insert-pdf").message;
    }

    fz_drop_document(c, reinterpret_cast<fz_document *>(srcDoc));
    fz_drop_stream(c, srcStream);

    if (!failed && !refreshPageCount()) {
        failed = 1;
        mupMsg = m_lastMsg;
    }
    if (failed) {
        QString ignored;
        if (!m_undo.isEmpty())    replaceDocFromData(m_undo.takeLast(), /*needAuth=*/false, ignored);

        m_inBatch = false;
        return fail(PDF_EDIT_ERR_INTERNAL, mupMsg.isEmpty() ? QStringLiteral("插入PDF页面失败") : mupMsg, err);
    }

    m_modified = true;
    return true;
}

bool PdfEditSession::extractPages(const int *pages, int count, const QString &outPath, const PdfEditSaveOptions &opt, QString &err)
{
    if (!valid())    return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    if (outPath.isEmpty())    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("outPath 为空"), err);

    QList<int> list;
    int code = PDF_EDIT_OK;
    QString msg;
    if (!normalizePageList(pages, count, m_pageCount, list, code, msg))    return fail(code, msg, err);

    // 不改工作副本：新建临时文档 graft 选中的页 → 序列化 → 原子写 outPath
    fz_context *c = m_ctx.get();
    pdf_document *tmp = nullptr;
    pdf_graft_map *map = nullptr;
    int failed = 0;
    QString mupMsg;
    fz_var(tmp);
    fz_var(map);
    fz_try(c) {
        tmp = pdf_create_document(c);
        map = pdf_new_graft_map(c, tmp);
        for (int i = 0; i < list.size(); ++i)    pdf_graft_mapped_page(c, map, -1, m_doc, list.at(i));
        pdf_drop_graft_map(c, map);
        map = nullptr;
    }
    fz_always(c)    if (map) pdf_drop_graft_map(c, map);
    fz_catch(c) {
        failed = 1;
        mupMsg = caughtMuPdfError(c, PdfErrorCode::Internal, "extract-pages").message;
    }
    if (failed || !tmp) {
        if (tmp)    fz_drop_document(c, reinterpret_cast<fz_document *>(tmp));
        return fail(PDF_EDIT_ERR_INTERNAL, mupMsg.isEmpty() ? QStringLiteral("提取页面失败") : mupMsg, err);
    }

    QByteArray out;
    QString ioMsg;
    const bool serialized = pdfEditSerialize(c, tmp, opt, out, ioMsg);
    fz_drop_document(c, reinterpret_cast<fz_document *>(tmp));
    if (!serialized)    return fail(PDF_EDIT_ERR_INTERNAL, ioMsg.isEmpty() ? QStringLiteral("提取结果序列化失败") : ioMsg, err);
    if (!pdfEditAtomicWrite(outPath, out, opt.makeBackup != 0, ioMsg))    return fail(PDF_EDIT_ERR_IO, ioMsg, err);
    return true;
}

bool PdfEditSession::setCropBox(int page, const PdfEditRect *rect, QString &err)
{
    if (!valid())    return fail(PDF_EDIT_ERR_NOT_OPEN, QStringLiteral("会话未打开"), err);
    if (page < 0 || page >= m_pageCount)    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("page 越界: %1（有效范围 0~%2）").arg(page).arg(m_pageCount - 1), err);
    if (rect && (!(rect->w > 0.0) || !(rect->h > 0.0)))    return fail(PDF_EDIT_ERR_INVALID_ARG, QStringLiteral("CropBox 宽高必须大于 0"), err);

    if (!snapshotBeforeMutation(err))    return false;

    fz_context *c = m_ctx.get();
    int failed = 0;
    QString mupMsg;
    fz_try(c) {
        pdf_obj *po = pdf_lookup_page_obj(c, m_doc, page);
        if (!po) {
            failed = 1;
            mupMsg = QStringLiteral("找不到页面对象");
        } else if (rect) {
            fz_rect userRect;
            if (!displayRectToUserRect(c, m_doc, page, *rect, userRect)) {
                failed = 1;
                mupMsg = QStringLiteral("页面坐标变换失败");
            } else    pdf_dict_put_rect(c, po, PDF_NAME(CropBox), userRect);
        } else {
            // 重置：删除页级 CropBox，回到 MediaBox
            pdf_dict_del(c, po, PDF_NAME(CropBox));
            // 若父页树节点仍继承 CropBox，显式置为 MediaBox，保证真正重置
            if (pdf_dict_get_inheritable(c, po, PDF_NAME(CropBox))) {
                const fz_rect media = pdf_dict_get_inheritable_rect(c, po, PDF_NAME(MediaBox));
                if (media.x0 < media.x1 && media.y0 < media.y1)    pdf_dict_put_rect(c, po, PDF_NAME(CropBox), media);
            }
        }
    }
    fz_catch(c) {
        failed = 1;
        mupMsg = caughtMuPdfError(c, PdfErrorCode::Internal, "set-cropbox").message;
    }

    if (failed) {
        QString ignored;
        if (!m_undo.isEmpty())    replaceDocFromData(m_undo.takeLast(), /*needAuth=*/false, ignored);

        m_inBatch = false;
        return fail(PDF_EDIT_ERR_INTERNAL, mupMsg.isEmpty() ? QStringLiteral("设置 CropBox 失败") : mupMsg, err);
    }

    m_modified = true;
    return true;
}

} // namespace scpdf