#ifndef PdfRenderLimits_H
#define PdfRenderLimits_H

#include <QSize>
#include <QSizeF>
#include <QtGlobal>
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace scpdf {

// constexpr 的常量
constexpr int    kPdfRenderMaxSide     = 8192;
constexpr qint64 kPdfRenderMaxPixels   = 64LL * 1024 * 1024;
constexpr double kPdfRenderMinScale    = 0.1;
constexpr double kPdfRenderMaxScale    = 8.0;
constexpr qint64 kPdfPageCacheMaxBytes = 128LL * 1024 * 1024;

// 内联Func
inline double clampPdfRenderScale(double scale) {
	if (scale <= 0.0)		return 1.0;
    return std::min(std::max(scale, kPdfRenderMinScale), kPdfRenderMaxScale);
}

inline QSize clampPdfRenderSize(const QSizeF& pagePt, double scale, double dpr = 1.0) {
    if (pagePt.width() <= 0.0 || pagePt.height() <= 0.0) return QSize();

	scale = clampPdfRenderScale(scale);
	dpr = (dpr > 0.0) ? dpr : 1.0;

	double w = pagePt.width() * scale;
	double h = pagePt.height() * scale;
	const double sideScale = std::min(1.0, static_cast<double>(kPdfRenderMaxSide) / std::max(w, h));
	w *= sideScale;
	h *= sideScale;

	const double area = w * h;
	if (area > static_cast<double>(kPdfRenderMaxPixels)) {
		const double areaScale = std::min(1.0, static_cast<double>(kPdfRenderMaxPixels) / area);
		w *= areaScale;
		h *= areaScale;
	}
	return QSize(std::max(1, qRound(w)), std::max(1, qRound(h)));
}

} // namespace scpdf

#endif // PdfRenderLimits_H