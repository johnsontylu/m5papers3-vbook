#include "FontManager.h"
#include "FileSupport.h"
#include "SdLogger.h"
#include FT_OUTLINE_H
#include <SD.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

// -----------------------------------------------------------------------------
// PSRAM block-cached SD stream for FreeType
// - Keeps the TTF tables (cmap/hmtx/loca...) and recently used glyf data resident in a 1MB PSRAM
//   cache of 4KB blocks, filled one 512-byte sector at a time: only the sectors FreeType asks
//   for are read from the card.
// - Raw mode: the file's location on the card is looked up once (SD.mapFile) and sectors are then
//   read directly with single-sector CMD17 reads. This avoids FatFs/stdio seeks, which measured
//   11-14 ms each on this platform. No file handle stays open, so the stream survives an SD
//   unmount/remount (suspend()/resume()) with its cache intact.
// - Fallback mode (mapping unavailable): reads through the FatFs file API as before.
// - All SD reads land in an internal-SRAM bounce buffer (never PSRAM).
// - Trips an I/O circuit breaker on SD failure to prevent multi-second hangs.
// -----------------------------------------------------------------------------
namespace {

bool g_fontSdIoFailed = false;

// Font-file SD access counters (diagnostics; reset by FontManager::takeGlyphStats)
struct FontSdStats {
    uint32_t sectors = 0;
    uint32_t seekUs  = 0;
    uint32_t readUs  = 0;
};
FontSdStats g_fontSdStats;

// Diagnostics: makes the next font open use the FatFs file API instead of raw sector reads.
bool g_fontForceFileApi = false;

struct BufferedSdFile {
    static constexpr size_t   kBlockShift      = 12;                       // 4096-byte cache blocks
    static constexpr size_t   kBlockSize       = 1u << kBlockShift;
    static constexpr uint32_t kSectorSize      = 512;
    static constexpr uint32_t kSectorsPerBlock = kBlockSize / kSectorSize; // 8
    static constexpr size_t   kNumSlots        = 256;                      // 256 * 4KB = 1MB PSRAM
    static constexpr size_t   kNoPos           = static_cast<size_t>(-1);

    struct CacheSlot {
        uint32_t blockIdx  = 0xFFFFFFFFu;
        uint8_t  validMask = 0; // bit n set: sector n of this block is cached
        uint32_t lastUse   = 0;
    };

    std::string   path;
    fs::SdFileMap map;                 // raw mode: where the file is stored on the card
    bool          rawMode    = false;
    bool          suspended  = false;  // SD card unavailable: no reads until resume()
    File          file;                // fallback mode: FatFs file handle
    size_t        filePos    = kNoPos; // fallback mode: position of the handle (skips redundant seeks)
    size_t        fileSize   = 0;
    size_t        logicalPos = 0;
    uint8_t*      sramBuf    = nullptr; // 4KB internal SRAM bounce buffer for SD reads
    uint8_t*      cachePool  = nullptr; // PSRAM pool (or a single internal 4KB block as last resort)
    size_t        slotCount  = 0;
    CacheSlot     slots[kNumSlots];
    uint32_t      accessTick        = 0;
    uint32_t      sdReadsSinceYield = 0;
    uint32_t      cacheHits         = 0;
    uint32_t      cacheMisses       = 0;
    uint32_t      sectorsRead       = 0;
    bool          ioFailed          = false;

    BufferedSdFile() {
        // Bounce buffer MUST live in internal SRAM (never PSRAM) for safe ESP32-S3 SPI SD reads!
        sramBuf = static_cast<uint8_t*>(
            heap_caps_malloc(kBlockSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        cachePool = static_cast<uint8_t*>(ps_malloc(kNumSlots * kBlockSize));
        if (cachePool) {
            slotCount = kNumSlots;
        } else {
            cachePool = static_cast<uint8_t*>(
                heap_caps_malloc(kBlockSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
            slotCount = cachePool ? 1 : 0;
        }
    }

    ~BufferedSdFile() {
        if (cacheHits > 0 || cacheMisses > 0) {
            Serial.printf("[BufferedSdFile] Closed stream (cacheHits=%lu, cacheMisses=%lu, sdSectors=%lu, raw=%d, ioFailed=%d)\n",
                          static_cast<unsigned long>(cacheHits),
                          static_cast<unsigned long>(cacheMisses),
                          static_cast<unsigned long>(sectorsRead),
                          rawMode ? 1 : 0,
                          ioFailed ? 1 : 0);
        }
        if (file) {
            file.close();
        }
        if (cachePool) {
            free(cachePool);
            cachePool = nullptr;
        }
        if (sramBuf) {
            free(sramBuf);
            sramBuf = nullptr;
        }
    }

    bool usable() const { return sramBuf != nullptr && cachePool != nullptr && slotCount > 0; }

    // Reads `count` consecutive file sectors (count <= kSectorsPerBlock) into the internal bounce
    // buffer `dst`.
    bool readFileSectors(uint32_t fileSector, uint32_t count, uint8_t* dst) {
        const uint32_t t0 = micros();
        bool ok           = true;
        if (rawMode) {
            uint32_t done = 0;
            while (done < count) {
                uint32_t lba     = 0;
                uint32_t runLeft = 0;
                if (!map.locate(fileSector + done, &lba, &runLeft)) {
                    ok = false;
                    break;
                }
                const uint32_t n = std::min<uint32_t>(count - done, runLeft);
                if (!SD.readRAWMulti(dst + static_cast<size_t>(done) * kSectorSize, lba, n)) {
                    ok = false;
                    break;
                }
                done += n;
            }
            g_fontSdStats.readUs += micros() - t0;
        } else {
            const size_t pos  = static_cast<size_t>(fileSector) * kSectorSize;
            const size_t want = std::min<size_t>(static_cast<size_t>(count) * kSectorSize, fileSize - pos);
            if (filePos != pos) {
                ok = file && file.seek(static_cast<uint32_t>(pos), SeekSet);
            }
            const uint32_t t1 = micros();
            g_fontSdStats.seekUs += t1 - t0;
            size_t got = 0;
            while (ok && got < want) {
                const size_t r = file.read(dst + got, std::min<size_t>(kSectorSize, want - got));
                if (r == 0) {
                    break;
                }
                got += r;
            }
            ok      = ok && (got == want);
            filePos = ok ? (pos + got) : kNoPos;
            g_fontSdStats.readUs += micros() - t1;
        }
        if (ok) {
            g_fontSdStats.sectors += count;
            sectorsRead += count;
        }
        return ok;
    }

    // Returns the cached 4KB block `blockIdx` with sectors s0..s1 of it valid (reading the
    // missing ones from the card), or nullptr on failure.
    const uint8_t* fetchSectors(uint32_t blockIdx, uint32_t s0, uint32_t s1) {
        if (suspended) {
            // The owner must not rasterize while the card is unavailable. Flag it as an I/O error
            // so the glyph is retried later instead of being cached as missing.
            g_fontSdIoFailed = true;
            return nullptr;
        }
        if (ioFailed || !usable()) {
            return nullptr;
        }

        // 1. Find the block's slot, or pick the least recently used one
        size_t   slot       = kNoPos;
        size_t   victim     = 0;
        uint32_t oldestTick = 0xFFFFFFFFu;
        for (size_t i = 0; i < slotCount; ++i) {
            if (slots[i].blockIdx == blockIdx) {
                slot = i;
                break;
            }
            if (slots[i].blockIdx == 0xFFFFFFFFu) {
                victim     = i;
                oldestTick = 0;
            } else if (slots[i].lastUse < oldestTick) {
                oldestTick = slots[i].lastUse;
                victim     = i;
            }
        }
        if (slot == kNoPos) {
            slot                  = victim;
            slots[slot].blockIdx  = blockIdx;
            slots[slot].validMask = 0;
        }
        slots[slot].lastUse = ++accessTick;
        uint8_t* blk        = cachePool + slot * kBlockSize;

        if (!rawMode) {
            // File-API reads pay a fixed seek cost per call, so fetch the whole block at once.
            const uint32_t lastFileSector = static_cast<uint32_t>((fileSize - 1) / kSectorSize);
            s0 = 0;
            s1 = std::min<uint32_t>(kSectorsPerBlock - 1, lastFileSector - blockIdx * kSectorsPerBlock);
        }

        uint8_t need = 0;
        for (uint32_t s = s0; s <= s1; ++s) {
            need |= static_cast<uint8_t>(1u << s);
        }
        const uint8_t missing = need & static_cast<uint8_t>(~slots[slot].validMask);
        if (missing == 0) {
            ++cacheHits;
            return blk;
        }
        ++cacheMisses;

        // 2. Read each run of missing sectors (single-sector CMD17 reads into the bounce buffer)
        uint32_t s = s0;
        while (s <= s1) {
            if (!(missing & (1u << s))) {
                ++s;
                continue;
            }
            uint32_t e = s;
            while (e + 1 <= s1 && (missing & (1u << (e + 1)))) {
                ++e;
            }
            const uint32_t n          = e - s + 1;
            const uint32_t fileSector = blockIdx * kSectorsPerBlock + s;
            bool ok                   = readFileSectors(fileSector, n, sramBuf);
            if (!ok) {
                delay(5);
                ok = readFileSectors(fileSector, n, sramBuf);
            }
            if (!ok) {
                ioFailed         = true;
                g_fontSdIoFailed = true;
                if (slots[slot].validMask == 0) {
                    slots[slot].blockIdx = 0xFFFFFFFFu;
                }
                Serial.printf("[BufferedSdFile] ERROR: SD read failed at file sector %lu (+%lu); circuit-breaker tripped!\n",
                              static_cast<unsigned long>(fileSector),
                              static_cast<unsigned long>(n));
                return nullptr;
            }
            std::memcpy(blk + static_cast<size_t>(s) * kSectorSize, sramBuf, static_cast<size_t>(n) * kSectorSize);
            for (uint32_t b = s; b <= e; ++b) {
                slots[slot].validMask |= static_cast<uint8_t>(1u << b);
            }
            s = e + 1;
        }

        if (++sdReadsSinceYield >= 8) {
            sdReadsSinceYield = 0;
            yield();
        }
        return blk;
    }

    size_t readBytes(uint8_t* dst, size_t count) {
        if (!dst || count == 0 || logicalPos >= fileSize) {
            return 0;
        }
        if (logicalPos + count > fileSize) {
            count = fileSize - logicalPos;
        }

        size_t totalRead = 0;
        while (totalRead < count) {
            const uint32_t blockIdx = static_cast<uint32_t>(logicalPos >> kBlockShift);
            const size_t   offInBlk = logicalPos & (kBlockSize - 1);
            const size_t   toCopy   = std::min<size_t>(kBlockSize - offInBlk, count - totalRead);
            const uint32_t s0       = static_cast<uint32_t>(offInBlk / kSectorSize);
            const uint32_t s1       = static_cast<uint32_t>((offInBlk + toCopy - 1) / kSectorSize);
            const uint8_t* blk      = fetchSectors(blockIdx, s0, s1);
            if (!blk) {
                break;
            }
            std::memcpy(dst + totalRead, blk + offInBlk, toCopy);
            logicalPos += toCopy;
            totalRead  += toCopy;
        }
        return totalRead;
    }

    bool seekTo(size_t target) {
        if (target > fileSize) {
            return false;
        }
        logicalPos = target;
        return true;
    }

    // Stops all card access (before an SD unmount). The cache and the mapping stay in memory.
    void suspend() {
        suspended = true;
        if (file) {
            file.close();
        }
        filePos = kNoPos;
    }

    // After a remount: looks the file up again and continues if it is still the same file.
    bool resume() {
        if (!rawMode) {
            return false;
        }
        fs::SdFileMap fresh;
        if (!SD.mapFile(path.c_str(), fresh) ||
            fresh.fileSize != map.fileSize ||
            fresh.timestamp != map.timestamp) {
            return false;
        }
        map       = std::move(fresh);
        suspended = false;
        ioFailed  = false;
        return true;
    }
};

// The stream of the currently open font face (FreeType opens exactly one at a time here).
BufferedSdFile* g_activeFontStream = nullptr;

} // namespace

FT_FILE* OFR_fopen(const char* filename, const char* mode) {
    if (!filename || (mode && mode[0] == 'w')) {
        return nullptr;
    }
    g_fontSdIoFailed   = false;
    BufferedSdFile* bf = new BufferedSdFile();
    if (!bf->usable()) {
        delete bf;
        return nullptr;
    }
    bf->path = filename;

    const uint32_t mapStartUs = micros();
    if (!g_fontForceFileApi && SD.mapFile(filename, bf->map)) {
        bf->rawMode  = true;
        bf->fileSize = bf->map.fileSize;
    } else {
        bf->file = SD.open(filename, FILE_READ);
        if (!bf->file || bf->file.isDirectory()) {
            delete bf;
            return nullptr;
        }
        bf->fileSize = bf->file.size();
    }
    bf->logicalPos = 0;
    Serial.printf("[BufferedSdFile] Opened '%s' (%u bytes, %s, %u extent(s), lookup %.1f ms)\n",
                  filename,
                  static_cast<unsigned>(bf->fileSize),
                  bf->rawMode ? "raw sector reads" : "file API",
                  static_cast<unsigned>(bf->map.extents.size()),
                  (micros() - mapStartUs) / 1000.0);
    g_activeFontStream = bf;
    return static_cast<FT_FILE*>(bf);
}

void OFR_fclose(FT_FILE* stream) {
    if (!stream) {
        return;
    }
    BufferedSdFile* bf = static_cast<BufferedSdFile*>(stream);
    if (g_activeFontStream == bf) {
        g_activeFontStream = nullptr;
    }
    delete bf;
}

size_t OFR_fread(void* ptr, size_t size, size_t nmemb, FT_FILE* stream) {
    if (!stream || !ptr || size == 0 || nmemb == 0) {
        return 0;
    }
    BufferedSdFile* bf = static_cast<BufferedSdFile*>(stream);
    const size_t rd    = bf->readBytes(static_cast<uint8_t*>(ptr), size * nmemb);
    return rd / size;
}

int OFR_fseek(FT_FILE* stream, long int offset, int whence) {
    if (!stream) {
        return -1;
    }
    BufferedSdFile* bf = static_cast<BufferedSdFile*>(stream);
    long int target    = 0;
    if (whence == SEEK_SET) {
        target = offset;
    } else if (whence == SEEK_CUR) {
        target = static_cast<long int>(bf->logicalPos) + offset;
    } else if (whence == SEEK_END) {
        target = static_cast<long int>(bf->fileSize) + offset;
    } else {
        return -1;
    }
    if (target < 0) {
        return -1;
    }
    return bf->seekTo(static_cast<size_t>(target)) ? 0 : -1;
}

long int OFR_ftell(FT_FILE* stream) {
    if (!stream) {
        return -1L;
    }
    return static_cast<long int>(static_cast<BufferedSdFile*>(stream)->logicalPos);
}

namespace vbook {

namespace {

bool hasFontExtension(const std::string& path) {
    if (path.size() < 4) {
        return false;
    }
    std::string ext = path.substr(path.size() - 4);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return (ext == ".ttf" || ext == ".otf" || ext == ".ttc");
}

void* allocPsram(size_t sz) {
    void* p = ps_malloc(sz);
    return p ? p : malloc(sz);
}

} // namespace

FontManager::FontManager()
    : _ftLib(nullptr),
      _ftFace(nullptr),
      _fontMemBuf(nullptr),
      _ftActivePixelSize(0),
      _emboldenPer32Px(0),
      _cacheUsedBytes(0),
      _cacheMaxBytes(kDefaultCacheBytes),
      _canvas(nullptr),
      _ttfLoaded(false),
      _fontSize(kDefaultFontSize),
      _fontPath(kBuiltInFontPath),
      _fontLabel("內建 efontTW") {}

FontManager::~FontManager() {
    unloadCurrentFont();
    if (_ftLib) {
        FT_Done_FreeType(_ftLib);
        _ftLib = nullptr;
    }
}

void FontManager::clearGlyphCache() {
    for (auto& g : _lruList) {
        if (g.pixels) {
            free(g.pixels);
            g.pixels = nullptr;
        }
    }
    _lruList.clear();
    _lruMap.clear();
    _cacheUsedBytes = 0;
}

void FontManager::unloadCurrentFont() {
    clearGlyphCache();
    if (_ftFace) {
        FT_Done_Face(_ftFace);
        _ftFace = nullptr;
    }
    if (_fontMemBuf) {
        free(_fontMemBuf);
        _fontMemBuf = nullptr;
    }
    _ftActivePixelSize = 0;
    _emboldenPer32Px   = 0;
    _ttfLoaded         = false;
    _sdSuspended       = false;
    g_fontSdIoFailed   = false;
}

bool FontManager::hasSdIoError() const {
    return g_fontSdIoFailed;
}

FontManager::GlyphStats FontManager::takeGlyphStats() {
    GlyphStats s  = _glyphStats;
    s.sdSectors   = g_fontSdStats.sectors;
    s.sdSeekUs    = g_fontSdStats.seekUs;
    s.sdReadUs    = g_fontSdStats.readUs;
    _glyphStats   = GlyphStats{};
    g_fontSdStats = FontSdStats{};
    return s;
}

void FontManager::clearSdIoError() {
    g_fontSdIoFailed = false;
}

void FontManager::releaseSdHandle() {
    // Must run BEFORE SD.end(): afterwards nothing may touch the card on behalf of the font.
    if (_ttfLoaded && _ftFace && !_fontMemBuf && g_activeFontStream && g_activeFontStream->rawMode) {
        // Raw-sector streams hold no file handle. Keep the FreeType face, the glyph cache and the
        // SD block cache; loadFontByPath() continues with them after the remount if the file is
        // unchanged. Until then glyphs come from the cache only (see lookupOrRasterizeGlyph).
        g_activeFontStream->suspend();
        _sdSuspended = true;
        return;
    }
    // In-memory fonts and file-API streams: close everything (the font is reloaded afterwards).
    unloadCurrentFont();
}

void FontManager::unloadFont() {
    unloadCurrentFont();
}

void FontManager::setForceFileApi(bool force) {
    g_fontForceFileApi = force;
}

void FontManager::debugMarkFontFileChanged() {
    if (g_activeFontStream) {
        g_activeFontStream->map.timestamp ^= 1u;
    }
}

bool FontManager::isRawSdMode() const {
    return _ttfLoaded && _ftFace && g_activeFontStream && g_activeFontStream->rawMode;
}

bool FontManager::verifySdReads(uint32_t samples, uint32_t& checked, uint32_t& mismatches) {
    checked    = 0;
    mismatches = 0;
    BufferedSdFile* bf = g_activeFontStream;
    if (!bf || !bf->rawMode || bf->suspended || bf->fileSize == 0) {
        return false;
    }
    File f       = SD.open(bf->path.c_str(), FILE_READ);
    uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!f || !buf) {
        if (f) f.close();
        free(buf);
        return false;
    }

    const uint32_t total = static_cast<uint32_t>((bf->fileSize + 511u) / 512u);
    for (uint32_t i = 0; i < samples; ++i) {
        // First and last sector, then sectors spread over the whole file
        const uint32_t sector = (i == 0) ? 0
                              : (i == 1) ? (total - 1)
                              : static_cast<uint32_t>((static_cast<uint64_t>(i) * 2654435761ull) % total);
        const size_t pos  = static_cast<size_t>(sector) * 512u;
        const size_t want = std::min<size_t>(512, bf->fileSize - pos);
        uint32_t lba      = 0;
        uint32_t runLeft  = 0;
        const bool ok = bf->map.locate(sector, &lba, &runLeft) &&
                        f.seek(static_cast<uint32_t>(pos), SeekSet) &&
                        f.read(buf, want) == want &&
                        SD.readRAWMulti(buf + 512, lba, 1);
        ++checked;
        if (!ok || std::memcmp(buf, buf + 512, want) != 0) {
            ++mismatches;
        }
        if ((i & 15u) == 15u) {
            yield();
        }
    }
    f.close();
    free(buf);
    return true;
}

std::string FontManager::extractFontDisplayName(const std::string& path) {
    if (path == kBuiltInFontPath) {
        return "內建 efontTW";
    }
    const size_t slash = path.find_last_of('/');
    std::string fname  = (slash != std::string::npos) ? path.substr(slash + 1) : path;
    const size_t dot   = fname.find_last_of('.');
    if (dot != std::string::npos) {
        fname = fname.substr(0, dot);
    }
    // Preserve full UTF-8 filename (never byte-slice multi-byte CJK chars); UI truncates by codepoint.
    return fname;
}

void FontManager::scanAvailableFonts(bool sdMounted, const char* fontsDir) {
    _availableFonts.clear();

    if (sdMounted && fontsDir && SD.exists(fontsDir)) {
        File dir = SD.open(fontsDir);
        if (dir && dir.isDirectory()) {
            uint32_t scanned = 0;
            File entry       = dir.openNextFile();
            while (entry) {
                if (!entry.isDirectory()) {
                    std::string name = entry.name();
                    std::string fullPath;
                    if (!name.empty() && name[0] == '/') {
                        fullPath = name;
                    } else {
                        fullPath = std::string(fontsDir) + "/" + name;
                    }

                    const size_t sl        = fullPath.find_last_of('/');
                    const std::string base = (sl != std::string::npos) ? fullPath.substr(sl + 1) : fullPath;
                    if (!base.empty() && base[0] != '.' && hasFontExtension(fullPath)) {
                        FontOption opt;
                        opt.path          = fullPath;
                        opt.displayName   = extractFontDisplayName(fullPath);
                        opt.fileSizeBytes = static_cast<uint32_t>(entry.size());
                        opt.isBuiltIn     = false;

                        // Probe 4-byte font header via internal-SRAM stack buffer (single CMD17 sector)
                        uint8_t magic[4] = {0, 0, 0, 0};
                        const size_t rd  = (opt.fileSizeBytes >= 4) ? entry.read(magic, 4) : 0;

                        if (opt.fileSizeBytes < 64 || rd < 4) {
                            opt.formatTag  = "ERR";
                            opt.supported  = false;
                            opt.statusNote = "檔案空白或損毀";
                        } else if (magic[0] == 'O' && magic[1] == 'T' && magic[2] == 'T' && magic[3] == 'O') {
                            opt.formatTag  = "OTF";
                            opt.supported  = false;
                            opt.statusNote = "不支援 CFF OTF";
                        } else if (magic[0] == 't' && magic[1] == 't' && magic[2] == 'c' && magic[3] == 'f') {
                            opt.formatTag = "TTC";
                            opt.supported = true;
                        } else if ((magic[0] == 0x00 && magic[1] == 0x01 && magic[2] == 0x00 && magic[3] == 0x00) ||
                                   (magic[0] == 't' && magic[1] == 'r' && magic[2] == 'u' && magic[3] == 'e')) {
                            opt.formatTag = "TTF";
                            opt.supported = true;
                        } else {
                            // Unknown sfnt variant: still allow FreeType to try if extension is .ttf/.ttc
                            std::string ext = fullPath.substr(fullPath.size() - 4);
                            for (char& c : ext) {
                                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                            }
                            opt.formatTag = (ext == ".ttc") ? "TTC" : ((ext == ".otf") ? "OTF" : "TTF");
                            opt.supported = (ext != ".otf");
                            if (!opt.supported) {
                                opt.statusNote = "不支援此 OTF 格式";
                            }
                        }

                        if (opt.supported) {
                            opt.statusNote = (opt.fileSizeBytes <= kInMemoryFontMaxSize) ? "PSRAM 常駐" : "串流快取";
                        }

                        _availableFonts.push_back(std::move(opt));
                    }
                }
                entry.close();
                if (++scanned % 8 == 0) {
                    yield();
                }
                entry = dir.openNextFile();
            }
            dir.close();
        }
    }

    // Add built-in fallback font so users can always switch to it directly
    FontOption builtIn;
    builtIn.path          = kBuiltInFontPath;
    builtIn.displayName   = "內建 efontTW";
    builtIn.fileSizeBytes = 0;
    builtIn.formatTag     = "內建";
    builtIn.isBuiltIn     = true;
    builtIn.supported     = true;
    builtIn.statusNote    = "內建 24px 點陣";
    _availableFonts.push_back(std::move(builtIn));

    // Order: default.ttf -> other supported SD fonts (A-Z) -> built-in -> unsupported files (diagnostics)
    std::sort(_availableFonts.begin(),
              _availableFonts.end(),
              [](const FontOption& a, const FontOption& b) {
                  auto rank = [](const FontOption& o) -> int {
                      if (!o.supported) return 3;
                      if (o.isBuiltIn) return 2;
                      if (o.path == "/fonts/default.ttf") return 0;
                      return 1;
                  };
                  const int ra = rank(a);
                  const int rb = rank(b);
                  if (ra != rb) return ra < rb;
                  return a.displayName < b.displayName;
              });

    Serial.printf("[FontManager] Found %u font option(s).\n", static_cast<unsigned>(_availableFonts.size()));
}

size_t FontManager::getCurrentFontIndex() const {
    for (size_t i = 0; i < _availableFonts.size(); ++i) {
        if (_availableFonts[i].path == _fontPath) {
            return i;
        }
    }
    return _availableFonts.empty() ? 0 : (_availableFonts.size() - 1);
}

bool FontManager::loadFontByPath(const std::string& path, bool sdMounted) {
    const uint32_t     loadStartMs = millis();
    const FontSdStats  sdBefore    = g_fontSdStats;
    struct LoadTimer {
        FontManager&       self;
        const uint32_t     startMs;
        const FontSdStats  before;
        const std::string& path;
        ~LoadTimer() {
            self._lastLoadMs = millis() - startMs;
            Serial.printf("[FontManager] load '%s' took %lu ms (sdSectors=%lu seek=%.1f ms read=%.1f ms)\n",
                          path.c_str(),
                          static_cast<unsigned long>(self._lastLoadMs),
                          static_cast<unsigned long>(g_fontSdStats.sectors - before.sectors),
                          (g_fontSdStats.seekUs - before.seekUs) / 1000.0,
                          (g_fontSdStats.readUs - before.readUs) / 1000.0);
        }
    } loadTimer{*this, loadStartMs, sdBefore, path};

    // Same font as the one whose SD access was suspended by releaseSdHandle(): if the file on the
    // card is still the same, continue with the open face and its caches instead of reloading.
    if (_sdSuspended && _ttfLoaded && _ftFace && sdMounted && path == _fontPath) {
        if (g_activeFontStream && g_activeFontStream->resume()) {
            _sdSuspended     = false;
            g_fontSdIoFailed = false;
            _lastLoadNote.clear();
            Serial.printf("[FontManager] Resumed '%s' after SD remount (glyph cache kept: %u glyphs)\n",
                          path.c_str(),
                          static_cast<unsigned>(_lruList.size()));
            return true;
        }
        Serial.printf("[FontManager] '%s' changed or missing after SD remount; reloading.\n", path.c_str());
    }

    unloadCurrentFont();
    _lastLoadNote.clear();

    if (!_ftLib) {
        const FT_Error initErr = FT_Init_FreeType(&_ftLib);
        if (initErr != 0) {
            Serial.printf("[FontManager] FT_Init_FreeType failed: 0x%02X\n", static_cast<unsigned>(initErr));
            _fontPath  = kBuiltInFontPath;
            _fontLabel = "內建 efontTW";
            return false;
        }
    }

    if (path == kBuiltInFontPath) {
        _ttfLoaded = false;
        _fontPath  = kBuiltInFontPath;
        _fontLabel = "內建 efontTW";
        return true;
    }

    if (sdMounted && !path.empty() && SD.exists(path.c_str())) {
        File probe = SD.open(path.c_str(), FILE_READ);
        if (!probe || probe.isDirectory()) {
            if (probe) probe.close();
            _lastLoadNote = "字型開檔失敗";
        } else {
            const size_t fSize = probe.size();
            uint8_t magic[4]   = {0, 0, 0, 0};
            probe.read(magic, 4);
            probe.close();

            if (magic[0] == 'O' && magic[1] == 'T' && magic[2] == 'T' && magic[3] == 'O') {
                Serial.printf("[FontManager] '%s' is CFF/OTF ('OTTO', %.2f MB); TrueType (.ttf) required.\n",
                              path.c_str(),
                              fSize / (1024.0f * 1024.0f));
                _lastLoadNote = "OTF(CFF)不支援，請用TTF";
            } else {
                FT_Error err = 0;
                if (fSize > 0 && fSize <= kInMemoryFontMaxSize) {
                    _fontMemBuf = static_cast<uint8_t*>(ps_malloc(fSize));
                    if (_fontMemBuf) {
                        File rf = SD.open(path.c_str(), FILE_READ);
                        size_t totalRd = 0;
                        uint8_t* sramTmp = static_cast<uint8_t*>(
                            heap_caps_malloc(512, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
                        if (rf && sramTmp) {
                            while (totalRd < fSize) {
                                const size_t chunk = std::min<size_t>(512, fSize - totalRd);
                                const size_t r     = rf.read(sramTmp, chunk);
                                if (r == 0) break;
                                std::memcpy(_fontMemBuf + totalRd, sramTmp, r);
                                totalRd += r;
                                if ((totalRd & 0x3FFFu) == 0) yield();
                            }
                        }
                        if (sramTmp) free(sramTmp);
                        if (rf) rf.close();
                        if (totalRd == fSize) {
                            err = FT_New_Memory_Face(_ftLib, _fontMemBuf, static_cast<FT_Long>(fSize), 0, &_ftFace);
                        } else {
                            free(_fontMemBuf);
                            _fontMemBuf = nullptr;
                            err = FT_New_Face(_ftLib, path.c_str(), 0, &_ftFace);
                        }
                    } else {
                        err = FT_New_Face(_ftLib, path.c_str(), 0, &_ftFace);
                    }
                } else {
                    err = FT_New_Face(_ftLib, path.c_str(), 0, &_ftFace);
                }

                if (err == 0 && _ftFace) {
                    FT_Select_Charmap(_ftFace, FT_ENCODING_UNICODE);
                    FT_Set_Pixel_Sizes(_ftFace, 0, _fontSize);
                    _ftActivePixelSize = _fontSize;

                    const FT_UInt g1 = FT_Get_Char_Index(_ftFace, 0x9019);
                    const FT_UInt g2 = FT_Get_Char_Index(_ftFace, 0x53F0);
                    const FT_UInt g3 = FT_Get_Char_Index(_ftFace, 0x66F8);

                    // Probe stroke ink density of '書' (0x66F8) at 32px to auto-calibrate E-Ink emboldening
                    // (Google Fonts Variable Fonts default to ExtraLight wght=200 outlines -> need bolder strokes!)
                    _emboldenPer32Px = 28; // Default subtle E-Ink crispness boost (~0.44px at 32px)
                    if (g3 != 0) {
                        FT_Set_Pixel_Sizes(_ftFace, 0, 32);
                        if (FT_Load_Glyph(_ftFace, g3, FT_LOAD_NO_HINTING) == 0 &&
                            FT_Render_Glyph(_ftFace->glyph, FT_RENDER_MODE_NORMAL) == 0) {
                            const FT_Bitmap& pbm = _ftFace->glyph->bitmap;
                            uint32_t sumAlpha    = 0;
                            uint32_t nzCount     = 0;
                            if (pbm.buffer && pbm.width > 0 && pbm.rows > 0) {
                                for (uint32_t r = 0; r < pbm.rows; ++r) {
                                    const uint8_t* rowPtr = pbm.buffer + r * static_cast<uint32_t>(std::abs(pbm.pitch));
                                    for (uint32_t c = 0; c < pbm.width; ++c) {
                                        if (rowPtr[c] > 0) {
                                            sumAlpha += rowPtr[c];
                                            ++nzCount;
                                        }
                                    }
                                }
                            }
                            const uint32_t inkPct   = (sumAlpha * 100u) / (32u * 32u * 255u);
                            const uint32_t avgAlpha = (nzCount > 0) ? (sumAlpha / nzCount) : 0;
                            if (inkPct < 18) {
                                // ExtraLight / Variable Font base outline (e.g., NotoSerifTC wght=200) -> Book/Medium
                                _emboldenPer32Px = 80; // ~1.25px stroke boost at 32px
                            } else if (inkPct < 26) {
                                // Light / thin serif -> crisp Regular
                                _emboldenPer32Px = 52; // ~0.81px stroke boost at 32px
                            } else if (inkPct < 34) {
                                // Regular -> subtle E-Ink darkening
                                _emboldenPer32Px = 28; // ~0.44px stroke boost at 32px
                            } else {
                                // Already Medium / Bold
                                _emboldenPer32Px = 0;
                            }
                            Serial.printf("[FontManager] Ink probe '書'@32px: inkPct=%lu%%, avgAlpha=%lu -> embolden=%.2fpx\n",
                                          static_cast<unsigned long>(inkPct),
                                          static_cast<unsigned long>(avgAlpha),
                                          static_cast<double>(_emboldenPer32Px) / 64.0);
                        }
                        FT_Set_Pixel_Sizes(_ftFace, 0, _fontSize);
                        _ftActivePixelSize = _fontSize;
                    }

                    Serial.printf("[FontManager] Loaded TTF '%s' (%.2f MB, glyphs=%ld, inPSRAM=%d, testGIDs=%u/%u/%u)\n",
                                  path.c_str(),
                                  fSize / (1024.0f * 1024.0f),
                                  static_cast<long>(_ftFace->num_glyphs),
                                  _fontMemBuf ? 1 : 0,
                                  static_cast<unsigned>(g1),
                                  static_cast<unsigned>(g2),
                                  static_cast<unsigned>(g3));

                    _ttfLoaded = true;
                    _fontPath  = path;
                    _fontLabel = extractFontDisplayName(path);
                    if (g1 == 0 && g2 == 0 && g3 == 0) {
                        _lastLoadNote = "字型缺中文字，已自動補字";
                    }
                    return true;
                } else {
                    VBOOK_LOGE("FONT",
                               "FT_New_Face failed for '%s' (size=%lu, FT_Error=0x%02X)",
                               path.c_str(),
                               static_cast<unsigned long>(fSize),
                               static_cast<unsigned>(err));
                    _lastLoadNote = "字型載入失敗，改用內建字";
                    unloadCurrentFont();
                }
            }
        }
    }

    _ttfLoaded = false;
    _fontPath  = kBuiltInFontPath;
    _fontLabel = "內建 efontTW";
    return false;
}

bool FontManager::loadPreferredOrFallback(const std::string& preferredPath, bool sdMounted) {
    if (preferredPath == kBuiltInFontPath) {
        return loadFontByPath(kBuiltInFontPath, sdMounted);
    }
    if (sdMounted && !preferredPath.empty() && SD.exists(preferredPath.c_str())) {
        if (loadFontByPath(preferredPath, sdMounted)) {
            return true;
        }
    }
    // Preferred font missing or failed -> fallback to first supported SD font before built-in
    if (sdMounted) {
        if (_availableFonts.empty()) {
            scanAvailableFonts(sdMounted, "/fonts"); // begin() defers the directory scan
        }
        for (const auto& opt : _availableFonts) {
            if (!opt.isBuiltIn && opt.supported && opt.path != preferredPath) {
                if (loadFontByPath(opt.path, sdMounted)) {
                    return true;
                }
            }
        }
    }
    return loadFontByPath(kBuiltInFontPath, sdMounted);
}

bool FontManager::cycleFont(int delta, bool sdMounted) {
    if (_availableFonts.size() <= 1) {
        return false;
    }
    const int n   = static_cast<int>(_availableFonts.size());
    const int cur = static_cast<int>(getCurrentFontIndex());
    for (int step = 1; step <= n; ++step) {
        const int idx = ((cur + delta * step) % n + n) % n;
        if (_availableFonts[idx].supported) {
            if (_availableFonts[idx].path == _fontPath) {
                return false;
            }
            return loadFontByPath(_availableFonts[idx].path, sdMounted);
        }
    }
    return false;
}

bool FontManager::begin(M5Canvas& canvas,
                        bool sdMounted,
                        const char* ttfPath,
                        uint16_t fontSize,
                        uint32_t cacheBytes) {
    _canvas        = &canvas;
    _fontSize      = fontSize;
    _cacheMaxBytes = cacheBytes;

    // The /fonts directory listing is not needed to load the preferred font; the caller runs
    // scanAvailableFonts() after the first screen is up (it is also run on demand by the fallback
    // search and by the font picker).
    const std::string target = (ttfPath && ttfPath[0] != '\0') ? std::string(ttfPath) : std::string("/fonts/default.ttf");
    loadPreferredOrFallback(target, sdMounted);
    return true;
}

void FontManager::bindCanvas(M5Canvas& canvas) {
    _canvas = &canvas;
}

void FontManager::setFontSize(uint16_t px) {
    if (px < 16) {
        px = 16;
    } else if (px > 64) {
        px = 64;
    }
    _fontSize = px;
}

size_t FontManager::encodeUtf8(uint32_t cp, char outBuf[5]) {
    if (cp <= 0x7F) {
        outBuf[0] = static_cast<char>(cp);
        outBuf[1] = '\0';
        return 1;
    } else if (cp <= 0x7FF) {
        outBuf[0] = static_cast<char>(0xC0 | ((cp >> 6) & 0x1F));
        outBuf[1] = static_cast<char>(0x80 | (cp & 0x3F));
        outBuf[2] = '\0';
        return 2;
    } else if (cp <= 0xFFFF) {
        outBuf[0] = static_cast<char>(0xE0 | ((cp >> 12) & 0x0F));
        outBuf[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        outBuf[2] = static_cast<char>(0x80 | (cp & 0x3F));
        outBuf[3] = '\0';
        return 3;
    } else if (cp <= 0x10FFFF) {
        outBuf[0] = static_cast<char>(0xF0 | ((cp >> 18) & 0x07));
        outBuf[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        outBuf[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        outBuf[3] = static_cast<char>(0x80 | (cp & 0x3F));
        outBuf[4] = '\0';
        return 4;
    }
    outBuf[0] = '\0';
    return 0;
}

uint16_t FontManager::alphaBlend565(uint8_t alpha, uint16_t fg, uint16_t bg) {
    if (alpha >= 250) return fg;
    if (alpha <= 5) return bg;

    const uint16_t fgR = (fg >> 11) & 0x1F;
    const uint16_t fgG = (fg >> 5) & 0x3F;
    const uint16_t fgB = fg & 0x1F;

    const uint16_t bgR = (bg >> 11) & 0x1F;
    const uint16_t bgG = (bg >> 5) & 0x3F;
    const uint16_t bgB = bg & 0x1F;

    const uint16_t inv = 255 - alpha;
    const uint16_t r   = (fgR * alpha + bgR * inv + 127) / 255;
    const uint16_t g   = (fgG * alpha + bgG * inv + 127) / 255;
    const uint16_t b   = (fgB * alpha + bgB * inv + 127) / 255;

    return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

const FontManager::CachedGlyph* FontManager::lookupOrRasterizeGlyph(uint32_t codepoint, uint16_t pixelSize) {
    if (!_ttfLoaded || !_ftFace) {
        return nullptr;
    }

    ++_glyphStats.lookups;
    const uint64_t key = (static_cast<uint64_t>(codepoint) << 16) | static_cast<uint64_t>(pixelSize);
    auto it = _lruMap.find(key);
    if (it != _lruMap.end()) {
        _lruList.splice(_lruList.begin(), _lruList, it->second);
        return &(*it->second);
    }

    // If SD font stream already tripped its I/O circuit-breaker, fail fast (0ms) so fallback renders smoothly!
    if (g_fontSdIoFailed && !_fontMemBuf) {
        return nullptr;
    }

    // The card is unavailable (between releaseSdHandle() and the reload): cached glyphs only.
    if (_sdSuspended) {
        return nullptr;
    }

    // Account the rasterization time of this cache miss on every exit path below.
    struct MissTimer {
        GlyphStats&    stats;
        const uint32_t startUs;
        explicit MissTimer(GlyphStats& s) : stats(s), startUs(micros()) { ++stats.misses; }
        ~MissTimer() { stats.missUs += micros() - startUs; }
    } missTimer(_glyphStats);

    if (_ftActivePixelSize != pixelSize) {
        FT_Set_Pixel_Sizes(_ftFace, 0, pixelSize);
        _ftActivePixelSize = pixelSize;
    }

    CachedGlyph entry;
    entry.key = key;

    const FT_UInt gid = FT_Get_Char_Index(_ftFace, static_cast<FT_ULong>(codepoint));
    if (gid == 0) {
        entry.missing = true;
    } else {
        // Load unhinted outline (faster + uniform CJK strokes), apply calibrated E-Ink embolden, then render
        FT_Error err = FT_Load_Glyph(_ftFace, gid, FT_LOAD_NO_HINTING);
        if (err == 0 && _emboldenPer32Px > 0 && _ftFace->glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
            const FT_Pos strength = static_cast<FT_Pos>(
                (static_cast<int32_t>(pixelSize) * _emboldenPer32Px) / 32);
            FT_Outline_Embolden(&_ftFace->glyph->outline, strength);
        }
        if (err == 0) {
            err = FT_Render_Glyph(_ftFace->glyph, FT_RENDER_MODE_NORMAL);
        }
        if (err != 0) {
            if (g_fontSdIoFailed) {
                return nullptr;
            }
            // Genuine glyph parse failure (not SD I/O error): cache as missing to avoid repeated retries
            entry.missing = true;
        } else {
            const FT_GlyphSlot slot = _ftFace->glyph;
            const FT_Bitmap& bm     = slot->bitmap;

            entry.bitmapLeft = static_cast<int16_t>(slot->bitmap_left);
            entry.bitmapTop  = static_cast<int16_t>(slot->bitmap_top);
            entry.width      = static_cast<uint16_t>(bm.width);
            entry.rows       = static_cast<uint16_t>(bm.rows);
            entry.ascender   = static_cast<int16_t>(_ftFace->size->metrics.ascender >> 6);

            if (bm.width > 0 && bm.rows > 0 && bm.buffer != nullptr) {
                const size_t bytes = static_cast<size_t>(bm.width) * static_cast<size_t>(bm.rows);
                uint8_t* copyBuf   = static_cast<uint8_t*>(allocPsram(bytes));
                if (copyBuf) {
                    for (uint32_t r = 0; r < bm.rows; ++r) {
                        std::memcpy(copyBuf + r * bm.width,
                                    bm.buffer + r * static_cast<uint32_t>(std::abs(bm.pitch)),
                                    bm.width);
                    }
                    entry.pixels     = copyBuf;
                    entry.pixelBytes = bytes;
                } else {
                    entry.missing = true;
                }
            } else {
                if (codepoint != ' ' && codepoint != 0x3000) {
                    entry.missing = true;
                }
            }
        }
    }

    const size_t entryFootprint = sizeof(CachedGlyph) + entry.pixelBytes + 64;
    while (!_lruList.empty() && (_cacheUsedBytes + entryFootprint > _cacheMaxBytes)) {
        auto& tail = _lruList.back();
        _lruMap.erase(tail.key);
        _cacheUsedBytes -= (sizeof(CachedGlyph) + tail.pixelBytes + 64);
        if (tail.pixels) {
            free(tail.pixels);
        }
        _lruList.pop_back();
    }

    _lruList.push_front(entry);
    _lruMap[key] = _lruList.begin();
    _cacheUsedBytes += entryFootprint;
    return &_lruList.front();
}

void FontManager::blitCachedGlyph(const CachedGlyph& g,
                                  int32_t cellX,
                                  int32_t cellY,
                                  uint16_t cellSize,
                                  uint16_t fgColor,
                                  uint16_t bgColor,
                                  GlyphAlignMode alignMode) {
    if (!_canvas || !g.pixels || g.width == 0 || g.rows == 0) {
        return;
    }

    int32_t dstX = cellX;
    int32_t dstY = cellY;

    if (alignMode == GlyphAlignMode::CenterPunct) {
        dstX = cellX + (static_cast<int32_t>(cellSize) - static_cast<int32_t>(g.width)) / 2;
        dstY = cellY + (static_cast<int32_t>(cellSize) - static_cast<int32_t>(g.rows)) / 2;
    } else {
        dstX = cellX + (static_cast<int32_t>(cellSize) - static_cast<int32_t>(g.width)) / 2;
        const int32_t baselineY = cellY + ((g.ascender > 0) ? g.ascender : static_cast<int32_t>(cellSize * 85 / 100));
        dstY = baselineY - g.bitmapTop;

        if (dstY < cellY - 4) dstY = cellY - 4;
        if (dstY + g.rows > cellY + static_cast<int32_t>(cellSize) + 4) {
            dstY = cellY + (static_cast<int32_t>(cellSize) - static_cast<int32_t>(g.rows)) / 2;
        }
    }

    // Fast direct-memory blit path for native grayscale_8bit canvas (~15x faster than drawPixel!)
    if (_canvas->getColorDepth() == lgfx::color_depth_t::grayscale_8bit &&
        fgColor == TFT_BLACK && bgColor == TFT_WHITE) {
        uint8_t* fb       = static_cast<uint8_t*>(_canvas->getBuffer());
        const int32_t fbW = _canvas->width();
        const int32_t fbH = _canvas->height();
        if (fb) {
            for (uint16_t row = 0; row < g.rows; ++row) {
                const int32_t py = dstY + row;
                if (py < 0 || py >= fbH) continue;
                const uint8_t* srcRow = g.pixels + static_cast<size_t>(row) * g.width;
                uint8_t* dstRow       = fb + static_cast<size_t>(py) * fbW;
                for (uint16_t col = 0; col < g.width; ++col) {
                    const uint8_t alpha = srcRow[col];
                    if (alpha >= 64) {
                        const int32_t px = dstX + col;
                        if (px >= 0 && px < fbW) {
                            // High-contrast E-Ink ink curve:
                            // - alpha >= 112 -> solid pitch-black (0x00), eliminating Bayer dithering holes in epd_fastest!
                            // - alpha 64..111 -> dark edge anti-aliasing for smooth curves in epd_quality
                            const uint8_t gray = (alpha >= 112)
                                                     ? 0u
                                                     : static_cast<uint8_t>((112u - alpha) * 4u);
                            if (gray < dstRow[px]) {
                                dstRow[px] = gray;
                            }
                        }
                    }
                }
            }
            return;
        }
    }

    // Generic fallback path for non-grayscale8 canvases
    _canvas->startWrite();
    for (uint16_t row = 0; row < g.rows; ++row) {
        const uint8_t* srcRow = g.pixels + static_cast<size_t>(row) * g.width;
        const int32_t py      = dstY + row;
        for (uint16_t col = 0; col < g.width; ++col) {
            const uint8_t alpha = srcRow[col];
            if (alpha > 12) {
                _canvas->drawPixel(dstX + col, py, alphaBlend565(alpha, fgColor, bgColor));
            }
        }
    }
    _canvas->endWrite();
}

void FontManager::drawVerticalDash(int32_t cellX, int32_t cellY, uint16_t cellSize, uint16_t fgColor) {
    if (!_canvas) {
        return;
    }
    const int32_t strokeW = std::max<int32_t>(2, cellSize / 14);
    const int32_t cx      = cellX + (cellSize - strokeW) / 2;
    _canvas->fillRect(cx, cellY - 2, strokeW, cellSize + 4, fgColor);
}

void FontManager::drawVerticalEllipsis(int32_t cellX, int32_t cellY, uint16_t cellSize, uint16_t fgColor) {
    if (!_canvas) {
        return;
    }
    const int32_t cx = cellX + cellSize / 2;
    const int32_t r  = std::max<int32_t>(2, cellSize / 14);
    const int32_t y1 = cellY + (cellSize * 22) / 100;
    const int32_t y2 = cellY + (cellSize * 50) / 100;
    const int32_t y3 = cellY + (cellSize * 78) / 100;
    _canvas->fillCircle(cx, y1, r, fgColor);
    _canvas->fillCircle(cx, y2, r, fgColor);
    _canvas->fillCircle(cx, y3, r, fgColor);
}

void FontManager::drawFallbackGlyph(uint32_t codepoint,
                                    int32_t cellX,
                                    int32_t cellY,
                                    uint16_t cellSize,
                                    uint16_t fgColor,
                                    uint16_t bgColor,
                                    GlyphAlignMode alignMode) {
    if (!_canvas) {
        return;
    }

    if (alignMode == GlyphAlignMode::CenterPunct) {
        const int32_t cx = cellX + cellSize / 2;
        const int32_t cy = cellY + cellSize / 2;
        if (codepoint == 0x3002) {
            const int32_t outerR = std::max<int32_t>(3, cellSize / 6);
            _canvas->drawCircle(cx, cy, outerR, fgColor);
            if (outerR >= 4) {
                _canvas->drawCircle(cx, cy, outerR - 1, fgColor);
            }
            return;
        }

        char utf8[5];
        encodeUtf8(codepoint, utf8);
        const float scale = static_cast<float>(cellSize) / static_cast<float>(kFallbackFontSize);
        _canvas->setFont(&fonts::efontTW_24);
        _canvas->setTextSize(scale, scale);
        _canvas->setTextColor(fgColor, bgColor);
        _canvas->setTextDatum(top_left);

        int32_t dx = 0;
        int32_t dy = 0;
        if (codepoint == 0xFF0C || codepoint == 0x3001) {
            dx = static_cast<int32_t>(cellSize * 0.22f);
            dy = -static_cast<int32_t>(cellSize * 0.22f);
        } else if (codepoint == 0xFF1A || codepoint == 0xFF1B) {
            dx = static_cast<int32_t>(cellSize * 0.14f);
            dy = -static_cast<int32_t>(cellSize * 0.10f);
        }
        _canvas->drawString(utf8, cellX + dx, cellY + dy);
        return;
    }

    char utf8[5];
    if (encodeUtf8(codepoint, utf8) == 0) {
        return;
    }

    const float scale = static_cast<float>(cellSize) / static_cast<float>(kFallbackFontSize);
    _canvas->setFont(&fonts::efontTW_24);
    _canvas->setTextSize(scale, scale);
    _canvas->setTextColor(fgColor, bgColor);
    _canvas->setTextDatum(top_center);
    _canvas->drawString(utf8, cellX + cellSize / 2, cellY);
}

void FontManager::drawGlyphInCell(uint32_t codepoint,
                                  int32_t cellX,
                                  int32_t cellY,
                                  uint16_t cellSize,
                                  uint16_t fgColor,
                                  uint16_t bgColor,
                                  GlyphAlignMode alignMode) {
    if (!_canvas || codepoint == 0 || codepoint == ' ' || codepoint == 0x3000) {
        return;
    }

    if (alignMode == GlyphAlignMode::VerticalDash) {
        drawVerticalDash(cellX, cellY, cellSize, fgColor);
        return;
    }
    if (alignMode == GlyphAlignMode::VerticalEllipsis) {
        drawVerticalEllipsis(cellX, cellY, cellSize, fgColor);
        return;
    }

    if (_ttfLoaded) {
        const CachedGlyph* g = lookupOrRasterizeGlyph(codepoint, cellSize);
        if (g && !g->missing && g->pixels) {
            blitCachedGlyph(*g, cellX, cellY, cellSize, fgColor, bgColor, alignMode);
            return;
        }
    }

    drawFallbackGlyph(codepoint, cellX, cellY, cellSize, fgColor, bgColor, alignMode);
}

void FontManager::drawUiText(const char* utf8Text,
                             int32_t x,
                             int32_t y,
                             uint16_t fontSize,
                             uint16_t fgColor,
                             uint16_t bgColor,
                             bool alignRight,
                             bool alignCenter,
                             bool preferFastUiFont) {
    (void)preferFastUiFont;
    if (!_canvas || !utf8Text || utf8Text[0] == '\0') {
        return;
    }

    if (fontSize >= 20) {
        _canvas->setFont(&fonts::efontTW_24);
        const float scale = (fontSize > 26) ? (static_cast<float>(fontSize) / 24.0f) : 1.0f;
        _canvas->setTextSize(scale, scale);
    } else {
        _canvas->setFont(&fonts::efontTW_16);
        const float scale = (fontSize > 17) ? (static_cast<float>(fontSize) / 16.0f) : 1.0f;
        _canvas->setTextSize(scale, scale);
    }

    _canvas->setTextColor(fgColor, bgColor);
    if (alignCenter) {
        _canvas->setTextDatum(top_center);
    } else if (alignRight) {
        _canvas->setTextDatum(top_right);
    } else {
        _canvas->setTextDatum(top_left);
    }
    _canvas->drawString(utf8Text, x, y);
}

} // namespace vbook
