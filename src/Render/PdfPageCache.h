#ifndef PDF_PAGE_CACHE_H
#define PDF_PAGE_CACHE_H

#include <QHash>
#include <QImage>
#include <QList>
#include <QSize>
#include <QtGlobal>

namespace scpdf {
	
// Cache 
struct PdfPageCacheKey {
	int page = 0;
	QSize size;
	bool annotations = true;

	bool operator==(const PdfPageCacheKey& other) const noexcept {
		return page == other.page && size == other.size && annotations == other.annotations;
	}
};

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
inline size_t qHash(const PdfPageCacheKey& k, size_t seed = 0) noexcept
#else
inline uint qHash(const PdfPageCacheKey& k, uint seed = 0) noexcept
#endif
{
	// 版本不同  return type different
	// Qt5 没有 qHash(const QSize&)，拆成 width/height 分别哈希；布尔值转成一个"随机"常量参与异或
	return ::qHash(k.page, seed)
	     ^ (::qHash(k.size.width(), seed) << 1)
	     ^ (::qHash(k.size.height(), seed) << 2)
	     ^ (k.annotations ? static_cast<decltype(seed)>(0x9e3779b9u) : static_cast<decltype(seed)>(0));
}

class PdfPageCache
{
public:
	explicit PdfPageCache(qint64 maxBytes = 128LL * 1024 * 1024);

	// Func 
	QImage find(const PdfPageCacheKey &key);
	void insert(const PdfPageCacheKey &key, const QImage& img);
	void clear();
	void removePage(int page);

	int count() const {	return static_cast<int>(m_entries.size());	}
	qint64 bytes() const {	return m_bytes; 	}
	qint64 maxBytes() const {	return m_maxBytes; 	}

private:
	struct Entry {
        QImage image;
        qint64 bytes = 0;
    };

    void touch(const PdfPageCacheKey &key);
    void evictIfNeeded();

    qint64 m_maxBytes = 0;
    qint64 m_bytes = 0;
    QHash<PdfPageCacheKey, Entry> m_entries;
    QList<PdfPageCacheKey> m_lru;   // 尾部 = 最近使用
};


} // namespace scpdf

#endif // PDF_PAGE_CACHE_H