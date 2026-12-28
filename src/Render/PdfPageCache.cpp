#include "PdfPageCache.h"

#include <algorithm>

namespace scpdf {

namespace {

qint64 imageBytes(const QImage& img) {
	return img.isNull() ? 0 : static_cast<qint64>(img.sizeInBytes());
}

} // namespace

PdfPageCache::PdfPageCache(qint64 maxBytes) : m_maxBytes(std::max<qint64>(0, maxBytes))
{
}

QImage PdfPageCache::find(const PdfPageCacheKey &key)
{
	auto it = m_entries.find(key);
    if (it == m_entries.end()) return QImage();
    touch(key);
    return it.value().image;
}

void PdfPageCache::insert(const PdfPageCacheKey &key, const QImage &img)
{
	if (img.isNull()) return;

    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
        m_bytes -= it.value().bytes;
        it.value().image = img;
        it.value().bytes = imageBytes(img);
        m_bytes += it.value().bytes;
        touch(key);
    } else {
        Entry entry;
        entry.image = img;
        entry.bytes = imageBytes(img);
        m_entries.insert(key, entry);
        m_lru.append(key);
        m_bytes += entry.bytes;
    }
    evictIfNeeded();
}

void PdfPageCache::clear()
{
	m_entries.clear();
    m_lru.clear();
    m_bytes = 0;
}

void PdfPageCache::removePage(int page)
{
	const QList<PdfPageCacheKey> keys = m_entries.keys();
    for (const PdfPageCacheKey &k : keys) {
        if (k.page != page) continue;
        m_bytes -= m_entries.value(k).bytes;
        m_entries.remove(k);
        m_lru.removeAll(k);
    }
}

void PdfPageCache::touch(const PdfPageCacheKey &key)
{
	m_lru.removeAll(key);
    m_lru.append(key);
}

void PdfPageCache::evictIfNeeded()
{
	while (m_bytes > m_maxBytes && !m_lru.isEmpty()) {
        const PdfPageCacheKey oldest = m_lru.takeFirst();
        auto it = m_entries.find(oldest);
        if (it != m_entries.end()) {
            m_bytes -= it.value().bytes;
            m_entries.erase(it);
        }
    }
}

} // namespace scpdf
