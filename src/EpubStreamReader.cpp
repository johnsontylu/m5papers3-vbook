#include "EpubStreamReader.h"
#include "tinyxml2.h"
#include <lgfx/utility/lgfx_miniz.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

namespace vbook {

namespace {

const char kBuiltInDemoChapter1[] =
    "【卷一・墨水與山海】\n"
    "這是一段專為「M5Stack PaperS3」電子墨水閱讀器設計的台灣繁體中文直排示範文本。當螢幕上沒有插入記憶卡（MicroSD），或者書庫目錄中尚未放入任何電子書時，系統便會自動載入這份示範章節，讓你在開機的第一刻，就能親身驗證台灣直排排版引擎的每一個細節。\n"
    "你是否曾注意過，台灣出版的實體紙本書與橫排網頁之間，藏著截然不同的視覺韻律？在直排書卷裡，視線從右上角起筆，順著行氣由上而下流動，行末則從右向左展開——那是一種流傳數百年的閱讀節奏。\n"
    "「咦，你看這個句號！」朋友湊近書頁，指著行間細細端詳，「它不是縮在字格左下角，而是穩穩地落在正中央耶！還有頓號、逗號跟冒號，全部都對齊在中軸線上。」\n"
    "『沒錯，』我微笑著把閱讀器轉了個角度，『根據台灣教育部頒布的《重訂標點符號手冊》，直排書寫時，句號、逗號、頓號都必須居中排列；而括號（）、單引號「」、雙引號『』、方頭括號【】以及書名號《》，全都得自動替換為直排專用的字形。』\n"
    "除了標點置換之外，真正考驗排版引擎功力的，其實是「避頭點」與「避尾點」——也就是印刷界常說的禁則處理（Kinsoku Shori）。試想一下，如果每一行的第一個字突然冒出一個孤零零的逗號「，」、句號「。」或下引號「」」，讀起來該有多麼刺眼？同樣地，如果開引號「「」或左括號「（」卡在行尾最後一格，卻把後頭的文字甩到下一行，整頁的呼吸感便會瞬間斷裂。\n"
    "因此，在這套《Project V-Book》引擎裡，遇到行尾將溢出的結尾標點，系統會優先啟動微幅懸掛擠壓，或以「推字法」將前一字帶往下一行；而遇到即將孤懸行尾的起首引號，則乾脆俐落地提前換行。一切都在毫秒之間於 ESP32-S3 的 8MB PSRAM 畫布上完成。\n"
    "傍晚時分，窗外海風漸起，遠方漁火點點……海面彷彿一張攤開的宣紙，把暮色一筆一筆暈染開來。我輕輕點擊螢幕左三分之一處——翻向下一頁——電子墨水瞬間以無閃爍快刷更新文字；而每翻過十六頁，系統又會貼心地執行一次全局刷新，把殘影拂拭得乾乾淨淨。\n";

const char kBuiltInDemoChapter2[] =
    "【卷二・排版檢核與操作導覽】\n"
    "歡迎翻閱第二章！本版本專為直握（540×960）口袋書手感最佳化，並內建三段式觸控、中央懸浮設定面板、章節目錄（TOC）、多書書架、Wi-Fi 區網傳書與兩段式省電休眠功能。\n"
    "一、閱讀手勢說明：點擊螢幕左側三分之一前往下一頁，點擊右側三分之一回到上一頁；點擊螢幕正中央即可喚出懸浮設定面板，即時調整字體大小（24 至 40px）、行距鬆緊、切換記憶卡中的 TTF 字型、設定自動休眠、開啟章節目錄或返回書架。\n"
    "二、標點居中測試：春眠不覺曉，處處聞啼鳥。夜來風雨聲，花落知多少？風、花、雪、月；琴、棋、書、畫：皆入書卷！\n"
    "三、巢狀引號測試：「老師說：『讀書要像品茶一樣——急不得、躁不得，細細品味字裡行間的留白……』我至今仍牢記在心。」\n"
    "四、字型與補字說明：支援將 TrueType（.ttf）繁體字型放入 /fonts/，搭配 2.5MB PSRAM LRU 點陣快取與單字級自動補字機制，遇到缺字絕不留白。願每一頁文字，都為你帶來沉靜而愉悅的閱讀時光！\n";

uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

bool endsWithIgnoreCase(const std::string& str, const char* suffix) {
    const size_t sLen = std::strlen(suffix);
    if (str.size() < sLen) {
        return false;
    }
    const size_t offset = str.size() - sLen;
    for (size_t i = 0; i < sLen; ++i) {
        if (std::tolower(static_cast<unsigned char>(str[offset + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

void* allocPsramOrHeap(size_t size) {
    void* ptr = ps_malloc(size);
    if (!ptr) {
        ptr = malloc(size);
    }
    return ptr;
}

// Safely reads from SD into ANY destination buffer (including PSRAM) via a 512B internal SRAM bounce buffer.
// Aligns to 512B sector boundaries and reads <=512B per call so sd_diskio ONLY uses CMD17 (single-block)
// and NEVER triggers CMD18 multi-block lockups on sensitive MicroSD cards!
size_t sdReadSafe(File& file, uint8_t* dst, size_t len) {
    if (!dst || len == 0) {
        return 0;
    }
    static constexpr size_t kSector = 512;
    uint8_t* sramBuf = static_cast<uint8_t*>(
        heap_caps_malloc(kSector, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!sramBuf) {
        return 0; // Never pass a possibly external destination to the SD driver.
    }

    size_t total = 0;
    while (total < len) {
        const size_t posInSector = static_cast<size_t>(file.position()) & (kSector - 1);
        const size_t maxAligned  = kSector - posInSector;
        const size_t want        = std::min<size_t>(maxAligned, len - total);
        const size_t got         = file.read(sramBuf, want);
        if (got == 0) {
            break;
        }
        std::memcpy(dst + total, sramBuf, got);
        total += got;
        if ((total & 0x3FFFu) == 0) {
            yield();
        }
    }

    free(sramBuf);
    return total;
}

std::string urlDecodeSimple(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            char hex[3] = {in[i + 1], in[i + 2], '\0'};
            char* endp  = nullptr;
            long val    = std::strtol(hex, &endp, 16);
            if (endp == hex + 2) {
                out.push_back(static_cast<char>(val));
                i += 2;
                continue;
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

std::string stripFragment(const std::string& path) {
    const size_t hash = path.find('#');
    return (hash != std::string::npos) ? path.substr(0, hash) : path;
}

std::string trimWhitespace(const char* raw) {
    if (!raw) {
        return "";
    }
    std::string s(raw);
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string extractBasenameNoExt(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    std::string fname  = (slash != std::string::npos) ? path.substr(slash + 1) : path;
    const size_t dot   = fname.find_last_of('.');
    return (dot != std::string::npos) ? fname.substr(0, dot) : fname;
}

// Namespace-agnostic XML local name matcher (matches "manifest" and "opf:manifest")
bool xmlLocalNameEquals(const char* fullName, const char* expectedLocal) {
    if (!fullName || !expectedLocal) {
        return false;
    }
    const char* colon = std::strchr(fullName, ':');
    const char* local = colon ? (colon + 1) : fullName;
    return (std::strcmp(local, expectedLocal) == 0);
}

tinyxml2::XMLElement* findChildByLocalName(tinyxml2::XMLElement* parent, const char* localName) {
    if (!parent) {
        return nullptr;
    }
    for (auto* child = parent->FirstChildElement(); child != nullptr; child = child->NextSiblingElement()) {
        if (xmlLocalNameEquals(child->Name(), localName)) {
            return child;
        }
    }
    return nullptr;
}

} // namespace

EpubStreamReader::EpubStreamReader()
    : _source(BookSource::BuiltInDemo),
      _sdMounted(false),
      _currentChapter(0),
      _chapterBuffer(nullptr),
      _chapterLength(0) {}

EpubStreamReader::~EpubStreamReader() {
    close();
}

bool EpubStreamReader::pathEqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = (a[i] == '\\') ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(a[i])));
        char cb = (b[i] == '\\') ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(b[i])));
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

std::vector<BookEntry> EpubStreamReader::scanBooks(bool sdMounted, const char* booksDir) {
    std::vector<BookEntry> list;

    auto scanOneDir = [&](const char* dirPath, int depth) {
        if (!sdMounted || !dirPath || !SD.exists(dirPath)) {
            return;
        }
        File dir = SD.open(dirPath);
        if (!dir || !dir.isDirectory()) {
            if (dir) dir.close();
            return;
        }
        File entry = dir.openNextFile();
        while (entry) {
            std::string name = entry.name();
            std::string fullPath;
            if (!name.empty() && name[0] == '/') {
                fullPath = name;
            } else if (std::strcmp(dirPath, "/") == 0) {
                fullPath = "/" + name;
            } else {
                fullPath = std::string(dirPath) + "/" + name;
            }

            const size_t sl = fullPath.find_last_of('/');
            const std::string base = (sl != std::string::npos) ? fullPath.substr(sl + 1) : fullPath;

            if (entry.isDirectory()) {
                // Recurse 1 level inside /books subfolders (skip hidden/system dirs)
                if (depth == 0 && !base.empty() && base[0] != '.' &&
                    base != "System Volume Information" && base != "fonts" &&
                    std::strcmp(dirPath, "/") != 0) {
                    std::string subPath = fullPath;
                    entry.close();
                    File subDir = SD.open(subPath.c_str());
                    if (subDir && subDir.isDirectory()) {
                        File subEntry = subDir.openNextFile();
                        while (subEntry) {
                            if (!subEntry.isDirectory()) {
                                std::string sn = subEntry.name();
                                std::string sf = (!sn.empty() && sn[0] == '/') ? sn : (subPath + "/" + sn);
                                const size_t ssl = sf.find_last_of('/');
                                const std::string sb = (ssl != std::string::npos) ? sf.substr(ssl + 1) : sf;
                                if (!sb.empty() && sb[0] != '.' && sb != "README.txt") {
                                    if (endsWithIgnoreCase(sf, ".epub") || endsWithIgnoreCase(sf, ".txt")) {
                                        BookEntry item;
                                        item.path          = sf;
                                        item.displayName   = extractBasenameNoExt(sf);
                                        item.fileSizeBytes = static_cast<uint32_t>(subEntry.size());
                                        item.source = endsWithIgnoreCase(sf, ".epub") ? BookSource::SdEpub : BookSource::SdTxt;
                                        list.push_back(std::move(item));
                                    }
                                }
                            }
                            subEntry.close();
                            subEntry = subDir.openNextFile();
                        }
                        subDir.close();
                    }
                    entry = dir.openNextFile();
                    continue;
                }
            } else {
                if (!base.empty() && base[0] != '.' && base != "README.txt") {
                    if (endsWithIgnoreCase(fullPath, ".epub") || endsWithIgnoreCase(fullPath, ".txt")) {
                        BookEntry item;
                        item.path          = fullPath;
                        item.displayName   = extractBasenameNoExt(fullPath);
                        item.fileSizeBytes = static_cast<uint32_t>(entry.size());
                        item.source = endsWithIgnoreCase(fullPath, ".epub") ? BookSource::SdEpub : BookSource::SdTxt;
                        list.push_back(std::move(item));
                    }
                }
            }
            entry.close();
            entry = dir.openNextFile();
        }
        dir.close();
    };

    if (sdMounted) {
        scanOneDir(booksDir ? booksDir : "/books", 0);
        // If /books has no files, also check SD root "/" as a convenience fallback
        if (list.empty()) {
            scanOneDir("/", 1);
        }
        Serial.printf("[EpubStreamReader] scanBooks(sd=%d): found %u SD book(s).\n",
                      sdMounted ? 1 : 0,
                      static_cast<unsigned>(list.size()));
        for (const auto& b : list) {
            Serial.printf("  - [%s] %s (%lu bytes)\n",
                          b.source == BookSource::SdEpub ? "EPUB" : "TXT",
                          b.path.c_str(),
                          static_cast<unsigned long>(b.fileSizeBytes));
        }
    }

    std::sort(list.begin(), list.end(), [](const BookEntry& a, const BookEntry& b) {
        if (a.source != b.source) {
            return static_cast<uint8_t>(a.source) > static_cast<uint8_t>(b.source);
        }
        return a.displayName < b.displayName;
    });

    BookEntry demo;
    demo.path          = kDemoBookPath;
    demo.displayName   = "墨水與山海（內建示範書）";
    demo.source        = BookSource::BuiltInDemo;
    demo.fileSizeBytes = static_cast<uint32_t>(std::strlen(kBuiltInDemoChapter1) + std::strlen(kBuiltInDemoChapter2));
    list.push_back(std::move(demo));

    return list;
}

std::vector<BookEntry> EpubStreamReader::scanDirectory(bool sdMounted, const std::string& dirPath) {
    std::vector<BookEntry> folders;
    std::vector<BookEntry> books;

    const std::string targetDir = dirPath.empty() ? "/books" : dirPath;
    const bool isRootBooks      = (targetDir == "/books");

    if (sdMounted && SD.exists(targetDir.c_str())) {
        File dir = SD.open(targetDir.c_str());
        if (dir && dir.isDirectory()) {
            File entry = dir.openNextFile();
            while (entry) {
                std::string name = entry.name();
                std::string fullPath;
                if (!name.empty() && name[0] == '/') {
                    fullPath = name;
                } else {
                    fullPath = targetDir + "/" + name;
                }

                const size_t sl        = fullPath.find_last_of('/');
                const std::string base = (sl != std::string::npos) ? fullPath.substr(sl + 1) : fullPath;

                if (!base.empty() && base[0] != '.' &&
                    base != "System Volume Information" && base != "README.txt") {
                    if (entry.isDirectory()) {
                        // Single-level collections only: show direct subfolders only when at /books root
                        if (isRootBooks && base != "fonts") {
                            BookEntry fItem;
                            fItem.path          = fullPath;
                            fItem.displayName   = base;
                            fItem.source        = BookSource::SdFolder;
                            fItem.fileSizeBytes = 0;
                            folders.push_back(std::move(fItem));
                        }
                    } else if (endsWithIgnoreCase(fullPath, ".epub") || endsWithIgnoreCase(fullPath, ".txt")) {
                        BookEntry bItem;
                        bItem.path          = fullPath;
                        bItem.displayName   = extractBasenameNoExt(fullPath);
                        bItem.fileSizeBytes = static_cast<uint32_t>(entry.size());
                        bItem.source        = endsWithIgnoreCase(fullPath, ".epub")
                                                  ? BookSource::SdEpub
                                                  : BookSource::SdTxt;
                        books.push_back(std::move(bItem));
                    }
                }
                entry.close();
                entry = dir.openNextFile();
            }
            dir.close();
        } else if (dir) {
            dir.close();
        }
    }

    std::sort(folders.begin(), folders.end(), [](const BookEntry& a, const BookEntry& b) {
        return a.displayName < b.displayName;
    });

    std::sort(books.begin(), books.end(), [](const BookEntry& a, const BookEntry& b) {
        if (a.source != b.source) {
            return static_cast<uint8_t>(a.source) > static_cast<uint8_t>(b.source);
        }
        return a.displayName < b.displayName;
    });

    std::vector<BookEntry> result;
    result.reserve(folders.size() + books.size() + (isRootBooks ? 1 : 0));
    for (auto& f : folders) {
        result.push_back(std::move(f));
    }
    for (auto& b : books) {
        result.push_back(std::move(b));
    }

    // Built-in demo book appears only at /books root tail (zero clutter inside collections)
    if (isRootBooks) {
        BookEntry demo;
        demo.path          = kDemoBookPath;
        demo.displayName   = "墨水與山海（內建示範書）";
        demo.source        = BookSource::BuiltInDemo;
        demo.fileSizeBytes = static_cast<uint32_t>(std::strlen(kBuiltInDemoChapter1) + std::strlen(kBuiltInDemoChapter2));
        result.push_back(std::move(demo));
    }

    Serial.printf("[EpubStreamReader] scanDirectory('%s', sd=%d): %u folder(s), %u book(s).\n",
                  targetDir.c_str(),
                  sdMounted ? 1 : 0,
                  static_cast<unsigned>(folders.size()),
                  static_cast<unsigned>(books.size()));
    return result;
}

void EpubStreamReader::freeChapterBuffer() {
    if (_chapterBuffer) {
        free(_chapterBuffer);
        _chapterBuffer = nullptr;
    }
    _chapterLength = 0;
}

bool EpubStreamReader::allocateChapterBuffer(size_t size) {
    freeChapterBuffer();
    _chapterBuffer = static_cast<char*>(allocPsramOrHeap(size + 1));
    if (!_chapterBuffer) {
        _lastError = "記憶體不足 (PSRAM)";
        return false;
    }
    _chapterBuffer[size] = '\0';
    _chapterLength       = size;
    return true;
}

void EpubStreamReader::close() {
    freeChapterBuffer();
    // Release capacity as well as strings before opening another large book.
    BookVector<ZipCentralDirEntry>().swap(_zipEntries);
    BookVector<ChapterInfo>().swap(_chapters);
    _bookPath.clear();
    _bookTitle.clear();
    _opfDir.clear();
    _currentChapter = 0;
}

bool EpubStreamReader::openBookPath(const std::string& path, bool sdMounted) {
    _sdMounted = sdMounted;
    _lastError.clear();

    if (path.empty() || path == kDemoBookPath) {
        openBuiltInDemo();
        return isOpen();
    }
    if (!sdMounted) {
        _lastError = "SD 卡未掛載";
        return false;
    }
    if (!SD.exists(path.c_str())) {
        _lastError = "找不到檔案";
        return false;
    }
    if (endsWithIgnoreCase(path, ".epub")) {
        return openEpubFile(path.c_str());
    }
    if (endsWithIgnoreCase(path, ".txt")) {
        return openTxtFile(path.c_str());
    }
    _lastError = "不支援的格式";
    return false;
}

bool EpubStreamReader::openAuto(bool sdMounted, const char* booksDir) {
    _sdMounted = sdMounted;
    const auto books = scanBooks(sdMounted, booksDir);
    for (const auto& b : books) {
        if (openBookPath(b.path, sdMounted)) {
            return true;
        }
    }
    openBuiltInDemo();
    return isOpen();
}

void EpubStreamReader::openBuiltInDemo() try {
    close();
    _lastError.clear();
    _source    = BookSource::BuiltInDemo;
    _bookPath  = kDemoBookPath;
    _bookTitle = "墨水與山海（示範書）";
    _chapters.push_back({"卷一・墨水與山海", "builtin://demo/ch1", 0, 0});
    _chapters.push_back({"卷二・排版檢核與操作導覽", "builtin://demo/ch2", 0, 0});
    if (!loadChapter(0)) close();
} catch (const std::bad_alloc&) {
    close();
    _lastError = "示範書索引記憶體不足";
}

bool EpubStreamReader::openTxtFile(const char* path) try {
    if (!path || !_sdMounted || !SD.exists(path)) {
        _lastError = "無法開啟 TXT";
        return false;
    }

    File f = SD.open(path, FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) f.close();
        _lastError = "TXT 讀取失敗";
        return false;
    }

    const uint32_t totalSize = static_cast<uint32_t>(f.size());
    if (totalSize == 0) {
        f.close();
        _lastError = "TXT 檔案為空";
        return false;
    }

    close();
    _source    = BookSource::SdTxt;
    _bookPath  = path;
    _bookTitle = extractBasenameNoExt(_bookPath);

    // Slice large TXT into ~32KB virtual chapters aligned on newline boundaries.
    // Prevents Watchdog timeout & keeps pagination instant even on multi-MB novels.
    uint32_t offset = 0;
    uint32_t idx    = 1;
    uint8_t  probeBuf[512];

    while (offset < totalSize) {
        uint32_t endOff = std::min<uint32_t>(totalSize, offset + kTxtChunkTargetBytes);
        if (endOff < totalSize) {
            const uint32_t probeLen = std::min<uint32_t>(sizeof(probeBuf), totalSize - endOff);
            f.seek(endOff);
            const size_t rd = f.read(probeBuf, probeLen);
            bool foundNl = false;
            for (size_t k = 0; k < rd; ++k) {
                if (probeBuf[k] == '\n') {
                    endOff += static_cast<uint32_t>(k + 1);
                    foundNl = true;
                    break;
                }
            }
            if (!foundNl) {
                // Avoid splitting a multi-byte UTF-8 sequence
                while (endOff < totalSize && (probeBuf[0] & 0xC0) == 0x80) {
                    ++endOff;
                    if (endOff < totalSize) {
                        f.seek(endOff);
                        f.read(probeBuf, 1);
                    }
                }
            }
        }

        ChapterInfo ch;
        ch.title        = "第 " + std::to_string(idx++) + " 節";
        ch.txtStartOff  = offset;
        ch.txtByteLen   = endOff - offset;
        _chapters.push_back(std::move(ch));
        offset = endOff;
        yield();
    }

    f.close();
    Serial.printf("[EpubStreamReader] Opened TXT '%s' (%lu bytes -> %u virtual chapters)\n",
                  _bookTitle.c_str(),
                  static_cast<unsigned long>(totalSize),
                  static_cast<unsigned>(_chapters.size()));
    return loadChapter(0);
} catch (const std::bad_alloc&) {
    close();
    _lastError = "TXT 索引記憶體不足";
    return false;
}

bool EpubStreamReader::openEpubFile(const char* path) try {
    if (!path || !_sdMounted || !SD.exists(path)) {
        _lastError = "無法開啟 EPUB";
        return false;
    }

    File f = SD.open(path, FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) f.close();
        _lastError = "EPUB 檔案無法開啟";
        return false;
    }

    close();
    _source   = BookSource::SdEpub;
    _bookPath = path;

    const bool zipOk = parseZipCentralDirectory(f);
    f.close();

    if (!zipOk) {
        _lastError = "EPUB ZIP 目錄解析失敗";
        Serial.printf("[EpubStreamReader] %s: %s\n", _lastError.c_str(), path);
        close();
        return false;
    }

    if (!parseEpubStructure() || _chapters.empty()) {
        if (_lastError.empty()) {
            _lastError = "EPUB 結構 (OPF/Spine) 無法解析";
        }
        Serial.printf("[EpubStreamReader] %s: %s\n", _lastError.c_str(), path);
        close();
        return false;
    }

    Serial.printf("[EpubStreamReader] Opened EPUB '%s' (%u chapters)\n",
                  _bookTitle.c_str(),
                  static_cast<unsigned>(_chapters.size()));

    if (!loadChapter(0)) {
        if (_lastError.empty()) {
            _lastError = "EPUB 首章解壓失敗";
        }
        close();
        return false;
    }
    return true;
} catch (const std::bad_alloc&) {
    close();
    _lastError = "EPUB 索引記憶體不足";
    return false;
}

const char* EpubStreamReader::getChapterTitle(size_t index) const {
    if (index >= _chapters.size()) {
        return "";
    }
    return _chapters[index].title.c_str();
}

bool EpubStreamReader::parseZipCentralDirectory(File& file) {
    _zipEntries.clear();
    const size_t fileSize = file.size();
    if (fileSize < 22) {
        return false;
    }

    // Fast path: 99.9% of EPUBs have EOCD within the last 1024 bytes (read directly into internal SRAM)
    int32_t  eocdPos    = -1;
    uint16_t entryCount = 0;
    uint32_t cdSize     = 0;
    uint32_t cdOffset   = 0;

    auto findEocdInTail = [&](size_t searchLen) -> bool {
        searchLen = std::min<size_t>(fileSize, searchLen);
        uint8_t* tailBuf = static_cast<uint8_t*>(allocPsramOrHeap(searchLen));
        if (!tailBuf) {
            return false;
        }
        file.seek(fileSize - searchLen);
        if (sdReadSafe(file, tailBuf, searchLen) != searchLen) {
            free(tailBuf);
            return false;
        }
        for (int32_t i = static_cast<int32_t>(searchLen) - 22; i >= 0; --i) {
            if (tailBuf[i] == 0x50 && tailBuf[i + 1] == 0x4B &&
                tailBuf[i + 2] == 0x05 && tailBuf[i + 3] == 0x06) {
                eocdPos    = i;
                entryCount = readLe16(tailBuf + i + 10);
                cdSize     = readLe32(tailBuf + i + 12);
                cdOffset   = readLe32(tailBuf + i + 16);
                free(tailBuf);
                return true;
            }
        }
        free(tailBuf);
        return false;
    };

    if (!findEocdInTail(1024)) {
        if (!findEocdInTail(65557)) {
            Serial.println("[EpubStreamReader] EOCD not found in ZIP tail.");
            return false;
        }
    }

    Serial.printf("[EpubStreamReader] ZIP EOCD: entries=%u, cdSize=%lu, cdOffset=%lu (fileSize=%u)\n",
                  static_cast<unsigned>(entryCount),
                  static_cast<unsigned long>(cdSize),
                  static_cast<unsigned long>(cdOffset),
                  static_cast<unsigned>(fileSize));

    if (cdOffset + cdSize > fileSize || cdSize == 0) {
        return false;
    }

    // Keep ownership across reserve()/string allocations, including index allocation failure.
    std::unique_ptr<uint8_t, decltype(&free)> directory(
        static_cast<uint8_t*>(allocPsramOrHeap(cdSize)), &free);
    uint8_t* cdBuf = directory.get();
    if (!cdBuf) {
        return false;
    }

    file.seek(cdOffset);
    if (sdReadSafe(file, cdBuf, cdSize) != cdSize) {
        return false;
    }

    _zipEntries.reserve(entryCount);
    size_t p = 0;
    while (p + 46 <= cdSize) {
        if (readLe32(cdBuf + p) != 0x02014B50u) {
            break;
        }
        ZipCentralDirEntry entry;
        entry.compressionMethod = readLe16(cdBuf + p + 10);
        entry.compressedSize    = readLe32(cdBuf + p + 20);
        entry.uncompressedSize  = readLe32(cdBuf + p + 24);
        const uint16_t nameLen  = readLe16(cdBuf + p + 28);
        const uint16_t extraLen = readLe16(cdBuf + p + 30);
        const uint16_t commLen  = readLe16(cdBuf + p + 32);
        entry.localHeaderOffset = readLe32(cdBuf + p + 42);

        if (p + 46 + nameLen > cdSize) {
            break;
        }
        entry.name.assign(reinterpret_cast<const char*>(cdBuf + p + 46), nameLen);
        // Normalize backslashes & strip any accidental leading slash
        for (char& c : entry.name) {
            if (c == '\\') c = '/';
        }
        if (!entry.name.empty() && entry.name[0] == '/') {
            entry.name.erase(entry.name.begin());
        }
        _zipEntries.push_back(std::move(entry));

        p += 46u + nameLen + extraLen + commLen;
    }

    directory.reset();
    yield();
    return !_zipEntries.empty();
}

bool EpubStreamReader::extractZipEntryToBuffer(const std::string& entryPath,
                                               uint8_t** outData,
                                               size_t* outSize) {
    if (!outData || !outSize) {
        return false;
    }
    *outData = nullptr;
    *outSize = 0;

    std::string_view cleanTarget(entryPath);
    if (!cleanTarget.empty() && cleanTarget[0] == '/') {
        cleanTarget.remove_prefix(1);
    }

    // Exact match first, then case-insensitive fallback
    const ZipCentralDirEntry* target = nullptr;
    for (const auto& e : _zipEntries) {
        if (e.name == cleanTarget) {
            target = &e;
            break;
        }
    }
    if (!target) {
        for (const auto& e : _zipEntries) {
            if (pathEqualsIgnoreCase(e.name, cleanTarget)) {
                target = &e;
                break;
            }
        }
    }
    if (!target) {
        return false;
    }

    if (target->uncompressedSize > 2UL * 1024UL * 1024UL) {
        _lastError = "單章超過 2MB 上限";
        return false;
    }

    File file = SD.open(_bookPath.c_str(), FILE_READ);
    if (!file) {
        _lastError = "SD 讀取中斷";
        return false;
    }

    uint8_t localHdr[30];
    file.seek(target->localHeaderOffset);
    if (sdReadSafe(file, localHdr, 30) != 30 || readLe32(localHdr) != 0x04034B50u) {
        file.close();
        return false;
    }

    const uint16_t localNameLen  = readLe16(localHdr + 26);
    const uint16_t localExtraLen = readLe16(localHdr + 28);
    const uint32_t dataOffset    = target->localHeaderOffset + 30u + localNameLen + localExtraLen;
    file.seek(dataOffset);

    uint8_t* uncompBuf = static_cast<uint8_t*>(allocPsramOrHeap(target->uncompressedSize + 1));
    if (!uncompBuf) {
        file.close();
        _lastError = "解壓記憶體不足";
        return false;
    }

    bool ok = false;
    if (target->compressionMethod == 0) {
        const size_t got = sdReadSafe(file, uncompBuf, target->uncompressedSize);
        ok               = (got == target->uncompressedSize);
        if (!ok) {
            Serial.printf("[EpubStreamReader] Stored entry '%s' short read: got=%u/%lu @0x%08lX\n",
                          entryPath.c_str(),
                          static_cast<unsigned>(got),
                          static_cast<unsigned long>(target->uncompressedSize),
                          static_cast<unsigned long>(dataOffset));
        }
    } else if (target->compressionMethod == 8) {
        uint8_t* compBuf = static_cast<uint8_t*>(allocPsramOrHeap(target->compressedSize));
        lgfx_tinfl_decompressor* decomp = static_cast<lgfx_tinfl_decompressor*>(
            allocPsramOrHeap(sizeof(lgfx_tinfl_decompressor)));
        if (compBuf && decomp) {
            const size_t got = sdReadSafe(file, compBuf, target->compressedSize);
            if (got == target->compressedSize) {
                lgfx_tinfl_init(decomp);
                size_t inBytes  = target->compressedSize;
                size_t outBytes = target->uncompressedSize;
                const lgfx_tinfl_status st = lgfx_tinfl_decompress(
                    decomp,
                    compBuf,
                    &inBytes,
                    uncompBuf,
                    uncompBuf,
                    &outBytes,
                    TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
                ok = (st == TINFL_STATUS_DONE);
                if (!ok) {
                    Serial.printf("[EpubStreamReader] Inflate failed for '%s': status=%d (in=%u/%lu, out=%u/%lu)\n",
                                  entryPath.c_str(),
                                  static_cast<int>(st),
                                  static_cast<unsigned>(inBytes),
                                  static_cast<unsigned long>(target->compressedSize),
                                  static_cast<unsigned>(outBytes),
                                  static_cast<unsigned long>(target->uncompressedSize));
                }
            } else {
                Serial.printf("[EpubStreamReader] Deflate entry '%s' short read: got=%u/%lu @0x%08lX\n",
                              entryPath.c_str(),
                              static_cast<unsigned>(got),
                              static_cast<unsigned long>(target->compressedSize),
                              static_cast<unsigned long>(dataOffset));
            }
        }
        if (decomp) free(decomp);
        if (compBuf) free(compBuf);
    }

    file.close();
    yield();

    if (!ok) {
        free(uncompBuf);
        return false;
    }

    uncompBuf[target->uncompressedSize] = '\0';
    *outData = uncompBuf;
    *outSize = target->uncompressedSize;
    return true;
}

std::string EpubStreamReader::normalizeZipPath(const std::string& baseDir, const std::string& relPath) {
    std::string decoded = urlDecodeSimple(relPath);
    for (char& c : decoded) {
        if (c == '\\') c = '/';
    }

    std::string combined = decoded;
    if (!baseDir.empty() && !decoded.empty() && decoded[0] != '/') {
        combined = baseDir + "/" + decoded;
    }

    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= combined.size()) {
        size_t slash = combined.find('/', start);
        if (slash == std::string::npos) {
            slash = combined.size();
        }
        std::string seg = combined.substr(start, slash - start);
        if (seg == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(std::move(seg));
        }
        start = slash + 1;
    }

    std::string normalized;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            normalized.push_back('/');
        }
        normalized += parts[i];
    }
    return normalized;
}

void EpubStreamReader::enrichChapterTitlesFromNcx(const std::string& ncxPath) {
    uint8_t* ncxData = nullptr;
    size_t   ncxSize = 0;
    if (!extractZipEntryToBuffer(ncxPath, &ncxData, &ncxSize)) {
        return;
    }

    const size_t slashPos  = ncxPath.find_last_of('/');
    const std::string nDir = (slashPos != std::string::npos) ? ncxPath.substr(0, slashPos) : "";

    // Compact sorted vector replaces unordered_map to save internal SRAM on 400+ chapter omnibuses
    using PathTitlePair = std::pair<BookString, BookString>;
    BookVector<PathTitlePair> hrefTitles;

    {
        tinyxml2::XMLDocument ncxDoc;
        const tinyxml2::XMLError err = ncxDoc.Parse(reinterpret_cast<const char*>(ncxData), ncxSize);
        free(ncxData);
        ncxData = nullptr;
        if (err != tinyxml2::XML_SUCCESS) {
            return;
        }

        struct Walker {
            const std::string& baseDir;
            BookVector<PathTitlePair>& out;
            void visit(tinyxml2::XMLElement* parent, int depth) {
                if (!parent || depth > 8) return;
                for (auto* np = parent->FirstChildElement(); np != nullptr; np = np->NextSiblingElement()) {
                    if (!xmlLocalNameEquals(np->Name(), "navPoint")) continue;
                    std::string label;
                    if (auto* nl = findChildByLocalName(np, "navLabel")) {
                        if (auto* t = findChildByLocalName(nl, "text")) {
                            label = trimWhitespace(t->GetText());
                        }
                    }
                    if (!label.empty()) {
                        if (auto* content = findChildByLocalName(np, "content")) {
                            if (const char* src = content->Attribute("src")) {
                                const std::string cleanSrc = stripFragment(src);
                                const std::string normPath = normalizeZipPath(baseDir, cleanSrc);
                                out.emplace_back(normPath, label);
                            }
                        }
                    }
                    visit(np, depth + 1);
                }
            }
        } walker{nDir, hrefTitles};

        if (auto* root = ncxDoc.RootElement()) {
            if (auto* navMap = findChildByLocalName(root, "navMap")) {
                walker.visit(navMap, 0);
            }
        }
    } // ncxDoc destroyed here before post-processing

    if (hrefTitles.empty()) {
        return;
    }

    // Stable sort keeps the first label when multiple navPoints point to the same file
    std::stable_sort(hrefTitles.begin(), hrefTitles.end(), [](const PathTitlePair& a, const PathTitlePair& b) {
        return a.first < b.first;
    });

    // Detect Simplified Chinese across title + NCX labels so short chapter titles convert cleanly in Auto mode
    std::string titleProbe = _bookTitle;
    for (const auto& kv : hrefTitles) {
        titleProbe.push_back(' ');
        titleProbe += kv.second;
        if (titleProbe.size() > 1024u) break;
    }
    if (ScToTcConverter::isLikelySimplifiedUtf8(titleProbe.data(), titleProbe.size())) {
        _bookIsSimplified = true;
    }
    const ScToTcMode effMode =
        (_scToTcMode == ScToTcMode::Auto && _bookIsSimplified) ? ScToTcMode::AlwaysOn : _scToTcMode;

    for (auto& ch : _chapters) {
        auto it = std::lower_bound(hrefTitles.begin(),
                                   hrefTitles.end(),
                                   ch.internalPath,
                                   [](const PathTitlePair& elem, const BookString& key) {
                                       return elem.first < key;
                                   });
        if (it != hrefTitles.end() && it->first == ch.internalPath && !it->second.empty()) {
            ch.title = ScToTcConverter::convertUtf8(it->second.data(), it->second.size(), effMode);
        }
    }
}

bool EpubStreamReader::parseEpubStructure() {
    std::string opfPath;

    // Phase 1: Parse META-INF/container.xml in its own scope so containerDoc frees immediately
    {
        uint8_t* containerData = nullptr;
        size_t   containerSize = 0;
        if (!extractZipEntryToBuffer("META-INF/container.xml", &containerData, &containerSize)) {
            _lastError = "缺少 META-INF/container.xml";
            return false;
        }

        tinyxml2::XMLDocument containerDoc;
        const tinyxml2::XMLError cErr = containerDoc.Parse(
            reinterpret_cast<const char*>(containerData), containerSize);
        free(containerData);

        if (cErr != tinyxml2::XML_SUCCESS) {
            _lastError = "container.xml 語法錯誤";
            return false;
        }

        auto* root = containerDoc.RootElement();
        if (root) {
            if (auto* rootfiles = findChildByLocalName(root, "rootfiles")) {
                if (auto* rf = findChildByLocalName(rootfiles, "rootfile")) {
                    if (const char* fp = rf->Attribute("full-path")) {
                        opfPath = urlDecodeSimple(fp);
                    }
                }
            }
        }
    }

    if (opfPath.empty()) {
        _lastError = "找不到 OPF 路徑";
        return false;
    }

    const size_t slashPos = opfPath.find_last_of('/');
    _opfDir = (slashPos != std::string::npos) ? opfPath.substr(0, slashPos) : "";

    std::string ncxPath;

    // Phase 2: Parse content.opf in its own scope so opfDoc + manifest are freed BEFORE loading NCX!
    {
        uint8_t* opfData = nullptr;
        size_t   opfSize = 0;
        if (!extractZipEntryToBuffer(opfPath, &opfData, &opfSize)) {
            _lastError = "找不到 content.opf";
            return false;
        }

        tinyxml2::XMLDocument opfDoc;
        const tinyxml2::XMLError oErr = opfDoc.Parse(
            reinterpret_cast<const char*>(opfData), opfSize);
        free(opfData);

        if (oErr != tinyxml2::XML_SUCCESS) {
            _lastError = "OPF 解析失敗";
            return false;
        }

        auto* pkg = opfDoc.RootElement();
        if (!pkg) {
            return false;
        }

        _bookIsSimplified = false;
        _bookTitle        = extractBasenameNoExt(_bookPath);
        if (auto* meta = findChildByLocalName(pkg, "metadata")) {
            for (auto* elem = meta->FirstChildElement(); elem != nullptr; elem = elem->NextSiblingElement()) {
                if (xmlLocalNameEquals(elem->Name(), "title")) {
                    const std::string t = trimWhitespace(elem->GetText());
                    if (!t.empty()) {
                        _bookTitle = t;
                        break;
                    }
                }
            }
        }
        if (ScToTcConverter::isLikelySimplifiedUtf8(_bookTitle.data(), _bookTitle.size())) {
            _bookIsSimplified = true;
        }

        using IdHrefPair = std::pair<BookString, BookString>;
        BookVector<IdHrefPair> manifest;
        if (auto* man = findChildByLocalName(pkg, "manifest")) {
            for (auto* item = man->FirstChildElement(); item != nullptr; item = item->NextSiblingElement()) {
                if (!xmlLocalNameEquals(item->Name(), "item")) continue;
                const char* id        = item->Attribute("id");
                const char* href      = item->Attribute("href");
                const char* mediaType = item->Attribute("media-type");
                if (id && href) {
                    const std::string norm = normalizeZipPath(_opfDir, href);
                    manifest.emplace_back(id, norm);
                    if (ncxPath.empty() && mediaType &&
                        std::strcmp(mediaType, "application/x-dtbncx+xml") == 0) {
                        ncxPath = norm;
                    }
                }
            }
        }

        std::sort(manifest.begin(), manifest.end(), [](const IdHrefPair& a, const IdHrefPair& b) {
            return a.first < b.first;
        });

        auto findManifest = [&](const char* key) -> const BookString* {
            auto it = std::lower_bound(manifest.begin(),
                                       manifest.end(),
                                       key,
                                       [](const IdHrefPair& elem, const char* k) {
                                           return elem.first < k;
                                       });
            if (it != manifest.end() && it->first == key) {
                return &it->second;
            }
            return nullptr;
        };

        _chapters.clear();
        if (auto* spine = findChildByLocalName(pkg, "spine")) {
            if (ncxPath.empty()) {
                if (const char* tocId = spine->Attribute("toc")) {
                    if (const BookString* p = findManifest(tocId)) {
                        ncxPath = *p;
                    }
                }
            }

            size_t idx = 1;
            for (auto* ref = spine->FirstChildElement(); ref != nullptr; ref = ref->NextSiblingElement()) {
                if (!xmlLocalNameEquals(ref->Name(), "itemref")) continue;
                const char* idref = ref->Attribute("idref");
                if (!idref) {
                    continue;
                }
                if (const BookString* href = findManifest(idref)) {
                    ChapterInfo ch;
                    ch.title        = "第 " + std::to_string(idx++) + " 章";
                    ch.internalPath = *href;
                    _chapters.push_back(std::move(ch));
                }
            }
        }
    } // opfDoc + manifest freed completely here!

    // Phase 3: Enrich chapter titles from toc.ncx with full SRAM headroom restored
    if (!ncxPath.empty() && !_chapters.empty()) {
        enrichChapterTitlesFromNcx(ncxPath);
    }

    const ScToTcMode titleMode =
        (_scToTcMode == ScToTcMode::Auto && _bookIsSimplified) ? ScToTcMode::AlwaysOn : _scToTcMode;
    _bookTitle = ScToTcConverter::convertUtf8(_bookTitle, titleMode);

    Serial.printf("[EpubStreamReader] Parsed '%s': entries=%u, chapters=%u, heapFree=%luKB, psramFree=%luKB\n",
                  _bookTitle.c_str(),
                  static_cast<unsigned>(_zipEntries.size()),
                  static_cast<unsigned>(_chapters.size()),
                  static_cast<unsigned long>(ESP.getFreeHeap() / 1024u),
                  static_cast<unsigned long>(ESP.getFreePsram() / 1024u));

    if (_chapters.empty()) {
        _lastError = "EPUB 無有效章節";
        return false;
    }
    return true;
}

void EpubStreamReader::appendDecodedEntity(const std::string& entity, std::string& out) {
    if (entity == "amp") {
        out.push_back('&');
    } else if (entity == "lt") {
        out.push_back('<');
    } else if (entity == "gt") {
        out.push_back('>');
    } else if (entity == "quot") {
        out.push_back('"');
    } else if (entity == "apos") {
        out.push_back('\'');
    } else if (entity == "nbsp") {
        out.push_back(' ');
    } else if (entity == "mdash") {
        out += "\xE2\x80\x94";
    } else if (entity == "hellip") {
        out += "\xE2\x80\xA6";
    } else if (!entity.empty() && entity[0] == '#') {
        uint32_t cp = 0;
        if (entity.size() > 1 && (entity[1] == 'x' || entity[1] == 'X')) {
            cp = static_cast<uint32_t>(std::strtoul(entity.c_str() + 2, nullptr, 16));
        } else {
            cp = static_cast<uint32_t>(std::strtoul(entity.c_str() + 1, nullptr, 10));
        }
        if (cp > 0 && cp <= 0x10FFFF) {
            if (cp <= 0x7F) {
                out.push_back(static_cast<char>(cp));
            } else if (cp <= 0x7FF) {
                out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp <= 0xFFFF) {
                out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
        }
    }
}

std::string EpubStreamReader::stripXhtmlToPlainUtf8(const char* xhtml, size_t len) {
    std::string out;
    out.reserve(len / 2);

    bool inTag      = false;
    bool inComment  = false;
    bool skipBlock  = false;
    bool tagSelfEnd = false;
    std::string tagName;
    std::string skipEndTag;

    for (size_t i = 0; i < len; ++i) {
        if ((i & 0x3FFFu) == 0) {
            yield();
        }
        const char c = xhtml[i];

        if (inComment) {
            if (c == '>' && i >= 2 && xhtml[i - 1] == '-' && xhtml[i - 2] == '-') {
                inComment = false;
            }
            continue;
        }

        if (!inTag) {
            if (c == '<') {
                if (i + 3 < len && xhtml[i + 1] == '!' && xhtml[i + 2] == '-' && xhtml[i + 3] == '-') {
                    inComment = true;
                    i += 3;
                    continue;
                }
                inTag      = true;
                tagSelfEnd = false;
                tagName.clear();
            } else if (!skipBlock) {
                if (c == '&') {
                    size_t semi = i + 1;
                    while (semi < len && semi < i + 12 && xhtml[semi] != ';' && xhtml[semi] != '<') {
                        ++semi;
                    }
                    if (semi < len && xhtml[semi] == ';') {
                        std::string ent(xhtml + i + 1, semi - (i + 1));
                        appendDecodedEntity(ent, out);
                        i = semi;
                    } else {
                        out.push_back('&');
                    }
                } else if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
                    // Collapse HTML pretty-print indentation & inter-tag whitespace;
                    // never emit leading spaces at start of file or start of a new paragraph!
                    if (!out.empty() && out.back() != '\n' && out.back() != ' ') {
                        out.push_back(' ');
                    }
                } else {
                    out.push_back(c);
                }
            }
        } else {
            if (c == '>') {
                inTag          = false;
                bool isClosing = false;
                size_t tStart  = 0;
                if (!tagName.empty() && tagName[0] == '/') {
                    isClosing = true;
                    tStart    = 1;
                }
                std::string cleanTag;
                for (size_t k = tStart; k < tagName.size(); ++k) {
                    const char tc = tagName[k];
                    if (tc == ' ' || tc == '\t' || tc == '\n' || tc == '\r' || tc == '/') {
                        break;
                    }
                    cleanTag.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(tc))));
                }

                // Only enter skipBlock when NOT already inside a skipped block (e.g. <title> inside <head>!)
                // and ignore self-closing tags (<title/>, <script src="..."/>, <svg/>).
                if (!skipBlock && !isClosing && !tagSelfEnd &&
                    (cleanTag == "head" || cleanTag == "style" || cleanTag == "script" ||
                     cleanTag == "title" || cleanTag == "svg")) {
                    skipBlock  = true;
                    skipEndTag = cleanTag;
                } else if (isClosing && skipBlock && cleanTag == skipEndTag) {
                    skipBlock = false;
                    skipEndTag.clear();
                } else if (!skipBlock) {
                    const bool isBlockBreak =
                        (cleanTag == "br") ||
                        (isClosing && (cleanTag == "p" || cleanTag == "div" || cleanTag == "li" ||
                                       cleanTag == "h1" || cleanTag == "h2" || cleanTag == "h3" ||
                                       cleanTag == "h4" || cleanTag == "h5" || cleanTag == "h6" ||
                                       cleanTag == "blockquote" || cleanTag == "tr"));
                    if (isBlockBreak) {
                        while (!out.empty() && out.back() == ' ') {
                            out.pop_back();
                        }
                        if (!out.empty() && out.back() != '\n') {
                            out.push_back('\n');
                        }
                    }
                }
            } else {
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                    tagSelfEnd = (c == '/');
                }
                if (tagName.size() < 48) {
                    tagName.push_back(c);
                }
            }
        }
    }

    // Trim trailing spaces and blank lines
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n' || out.back() == '\r' || out.back() == '\t')) {
        out.pop_back();
    }
    return out;
}

bool EpubStreamReader::loadChapter(size_t chapterIndex) {
    if (chapterIndex >= _chapters.size()) {
        return false;
    }

    if (_source == BookSource::BuiltInDemo) {
        const char* src     = (chapterIndex == 0) ? kBuiltInDemoChapter1 : kBuiltInDemoChapter2;
        const size_t srcLen = std::strlen(src);
        if (!allocateChapterBuffer(srcLen)) {
            return false;
        }
        std::memcpy(_chapterBuffer, src, srcLen);
        _currentChapter = chapterIndex;
        return true;
    }

    if (_source == BookSource::SdTxt) {
        File f = SD.open(_bookPath.c_str(), FILE_READ);
        if (!f) {
            _lastError = "SD 讀取 TXT 失敗";
            return false;
        }
        const ChapterInfo& ch = _chapters[chapterIndex];
        char* rawBuf          = static_cast<char*>(allocPsramOrHeap(ch.txtByteLen + 1));
        if (!rawBuf) {
            f.close();
            return false;
        }
        f.seek(ch.txtStartOff);
        const size_t readBytes = sdReadSafe(f, reinterpret_cast<uint8_t*>(rawBuf), ch.txtByteLen);
        f.close();
        if (readBytes != ch.txtByteLen) {
            free(rawBuf);
            _lastError = "TXT 章節讀取不完整";
            return false;
        }
        rawBuf[readBytes] = '\0';

        const ScToTcMode effMode =
            (_scToTcMode == ScToTcMode::Auto && _bookIsSimplified) ? ScToTcMode::AlwaysOn : _scToTcMode;
        if (ScToTcConverter::shouldConvert(rawBuf, readBytes, effMode)) {
            _bookIsSimplified     = true;
            std::string converted = ScToTcConverter::convertUtf8(rawBuf, readBytes, ScToTcMode::AlwaysOn);
            free(rawBuf);
            if (!allocateChapterBuffer(converted.size())) {
                return false;
            }
            std::memcpy(_chapterBuffer, converted.data(), converted.size());
        } else {
            freeChapterBuffer();
            _chapterBuffer = rawBuf;
            _chapterLength = readBytes;
        }
        _currentChapter = chapterIndex;
        return true;
    }

    if (_source == BookSource::SdEpub) {
        uint8_t* rawXhtml = nullptr;
        size_t   rawSize  = 0;
        if (!extractZipEntryToBuffer(_chapters[chapterIndex].internalPath.c_str(), &rawXhtml, &rawSize)) {
            if (_lastError.empty()) {
                _lastError = "章節 XHTML 解壓失敗";
            }
            return false;
        }

        std::string plainText = stripXhtmlToPlainUtf8(reinterpret_cast<const char*>(rawXhtml), rawSize);
        free(rawXhtml);

        if (plainText.empty()) {
            // Preserve non-empty placeholder for cover/image-only XHTML pages
            plainText = "（本頁為封面或插圖頁，請點擊左方翻至下一章）";
        } else {
            const ScToTcMode effMode =
                (_scToTcMode == ScToTcMode::Auto && _bookIsSimplified) ? ScToTcMode::AlwaysOn : _scToTcMode;
            if (ScToTcConverter::shouldConvert(plainText.data(), plainText.size(), effMode)) {
                _bookIsSimplified = true;
                plainText         = ScToTcConverter::convertUtf8(plainText, ScToTcMode::AlwaysOn);
            }
        }

        if (!allocateChapterBuffer(plainText.size())) {
            return false;
        }
        std::memcpy(_chapterBuffer, plainText.data(), plainText.size());
        _currentChapter = chapterIndex;
        return true;
    }

    return false;
}

bool EpubStreamReader::nextChapter() {
    if (_currentChapter + 1 >= _chapters.size()) {
        return false;
    }
    return loadChapter(_currentChapter + 1);
}

bool EpubStreamReader::prevChapter() {
    if (_currentChapter == 0) {
        return false;
    }
    return loadChapter(_currentChapter - 1);
}

uint32_t EpubStreamReader::fnv1a32(const char* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint8_t>(data[i]);
        h *= 16777619u;
    }
    return h;
}

std::string EpubStreamReader::buildCachePath(size_t chapterIndex) const {
    const uint32_t bookHash = fnv1a32(_bookPath.data(), _bookPath.size());
    char buf[64];
    std::snprintf(buf,
                  sizeof(buf),
                  "/.cache/%08lX_ch%04u.idx",
                  static_cast<unsigned long>(bookHash),
                  static_cast<unsigned>(chapterIndex));
    return std::string(buf);
}

bool EpubStreamReader::loadPageIndexCache(uint32_t layoutHash,
                                          size_t chapterIndex,
                                          std::vector<uint32_t>& outOffsets) const {
    if (!_sdMounted || _source == BookSource::BuiltInDemo) {
        return false;
    }

    const std::string cachePath = buildCachePath(chapterIndex);
    if (!SD.exists(cachePath.c_str())) {
        return false;
    }

    File f = SD.open(cachePath.c_str(), FILE_READ);
    if (!f) {
        return false;
    }

    struct IndexHeader {
        uint32_t magic;
        uint16_t version;
        uint16_t reserved;
        uint32_t layoutHash;
        uint32_t pageCount;
    } hdr{};

    if (f.read(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr)) != sizeof(hdr) ||
        hdr.magic != kIndexMagic ||
        hdr.version != kIndexVersion ||
        hdr.layoutHash != layoutHash ||
        hdr.pageCount == 0 ||
        hdr.pageCount > 20000) {
        f.close();
        return false;
    }

    outOffsets.resize(hdr.pageCount);
    const size_t expectedBytes = hdr.pageCount * sizeof(uint32_t);
    const size_t readBytes =
        sdReadSafe(f, reinterpret_cast<uint8_t*>(outOffsets.data()), expectedBytes);
    f.close();

    if (readBytes != expectedBytes) {
        outOffsets.clear();
        return false;
    }
    return true;
}

bool EpubStreamReader::savePageIndexCache(uint32_t layoutHash,
                                          size_t chapterIndex,
                                          const std::vector<uint32_t>& offsets) const {
    if (!_sdMounted || _source == BookSource::BuiltInDemo || offsets.empty()) {
        return false;
    }

    const std::string cachePath = buildCachePath(chapterIndex);
    File f = SD.open(cachePath.c_str(), FILE_WRITE);
    if (!f) {
        return false;
    }
    // Enforce 512B single-sector CMD24 writes via internal SRAM bounce buffer
    f.setBufferSize(512);

    struct IndexHeader {
        uint32_t magic;
        uint16_t version;
        uint16_t reserved;
        uint32_t layoutHash;
        uint32_t pageCount;
    } hdr{kIndexMagic, kIndexVersion, 0, layoutHash, static_cast<uint32_t>(offsets.size())};

    uint8_t sramTmp[512];
    std::memcpy(sramTmp, &hdr, sizeof(hdr));
    if (f.write(sramTmp, sizeof(hdr)) != sizeof(hdr)) {
        f.close();
        return false;
    }

    const uint8_t* rawBytes = reinterpret_cast<const uint8_t*>(offsets.data());
    const size_t totalBytes = offsets.size() * sizeof(uint32_t);
    size_t off              = 0;
    while (off < totalBytes) {
        const size_t chunk = std::min<size_t>(sizeof(sramTmp), totalBytes - off);
        std::memcpy(sramTmp, rawBytes + off, chunk);
        if (f.write(sramTmp, chunk) != chunk) {
            f.close();
            return false;
        }
        off += chunk;
    }
    f.flush();
    f.close();
    return true;
}

} // namespace vbook
