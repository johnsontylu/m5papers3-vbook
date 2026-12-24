#pragma once

#include "FontManager.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace vbook {

// Text direction is independent of grip orientation: a book may be read in
// horizontal lines while holding the device in portrait, and vice versa.
enum class TextDirection : uint8_t {
    Vertical   = 0, // Columns top-to-bottom, right-to-left (Taiwan traditional)
    Horizontal = 1  // Lines left-to-right, top-to-bottom
};

struct VerticalLayoutConfig {
    int32_t  screenWidth          = 960;
    int32_t  screenHeight         = 540;
    int32_t  marginTop            = 48;  // Sky margin (天頭, leaves room for top bar)
    int32_t  marginBottom         = 44;  // Foot margin (地腳, leaves room for status bar)
    int32_t  marginLeft           = 32;
    int32_t  marginRight          = 36;
    uint16_t fontSize             = 32;  // Character cell size (px)
    int16_t  charSpacing          = 4;   // Vertical gap between characters in a column
    int16_t  lineSpacing          = 16;  // Horizontal gap between columns
    uint8_t  paragraphIndentChars = 2;   // Standard Taiwan publishing 2-em paragraph indent
    bool     enablePunctCentering = true;
    bool     enableKinsoku        = true;
    uint8_t  scToTcMode           = 0;   // Included in cache hash so toggling SC->TC refreshes .idx
    TextDirection textDirection   = TextDirection::Vertical; // Per-book; in cache hash

    // Computes deterministic fingerprint for pagination cache invalidation
    uint32_t computeHash() const;
};

struct PageLayoutResult {
    size_t   startOffset   = 0;
    size_t   nextOffset    = 0; // Byte offset of first character on the next page
    uint32_t charsRendered = 0;
    uint16_t columnsUsed   = 0;
    bool     reachedEnd    = false;
    bool     aborted       = false; // Drawing was stopped by the abort hook; the page is incomplete
};

class VerticalLayoutEngine {
public:
    VerticalLayoutEngine();

    void setConfig(const VerticalLayoutConfig& config);
    const VerticalLayoutConfig& getConfig() const { return _cfg; }

    // Optional hook polled after every drawn glyph; returning true stops drawing (used when a
    // page is prepared in the background and the reader touches the screen).
    using AbortFn = bool (*)(void* ctx);

    // Lays out a single page (direction per config) starting from startOffset in UTF-8 text.
    // When dryRun == true, performs fast pagination calculation without drawing pixels.
    PageLayoutResult layoutPage(const char* utf8Text,
                                size_t textLen,
                                size_t startOffset,
                                FontManager* fontMgr,
                                bool dryRun = false,
                                AbortFn abortFn = nullptr,
                                void* abortCtx = nullptr) const;

    // Computes all page start byte offsets for a chapter/buffer.
    std::vector<uint32_t> paginateAll(const char* utf8Text, size_t textLen) const;

    // UTF-8 decoding helper: decodes one codepoint at pos, advances pos.
    static uint32_t nextUtf8Codepoint(const char* text, size_t len, size_t& pos);

    // Taiwan MOE standard vertical glyph substitution (e.g., 「 -> ﹁, （ -> ︵)
    static uint32_t substituteVerticalCodepoint(uint32_t cp);

    // Punctuation & Kinsoku classification
    static bool isCenterPunctuation(uint32_t cp);
    static bool isNoStartOfLine(uint32_t cp); // 避頭點 (cannot start a column)
    static bool isNoEndOfLine(uint32_t cp);   // 避尾點 (cannot end a column)
    static bool isVerticalDash(uint32_t cp);
    static bool isVerticalEllipsis(uint32_t cp);

private:
    PageLayoutResult layoutPageHorizontal(const char* utf8Text,
                                          size_t textLen,
                                          size_t startOffset,
                                          FontManager* fontMgr,
                                          bool dryRun,
                                          AbortFn abortFn,
                                          void* abortCtx) const;

    struct PlacedGlyph {
        uint32_t       displayCp;
        int32_t        cellX;
        int32_t        cellY;
        GlyphAlignMode alignMode;
    };

    VerticalLayoutConfig _cfg;
};

} // namespace vbook
