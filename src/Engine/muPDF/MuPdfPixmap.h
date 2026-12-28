#ifndef PDF_MUPDF_PIXMAP_H
#define PDF_MUPDF_PIXMAP_H

#include <QImage>
#include <mupdf/fitz.h>

namespace scpdf {

/// fz_pixmap RAII包装 + QImage::Format_RGB32 整行拷贝
// pixmap 必须是  BGR + alpha 4分量  内存要和RGB32一致
class MuPdfPixmap {
public:
    MuPdfPixmap() noexcept = default;
    MuPdfPixmap(fz_context *ctx, fz_pixmap *pixmap) noexcept;
    ~MuPdfPixmap();

    MuPdfPixmap(const MuPdfPixmap &) = delete;
    MuPdfPixmap &operator=(const MuPdfPixmap &) = delete;
    MuPdfPixmap(MuPdfPixmap &&other) noexcept;
    MuPdfPixmap &operator=(MuPdfPixmap &&other) noexcept;

    bool valid() const noexcept { return m_pixmap != nullptr; }
	int width() const noexcept { return m_pixmap ? fz_pixmap_width(m_ctx, m_pixmap) : 0; }
	int height() const noexcept { return m_pixmap ? fz_pixmap_height(m_ctx, m_pixmap) : 0; }

	// pixmap拷贝到 dst的dstTop 行 失败输出 why
	bool blitTo(QImage &dst, int dstTop, QString *why) const;

private:
	fz_context *m_ctx = nullptr;
	fz_pixmap *m_pixmap = nullptr;
};

}

#endif  // PDF_MUPDF_PIXMAP_H