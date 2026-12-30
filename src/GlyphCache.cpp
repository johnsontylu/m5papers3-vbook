#include "GlyphCache.h"
#include <esp_heap_caps.h>
#include <algorithm>
#include <cstring>
#include <new>

namespace vbook {
namespace {
constexpr uint32_t kPsram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
// Leave headroom for chapter decompression, especially with a resident 4 MB font.
constexpr size_t kChapterReserve = 512u * 1024u;
}

void GlyphCache::setLimit(size_t bytes) {
    clear();
    _limit = std::min(bytes, kMaxBytes);
}

size_t GlyphCache::usedBytes() const {
    size_t used = _reserved;
    for (size_t i = 0; i < _blockCount; ++i) {
        used -= multi_heap_free_size(_blocks[i].pool);
    }
    return used;
}

void GlyphCache::clear() {
    while (_oldest) evictOldest();
    for (size_t i = 0; i < _blockCount; ++i) {
        heap_caps_free(_blocks[i].storage);
        _blocks[i] = {};
    }
    heap_caps_free(_buckets);
    _buckets = nullptr;
    _blockCount = _reserved = 0;
}

void GlyphCache::unlink(Node* n) {
    if (n->newer) n->newer->older = n->older;
    else _newest = n->older;
    if (n->older) n->older->newer = n->newer;
    else _oldest = n->newer;
}

void GlyphCache::makeNewest(Node* n) {
    n->newer = nullptr;
    n->older = _newest;
    if (_newest) _newest->newer = n;
    else _oldest = n;
    _newest = n;
}

void GlyphCache::evictOldest() {
    Node* n = _oldest;
    Node** link = &bucket(n->cp, n->px);
    while (*link != n) link = &(*link)->hashNext;
    *link = n->hashNext;
    unlink(n);
    multi_heap_free(n->pool, n);
    --_count;
}

const CachedGlyph* GlyphCache::find(uint32_t cp, uint16_t px) {
    if (!_buckets) return nullptr;
    for (Node* n = bucket(cp, px); n; n = n->hashNext) {
        if (n->cp != cp || n->px != px) continue;
        if (n != _newest) {
            unlink(n);
            makeNewest(n);
        }
        return &n->glyph;
    }
    return nullptr;
}

GlyphCache::Node* GlyphCache::allocate(size_t bytes) {
    // Grow on demand, not at font open: most readers need only a few blocks.
    if (!_buckets) {
        if (_limit <= kTableBytes || heap_caps_get_free_size(kPsram) < kChapterReserve + kTableBytes) return nullptr;
        _buckets = static_cast<Node**>(heap_caps_calloc(kBucketCount, sizeof(Node*), kPsram));
        if (!_buckets) return nullptr;
        _reserved = kTableBytes;
    }
    bool canGrow = true;
    for (;;) {
        for (size_t i = _blockCount; i > 0; --i) {
            auto pool = _blocks[i - 1].pool;
            if (multi_heap_free_size(pool) < bytes) continue;
            if (void* mem = multi_heap_malloc(pool, bytes)) {
                Node* n = new (mem) Node{};
                n->pool = pool;
                return n;
            }
        }
        if (canGrow && _reserved < _limit) {
            const size_t len = std::min(kBlockBytes, _limit - _reserved);
            if (len >= bytes && heap_caps_get_free_size(kPsram) >= len + kChapterReserve) {
                void* mem = heap_caps_malloc(len, kPsram);
                auto pool = mem ? multi_heap_register(mem, len) : nullptr;
                if (pool) {
                    _blocks[_blockCount++] = {mem, pool};
                    _reserved += len;
                    continue;
                }
                heap_caps_free(mem);
            }
            canGrow = false;
        }
        if (!_oldest) return nullptr;
        evictOldest();
    }
}

void GlyphCache::insert(uint32_t cp, uint16_t px, const CachedGlyph& glyph) {
    const size_t pixels = glyph.pixels ? static_cast<size_t>(glyph.width) * glyph.rows : 0;
    // An oversized glyph can still be drawn directly from FreeType, without flushing the LRU.
    if (pixels > kBlockBytes / 2) return;
    Node* n = allocate(sizeof(Node) + pixels);
    if (!n) return;
    n->cp = cp;
    n->px = px;
    n->glyph = glyph;
    if (pixels) {
        auto* dst = reinterpret_cast<uint8_t*>(n + 1);
        for (uint16_t row = 0; row < glyph.rows; ++row) {
            std::memcpy(dst + static_cast<size_t>(row) * glyph.width,
                        glyph.pixels + static_cast<ptrdiff_t>(row) * glyph.pitch, glyph.width);
        }
        n->glyph.pixels = dst;
        n->glyph.pitch = glyph.width;
    }
    Node*& head = bucket(cp, px);
    n->hashNext = head;
    head = n;
    makeNewest(n);
    ++_count;
}

} // namespace vbook
