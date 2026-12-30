#include "PdfEditSave.h"

#include <mupdf/pdf.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <cstdio>
#include <cstring>

namespace scpdf {

namespace {

// 把公共 PdfEditSaveOptions 翻译成 MuPDF 的 pdf_write_options
void fillWriteOptions(fz_context *ctx, const PdfEditSaveOptions &opt, bool incremental, pdf_write_options &wo)
{
    // 不能直接拷贝 pdf_default_write_options：它是 libmupdf.dll 导出的 FZ_DATA 常量，
    // MSVC 宿主读到的是垃圾值（会意外置位 do_snapshot 导致 "Can't use these options when snapshotting!"）。
    // 改由 DLL 函数清零初始化，再手动补默认 permissions（同 pdf_default_write_options）。
    pdf_init_write_options(ctx, &wo);
    wo.permissions = ~0;

    wo.do_incremental = incremental ? 1 : 0;
    wo.do_garbage = incremental ? 0 : opt.garbage;    // 增量不能做 gc
    wo.do_compress = opt.compress;
    wo.do_compress_images = opt.compressImages;
    wo.do_compress_fonts = opt.compressFonts;
    wo.do_linear = opt.linearize;
    wo.do_preserve_metadata = opt.preserveMetadata;
    // 保存前（重）生成注解 appearance，保证外部阅读器可见
    wo.do_appearance = 1;

    switch (opt.encryptMode) {
    case 1:  // 去加密
        wo.do_encrypt = PDF_ENCRYPT_NONE;
        break;
    case 2:  // 重设加密：AES-256 + 权限位 + 密码
        wo.do_encrypt = PDF_ENCRYPT_AES_256;
        wo.permissions = static_cast<int>(opt.permissions);
        if (opt.ownerPassword) {
            std::snprintf(wo.opwd_utf8, sizeof(wo.opwd_utf8), "%s", opt.ownerPassword);
        }
        if (opt.userPassword) {
            std::snprintf(wo.upwd_utf8, sizeof(wo.upwd_utf8), "%s", opt.userPassword);
        }
        break;
    default: // 保留原加密
        wo.do_encrypt = PDF_ENCRYPT_KEEP;
        break;
    }
}

} // namespace

PdfEditSaveOptions pdfEditDefaultSaveOptions()
{
    PdfEditSaveOptions o = {};
    o.h.structSize = static_cast<int>(sizeof(PdfEditSaveOptions));
    o.h.version = PDF_EDIT_API_VERSION;
    o.mode = 0;                 // Auto（当前阶段等价 Full）
    o.garbage = 2;
    o.compress = 1;
    o.compressImages = 0;
    o.compressFonts = 0;
    o.makeBackup = 1;
    o.preserveMetadata = 1;
    o.encryptMode = 0;          // 保留原加密
    o.userPassword = nullptr;
    o.ownerPassword = nullptr;
    o.permissions = PDF_EDIT_PERM_DEFAULT;
    o.linearize = 0;
    return o;
}

bool pdfEditSerialize(fz_context *ctx, pdf_document *doc,
                      const PdfEditSaveOptions &opt, QByteArray &out, QString &err)
{
    out.clear();
    if (!ctx || !doc) {
        err = QStringLiteral("会话未打开");
        return false;
    }

    // 增量仅在显式要求且不重设加密时尝试；失败自动回退全量
    const bool wantIncremental = (opt.mode == 2 && opt.encryptMode != 2);

    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool incremental = (attempt == 0 && wantIncremental);

        pdf_write_options wo;
        fillWriteOptions(ctx, opt, incremental, wo);

        fz_buffer *buf = nullptr;
        fz_output *outp = nullptr;
        int failed = 0;
        fz_var(buf);
        fz_var(outp);

        fz_try(ctx) {
            buf = fz_new_buffer(ctx, 1 << 16);
            outp = fz_new_output_with_buffer(ctx, buf);
            pdf_write_document(ctx, doc, outp, &wo);
            fz_close_output(ctx, outp);
        }
        fz_always(ctx) {
            // fz_close_output 之后仍需 drop output（close 只收尾不释放）
            fz_drop_output(ctx, outp);
            outp = nullptr;
        }
        fz_catch(ctx) {
            failed = 1;
        }

        if (!failed && buf) {
            unsigned char *data = nullptr;
            const size_t len = fz_buffer_storage(ctx, buf, &data);
            if (data && len > 0) {
                out = QByteArray(reinterpret_cast<const char *>(data),
                                 static_cast<int>(len));
                fz_drop_buffer(ctx, buf);
                return true;
            }
            err = QStringLiteral("序列化结果为空");
            fz_drop_buffer(ctx, buf);
            return false;
        }
        if (buf) {
            fz_drop_buffer(ctx, buf);
            buf = nullptr;
        }

        // 增量失败 → 第二轮全量兜底
        if (attempt == 0 && wantIncremental) {
            continue;
        }

        // 全量也失败：取 MuPDF 异常消息
        int hasMsg = 0;
        fz_try(ctx) {
            err = QString::fromUtf8(fz_caught_message(ctx));
            hasMsg = 1;
        }
        fz_catch(ctx) {
            (void)hasMsg;
        }
        if (err.isEmpty()) {
            err = QStringLiteral("PDF 序列化失败");
        }
        return false;
    }
    return false;
}

bool pdfEditAtomicWrite(const QString &path, const QByteArray &data,
                        bool makeBackup, QString &err)
{
    const QFileInfo fi(path);
    if (fi.absoluteFilePath().isEmpty()) {
        err = QStringLiteral("输出路径为空");
        return false;
    }

    // 目标目录不存在时创建
    QDir().mkpath(fi.absolutePath());

    // 备份：目标已存在时先复制为 <out>.bak（覆盖旧备份）
    if (fi.exists()) {
        if (makeBackup) {
            const QString bak = fi.absoluteFilePath() + QStringLiteral(".bak");
            QFile::remove(bak);
            if (!QFile::copy(fi.absoluteFilePath(), bak)) {
                err = QStringLiteral("备份失败: %1").arg(bak);
                return false;
            }
        }
    }

    // QSaveFile：写临时文件 + 原子替换；失败不破坏原文件
    QSaveFile file(fi.absoluteFilePath());
    if (!file.open(QIODevice::WriteOnly)) {
        err = QStringLiteral("无法写入: %1").arg(file.errorString());
        return false;
    }
    if (file.write(data) != data.size()) {
        err = QStringLiteral("写入失败: %1").arg(file.errorString());
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        err = QStringLiteral("提交失败: %1").arg(file.errorString());
        return false;
    }
    return true;
}

} // namespace scpdf
