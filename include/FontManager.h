#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include "ft2build.h"
#include FT_FREETYPE_H
#include <cstdint>
#include <list>
#include <string>
#include <unordered_map>
#include <vector>

namespace vbook {

enum class GlyphAlignMode : uint8_t {
    Normal = 0,       // Standard CJK / symbol centered in square cell
    CenterPunct,      // Taiwan MOE standard centered punctuation (，。、；：！？)
    VerticalDash,     // Crisp vertical em-dash (︱) drawn inside cell
    VerticalEllipsis  // Crisp vertical 3-dot ellipsis (⋮) drawn inside cell
};

struct FontOption {
    std::string path;          // e.g. "/fonts/NotoSerifTC.ttf" or "builtin://efontTW_24"
    std::string displayName;   // Full UTF-8 display name (basename without extension)
    uint32_t    fileSizeBytes = 0;
    std::string formatTag;     // "TTF", "TTC", "OTF", "內建"
    bool        isBuiltIn     = false;
    bool        supported     = true;
    std::string statusNote;    // e.g. "不支援 CFF OTF"
};

class FontManager {
public:
    // Default 2.5 MB PSRAM LRU glyph bitmap cache
    static constexpr uint32_t    kDefaultCacheBytes   = 2560UL * 1024UL;
    static constexpr uint32_t    kInMemoryFontMaxSize = 4UL * 1024UL * 1024UL;
    static constexpr uint16_t    kDefaultFontSize     = 32;
    static constexpr uint16_t    kFallbackFontSize    = 24;
    static constexpr const char* kBuiltInFontPath     = "builtin://efontTW_24";

    FontManager();
    ~FontManager();

    bool begin(M5Canvas& canvas,
               bool sdMounted,
               const char* ttfPath = "/fonts/default.ttf",
               uint16_t fontSize = kDefaultFontSize,
               uint32_t cacheBytes = kDefaultCacheBytes);

    // Must be called BEFORE SD.end() / HalPaperS3::remountSd(). For a large (streamed) font read by
    // raw sectors this only suspends card access: the face, glyph cache and SD block cache stay in
    // memory and loadFontByPath()/loadPreferredOrFallback() continue with them after the remount
    // if the file is unchanged. Other fonts are closed and reloaded afterwards.
    void releaseSdHandle();
    void unloadFont(); // Closes the font and drops all its caches (diagnostics: cold-start test)

    void scanAvailableFonts(bool sdMounted, const char* fontsDir = "/fonts");
    const std::vector<FontOption>& getAvailableFonts() const { return _availableFonts; }
    size_t getCurrentFontIndex() const;

    bool loadFontByPath(const std::string& path, bool sdMounted);
    bool loadPreferredOrFallback(const std::string& preferredPath, bool sdMounted);
    bool cycleFont(int delta, bool sdMounted);

    void bindCanvas(M5Canvas& canvas);

    void setFontSize(uint16_t px);
    uint16_t getFontSize() const { return _fontSize; }
    uint16_t getEffectiveCellSize() const { return _fontSize; }

    bool isUsingTtf() const { return _ttfLoaded; }
    bool hasSdIoError() const;
    void clearSdIoError();
    const char* getFontLabel() const { return _fontLabel.c_str(); }
    const std::string& getCurrentFontPath() const { return _fontPath; }
    const std::string& getLastLoadNote() const { return _lastLoadNote; }

    void drawGlyphInCell(uint32_t codepoint,
                         int32_t cellX,
                         int32_t cellY,
                         uint16_t cellSize,
                         uint16_t fgColor = TFT_BLACK,
                         uint16_t bgColor = TFT_WHITE,
                         GlyphAlignMode alignMode = GlyphAlignMode::Normal);

    void drawUiText(const char* utf8Text,
                    int32_t x,
                    int32_t y,
                    uint16_t fontSize,
                    uint16_t fgColor = TFT_BLACK,
                    uint16_t bgColor = TFT_WHITE,
                    bool alignRight = false,
                    bool alignCenter = false,
                    bool preferFastUiFont = true);

    static size_t encodeUtf8(uint32_t codepoint, char outBuf[5]);

    // Glyph cache counters since the last takeGlyphStats() call (diagnostics).
    struct GlyphStats {
        uint32_t lookups  = 0; // TTF glyph requests
        uint32_t misses   = 0; // requests that had to be rasterized by FreeType
        uint32_t missUs   = 0; // total time spent rasterizing those misses
        uint32_t sdSectors = 0; // 512-byte font-file sectors read from the SD card
        uint32_t sdSeekUs = 0; // time spent seeking in the font file (file-API fallback only)
        uint32_t sdReadUs = 0; // time spent reading the font file
    };
    GlyphStats takeGlyphStats();
    uint32_t getLastLoadMs() const { return _lastLoadMs; } // duration of the last font file load

    // Diagnostics for the raw-sector font reader
    bool isRawSdMode() const;                 // true: font is read by raw sectors (not the file API)
    static void setForceFileApi(bool force);  // next font load uses the FatFs file API instead
    // Makes the open font look as if its file had been replaced on the card, so the next
    // releaseSdHandle()/reload cycle takes the full-reload branch (test only).
    static void debugMarkFontFileChanged();
    // Reads `samples` sectors of the open font both ways (FatFs file API vs raw sectors) and
    // compares them. Returns false if the check could not run.
    bool verifySdReads(uint32_t samples, uint32_t& checked, uint32_t& mismatches);

private:
    struct CachedGlyph {
        uint64_t key        = 0;
        int16_t  bitmapLeft = 0;
        int16_t  bitmapTop  = 0;
        uint16_t width      = 0;
        uint16_t rows       = 0;
        int16_t  ascender   = 0;
        bool     missing    = false;
        uint8_t* pixels     = nullptr;
        size_t   pixelBytes = 0;
    };

    void unloadCurrentFont();
    void clearGlyphCache();
    const CachedGlyph* lookupOrRasterizeGlyph(uint32_t codepoint, uint16_t pixelSize);
    void blitCachedGlyph(const CachedGlyph& g,
                         int32_t cellX,
                         int32_t cellY,
                         uint16_t cellSize,
                         uint16_t fgColor,
                         uint16_t bgColor,
                         GlyphAlignMode alignMode);

    static std::string extractFontDisplayName(const std::string& path);
    static uint16_t alphaBlend565(uint8_t alpha, uint16_t fg, uint16_t bg);

    void drawVerticalDash(int32_t cellX, int32_t cellY, uint16_t cellSize, uint16_t fgColor);
    void drawVerticalEllipsis(int32_t cellX, int32_t cellY, uint16_t cellSize, uint16_t fgColor);
    void drawFallbackGlyph(uint32_t codepoint,
                           int32_t cellX,
                           int32_t cellY,
                           uint16_t cellSize,
                           uint16_t fgColor,
                           uint16_t bgColor,
                           GlyphAlignMode alignMode);

    FT_Library              _ftLib;
    FT_Face                 _ftFace;
    uint8_t*                _fontMemBuf;
    uint16_t                _ftActivePixelSize;
    int32_t                 _emboldenPer32Px; // 26.6 fixed-point outline embolden strength calibrated at 32px
    bool                    _sdSuspended = false; // card access suspended; glyph cache hits only

    std::list<CachedGlyph>                                         _lruList;
    std::unordered_map<uint64_t, std::list<CachedGlyph>::iterator> _lruMap;
    size_t                                                         _cacheUsedBytes;
    size_t                                                         _cacheMaxBytes;

    M5Canvas*               _canvas;
    bool                    _ttfLoaded;
    uint16_t                _fontSize;
    std::string             _fontPath;
    std::string             _fontLabel;
    std::string             _lastLoadNote;
    std::vector<FontOption> _availableFonts;
    GlyphStats              _glyphStats;
    uint32_t                _lastLoadMs = 0;
};

} // namespace vbook
