#include "MuPdfPixmap.h"

#include <cstring>

namespace scpdf {

namespace {
void setWhy(QString *why, const QString &msg)
{
	if (why) *why = msg;
}
}	// namespace

MuPdfPixmap::MuPdfPixmap(fz_context *ctx, fz_pixmap *pixmap) noexcept : m_ctx(ctx), m_pixmap(pixmap)
{
}

MuPdfPixmap::~MuPdfPixmap()
{
	if (m_pixmap) fz_drop_pixmap(m_ctx, m_pixmap);
}

MuPdfPixmap::MuPdfPixmap(MuPdfPixmap &&other) noexcept
{
	m_ctx = other.m_ctx;
	m_pixmap = other.m_pixmap;
	other.m_ctx = nullptr;
	other.m_pixmap = nullptr;
}

MuPdfPixmap &MuPdfPixmap::operator=(MuPdfPixmap &&other) noexcept
{
	if (this != &other)
	{
		if (m_pixmap) fz_drop_pixmap(m_ctx, m_pixmap);
		m_ctx = other.m_ctx;
		m_pixmap = other.m_pixmap;
		other.m_ctx = nullptr;
		other.m_pixmap = nullptr;
	}
	return *this;
}

bool MuPdfPixmap::blitTo(QImage &dst, int dstTop, QString *why) const
{
	if (!m_pixmap) {
		setWhy(why, QStringLiteral("Pixmap 未加载"));
		return false;
	}
	if (dst.format() != QImage::Format_RGB32) {
		setWhy(why, QStringLiteral("dst 格式必须是 QImage::Format_RGB32"));
		return false;
	}

	const int w = fz_pixmap_width(m_ctx, m_pixmap);
	const int h = fz_pixmap_height(m_ctx, m_pixmap);
	const int n = fz_pixmap_components(m_ctx, m_pixmap);
	const int stride = fz_pixmap_stride(m_ctx, m_pixmap);
	const unsigned char *src = fz_pixmap_samples(m_ctx, m_pixmap);

	// 条件控制一下
	if (dst.width() != w || dstTop < 0 || dstTop + h > dst.height()) {
		setWhy(why, QStringLiteral("目标越界"));
		return false;
	}

	for (int y = 0; y < h; y++) {
		uchar* d = dst.scanLine(dstTop + y);
		const unsigned char *s = src + static_cast<std::size_t>(y) * stride;
		if (n == 4)			std::memcpy(d, s, static_cast<std::size_t>(w) * 4u);	// B,G,R,A 与 RGB32 在小端下的内存布局完全一致，整行 memcpy
		else if (n == 3) {
			for (int x = 0; x < w; ++x) {
				d[x * 4] = s[x * 3];
				d[x * 4 + 1] = s[x * 3 + 1];
				d[x * 4 + 2] = s[x * 3 + 2];
				d[x * 4 + 3] = 0xFF;
			} 
		} else {
			setWhy(why, QStringLiteral("不支持的 pixmap 分量数：%1").arg(n));
            return false;
		}
	}
	return true;
}

}	// namespace scpdf