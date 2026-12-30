#pragma once

#include "BookIndex.h"
#include "ScToTcConverter.h"

#include <Arduino.h>
#include <SD.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vbook {

enum class BookSource : uint8_t {
    BuiltInDemo = 0,
    SdTxt,
    SdEpub,
    SdFolder
};

struct BookEntry {
    std::string path;          // Full SD path or "builtin://demo"
    std::string displayName;   // Friendly title / filename
    BookSource  source        = BookSource::BuiltInDemo;
    uint32_t    fileSizeBytes = 0;
};

struct ChapterInfo {
    BookString title;
    BookString internalPath; // XHTML path inside EPUB (TXT chapters use byte offsets)
    uint32_t    txtStartOff = 0; // For large TXT virtual chapter slicing
    uint32_t    txtByteLen  = 0;
};

struct ZipCentralDirEntry {
    BookString  name;
    uint16_t    compressionMethod = 0; // 0 = Stored, 8 = Deflated
    uint32_t    compressedSize    = 0;
    uint32_t    uncompressedSize  = 0;
    uint32_t    localHeaderOffset = 0;
};

class EpubStreamReader {
public:
    static constexpr uint32_t    kIndexMagic          = 0x314B4256; // "VBK1"
    static constexpr uint16_t    kIndexVersion        = 1;
    static constexpr uint32_t    kTxtChunkTargetBytes = 32768;      // 32KB per virtual TXT chapter
    static constexpr const char* kDemoBookPath        = "builtin://demo";

    EpubStreamReader();
    ~EpubStreamReader();

    // Flat scan (/books + 1-level subfolders) for total book count & USB MSC change snapshot
    static std::vector<BookEntry> scanBooks(bool sdMounted, const char* booksDir = "/books");

    // Hierarchical single-level scan for Bookshelf collections:
    // - At "/books": lists direct 1-level subfolders first (SdFolder), then direct books, then BuiltInDemo.
    // - Inside "/books/<collection>": lists direct books only (no deeper subfolders, no BuiltInDemo).
    static std::vector<BookEntry> scanDirectory(bool sdMounted, const std::string& dirPath = "/books");

    bool openBookPath(const std::string& path, bool sdMounted);
    bool openAuto(bool sdMounted, const char* booksDir = "/books");

    bool openTxtFile(const char* path);
    bool openEpubFile(const char* path);
    void openBuiltInDemo();
    void close();

    void setScToTcMode(ScToTcMode mode) { _scToTcMode = mode; }
    ScToTcMode getScToTcMode() const { return _scToTcMode; }

    // Metadata & Chapter navigation
    bool        isOpen() const { return !_chapters.empty(); }
    BookSource  getSource() const { return _source; }
    const char* getBookTitle() const { return _bookTitle.c_str(); }
    const char* getBookPath() const { return _bookPath.c_str(); }
    const char* getLastError() const { return _lastError.c_str(); }
    size_t      getChapterCount() const { return _chapters.size(); }
    size_t      getCurrentChapterIndex() const { return _currentChapter; }
    const char* getChapterTitle(size_t index) const;
    const BookVector<ChapterInfo>& getChapters() const { return _chapters; }

    bool loadChapter(size_t chapterIndex);
    bool nextChapter();
    bool prevChapter();

    const char* getChapterText() const { return _chapterBuffer ? _chapterBuffer : ""; }
    size_t      getChapterTextLength() const { return _chapterLength; }

    bool loadPageIndexCache(uint32_t layoutHash,
                            size_t chapterIndex,
                            std::vector<uint32_t>& outOffsets) const;
    bool savePageIndexCache(uint32_t layoutHash,
                            size_t chapterIndex,
                            const std::vector<uint32_t>& offsets) const;

    static uint32_t fnv1a32(const char* data, size_t len);

private:
    void freeChapterBuffer();
    bool allocateChapterBuffer(size_t size);

    bool parseZipCentralDirectory(File& file);
    bool extractZipEntryToBuffer(const std::string& entryPath, uint8_t** outData, size_t* outSize);
    static std::string normalizeZipPath(const std::string& baseDir, const std::string& relPath);
    static bool pathEqualsIgnoreCase(std::string_view a, std::string_view b);

    bool parseEpubStructure();
    void enrichChapterTitlesFromNcx(const std::string& ncxPath);

    static std::string stripXhtmlToPlainUtf8(const char* xhtml, size_t len);
    static void appendDecodedEntity(const std::string& entity, std::string& out);

    std::string buildCachePath(size_t chapterIndex) const;

    BookSource                      _source;
    bool                            _sdMounted;
    ScToTcMode                      _scToTcMode = ScToTcMode::Auto;
    bool                            _bookIsSimplified = false;
    std::string                     _bookPath;
    std::string                     _bookTitle;
    std::string                     _opfDir;
    std::string                     _lastError;
    BookVector<ZipCentralDirEntry> _zipEntries;
    BookVector<ChapterInfo>        _chapters;
    size_t                          _currentChapter;

    char*                           _chapterBuffer;
    size_t                          _chapterLength;
};

} // namespace vbook
