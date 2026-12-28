#ifndef PDF_EDIT_SAVE_H
#define PDF_EDIT_SAVE_H

// v3 编辑内核：序列化与落盘
// - 序列化走 MuPDF pdf_write_document → fz_output(with_buffer) → fz_buffer
// - 落盘走 Qt（QSaveFile 临时文件 + 原子替换 + .bak 备份），
//   不经过 MuPDF 的文件路径层，彻底规避 Windows 中文路径问题

#include "scChatPdfEditApi.h"

#include <QByteArray>
#include <QString>

struct fz_context;
struct pdf_document;

namespace scpdf {

// 默认保存选项（Full、garbage=2、compress=1、makeBackup=1、保留原加密）
PdfEditSaveOptions pdfEditDefaultSaveOptions();

// 把当前 pdf_document 序列化成 PDF 字节流。
// opt.mode == 2（Incremental）先试增量，失败自动回退 Full。
// encryptMode == 2（重设加密）强制走全量（增量与重设加密不兼容）。
bool pdfEditSerialize(fz_context *ctx, pdf_document *doc,
                      const PdfEditSaveOptions &opt, QByteArray &out, QString &err);

// 原子写文件：可选 .bak 备份 → QSaveFile 临时文件 → commit 替换。
// 目标目录不存在时自动创建。
bool pdfEditAtomicWrite(const QString &path, const QByteArray &data,
                        bool makeBackup, QString &err);

} // namespace scpdf

#endif // PDF_EDIT_SAVE_H
