#ifndef PDF_ENGINE_TYPES_H
#define PDF_ENGINE_TYPES_H

#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QVector>

#include <memory>
#include <functional>

namespace scpdf {

enum class PdfEngineId {
	Auto = 0,
	Poppler = 1,
	MuPDF = 2
};

enum class PdfErrorCode {
	None = 0,
	InvalidArgument,
	NotOpen,
	OpenFailed,
	PasswordRequired,
	BadPassword,
	Corrupt,
	Unsupported,
	RenderFailed,
	Cancelled,
	OutOfMemory,
	Internal
};

struct PdfError {
	PdfErrorCode code = PdfErrorCode::None;
	QString message;

	bool ok() const { return code == PdfErrorCode::None; }
	explicit operator bool() const { return ok(); }
};

struct PdfCapabilities {
	bool text = false;
	bool search = false;
	bool caseSensitiveSearch = false;
	bool links = false;
	bool outline = false;
	bool annotations = false;
	bool forms = false;
	bool progress = false;
	bool cancellable = false;
};

struct PdfDocumentInfo {
	int pageCount = 0;
	bool encrypted = false;
	QString title;
	QString author;
	QString subject;
	QString producer;
	QString engineName;
	PdfEngineId engine = PdfEngineId::Auto;
};

struct PdfRenderSpec {
	int page = 0;
	QSize targetSize;          // 调用方算好，适配器负责精确产出这个尺寸
	bool annotations = true;
	bool antialias = true;
	int bandHeightPx = 0;      // 0 = 整页一次；>0 = 横带渲染（取消/省内存）
	std::function<bool(int doneBands, int totalBands)> onProgress;   // 返回 false = 取消渲染
};

struct PdfRenderResult {
	QImage image;
	bool cancelled = false;
	int bandsRendered = 0;
};

struct PdfSearchHit {
	int page = 0;
	// 搜索命中框，top-left 原点；MuPDF 已返回页面显示坐标（含 /Rotate/CropBox），
	// Poppler 返回未旋转页面坐标，由 View 层按引擎决定是否做显示变换
	QVector<QRectF> rectsPt;
};

// 文本行定向四边形（页面显示坐标，四角顺序与 fz_quad 一致：ul->ur 为行方向，ll->lr 为行方向）
struct PdfTextQuad {
	QPointF ul;
	QPointF ur;
	QPointF ll;
	QPointF lr;
};

struct PdfOpenOptions {
	QString password;
	PdfEngineId engine = PdfEngineId::Auto;
};

}  // namespace scpdf

#endif  // PDF_ENGINE_TYPES_H
