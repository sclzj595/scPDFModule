#ifndef PDF_MUPDF_PAGE_H
#define PDF_MUPDF_PAGE_H

#include "PdfEngineTypes.h"

#include <QRectF>

struct fz_page;
struct fz_context;

namespace scpdf {

class MuPdfPage {
public:
	MuPdfPage() noexcept = default;
    MuPdfPage(fz_context *ctx, fz_page *page) noexcept;
    ~MuPdfPage();

    MuPdfPage(const MuPdfPage &) = delete;
    MuPdfPage &operator=(const MuPdfPage &) = delete;
    MuPdfPage(MuPdfPage &&other) noexcept;
    MuPdfPage &operator=(MuPdfPage &&other) noexcept;

    bool valid() const noexcept { return m_page != nullptr; }
    fz_page *get() const noexcept { return m_page; }

    // 返回显示方向下的页面框（pt，已含 /Rotate）
    bool boundsPt(QRectF &out, PdfError &err) const;

    // 页面 /Rotate 原始角度（0/90/180/270；读取失败/非 PDF 页返回 0）
    int rotationDeg() const;

private:
    fz_context *m_ctx = nullptr;
    fz_page *m_page = nullptr;
};

}

#endif  // PDF_MUPDF_PAGE_H