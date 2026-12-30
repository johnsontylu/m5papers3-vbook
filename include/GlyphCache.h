#pragma once

#include <multi_heap.h>
#include <cstddef>
#include <cstdint>

namespace vbook {

// Non-owning view. A null bitmap also caches negative lookups (use the built-in font).
struct CachedGlyph {
    const uint8_t* pixels = nullptr;
    int32_t  pitch      = 0;
    int16_t  bitmapLeft = 0;
    int16_t  bitmapTop  = 0;
    uint16_t width      = 0;
    uint16_t rows       = 0;
    int16_t  ascender   = 0;
};

// Single owner: the reader task. Each node and its bitmap share one allocation inside
// a private PSRAM pool. No system-heap allocations on hits or when recycling a full pool.
class GlyphCache {
public:
    static constexpr size_t kMaxBytes = 2560u * 1024u;
    GlyphCache() = default;
    ~GlyphCache() { clear(); }
    GlyphCache(const GlyphCache&) = delete;
    GlyphCache& operator=(const GlyphCache&) = delete;

    void setLimit(size_t bytes);
    void clear();
    // A hit stays valid until the next insertion or clear(). Insert only after a miss.
    const CachedGlyph* find(uint32_t cp, uint16_t px);
    void insert(uint32_t cp, uint16_t px, const CachedGlyph& glyph);
    size_t size() const { return _count; }
    size_t reservedBytes() const { return _reserved; }
    size_t usedBytes() const;

private:
    struct Node {
        uint32_t cp;
        uint16_t px;
        CachedGlyph glyph;
        multi_heap_handle_t pool;
        Node* hashNext;
        Node* newer;
        Node* older;
    };
    struct Block {
        void* storage = nullptr;
        multi_heap_handle_t pool = nullptr;
    };
    static constexpr size_t kBlockBytes = 256u * 1024u;
    static constexpr size_t kBucketCount = 4096;
    static constexpr size_t kTableBytes = kBucketCount * sizeof(Node*);
    Node*& bucket(uint32_t cp, uint16_t px) {
        return _buckets[(cp ^ (px * 2654435761u)) % kBucketCount];
    }
    void unlink(Node* node);
    void makeNewest(Node* node);
    void evictOldest();
    Node* allocate(size_t bytes);

    Block _blocks[(kMaxBytes + kBlockBytes - 1) / kBlockBytes]{};
    size_t _blockCount = 0;
    size_t _limit = kMaxBytes;
    size_t _reserved = 0;
    size_t _count = 0;
    Node** _buckets = nullptr;
    Node* _newest = nullptr;
    Node* _oldest = nullptr;
};

} // namespace vbook
