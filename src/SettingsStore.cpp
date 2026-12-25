#include "SettingsStore.h"
#include "EpubStreamReader.h"
#include <Preferences.h>
#include <SD.h>
#include <cstdio>

namespace vbook {

namespace {

struct ProgressRecord {
    uint32_t magic;
    uint32_t chapterIndex;
    uint32_t byteOffset;
    uint32_t totalChapters;
};

// V2 appends the per-book text direction; V1 files stay readable (layoutMode=0).
struct ProgressRecordV2 {
    uint32_t magic;
    uint32_t chapterIndex;
    uint32_t byteOffset;
    uint32_t totalChapters;
    uint8_t  layoutMode; // TextDirection: 0=Vertical, 1=Horizontal
    uint8_t  reserved[3];
};

// V3 adds per-book font size / line spacing / font path (fixed-size, NUL-terminated).
struct ProgressRecordV3 {
    uint32_t magic;
    uint32_t chapterIndex;
    uint32_t byteOffset;
    uint32_t totalChapters;
    uint8_t  layoutMode;
    uint8_t  lineSpacingLevel; // 0xFF = unset
    uint16_t fontSize;         // 0 = unset
    char     fontPath[160];    // empty = unset
};

} // namespace

bool SettingsStore::loadSettings(ReaderSettings& outSettings) {
    Preferences prefs;
    if (!prefs.begin(kNvsNamespace, true)) {
        return false;
    }

    const uint8_t schema = prefs.getUChar("cfgVer", 1);

    const uint16_t savedSize = prefs.getUShort("fontSize", outSettings.fontSize);
    if (savedSize >= 20 && savedSize <= 48) {
        outSettings.fontSize = savedSize;
    }

    const uint8_t savedSpacing = prefs.getUChar("lineSpc", outSettings.lineSpacingLevel);
    outSettings.lineSpacingLevel = (savedSpacing <= 2) ? savedSpacing : 1;

    if (schema < kConfigSchema) {
        // Migrate old v1 default (Landscape) to Portrait handheld reading mode
        outSettings.orientation         = DisplayOrientation::Portrait;
        outSettings.fullRefreshInterval = HalPaperS3::kDefaultFullRefreshInterval;
    } else {
        const uint8_t savedOrient = prefs.getUChar("orient", static_cast<uint8_t>(DisplayOrientation::Portrait));
        outSettings.orientation   = (savedOrient == 0) ? DisplayOrientation::Landscape : DisplayOrientation::Portrait;

        const uint8_t savedRefresh = prefs.getUChar("fullRef", HalPaperS3::kDefaultFullRefreshInterval);
        outSettings.fullRefreshInterval = (savedRefresh >= 1 && savedRefresh <= 30)
                                              ? savedRefresh
                                              : HalPaperS3::kDefaultFullRefreshInterval;
    }

    const uint16_t savedSleep = prefs.getUShort("sleepMin", outSettings.sleepTimeoutMin);
    if (savedSleep == 0 || savedSleep == 5 || savedSleep == 10 || savedSleep == 30) {
        outSettings.sleepTimeoutMin = savedSleep;
    }

    const uint8_t savedSc2Tc = prefs.getUChar("sc2tc", static_cast<uint8_t>(ScToTcMode::Auto));
    outSettings.scToTcMode   = (savedSc2Tc <= 2) ? static_cast<ScToTcMode>(savedSc2Tc) : ScToTcMode::Auto;

    String fPath = prefs.getString("fontPath", outSettings.fontPath.c_str());
    if (fPath.length() > 0) {
        outSettings.fontPath = fPath.c_str();
    }

    String bPath = prefs.getString("lastBook", "");
    outSettings.lastBookPath = bPath.c_str();

    prefs.end();

    if (schema < kConfigSchema) {
        saveSettings(outSettings);
    }

    Serial.printf("[SettingsStore] Loaded NVS (v%u): size=%u, spacing=%u, orient=%u, sleep=%umin, font='%s', lastBook='%s'\n",
                  schema,
                  outSettings.fontSize,
                  outSettings.lineSpacingLevel,
                  static_cast<unsigned>(outSettings.orientation),
                  outSettings.sleepTimeoutMin,
                  outSettings.fontPath.c_str(),
                  outSettings.lastBookPath.c_str());
    return true;
}

bool SettingsStore::saveSettings(const ReaderSettings& settings) {
    Preferences prefs;
    if (!prefs.begin(kNvsNamespace, false)) {
        return false;
    }

    prefs.putUChar("cfgVer", kConfigSchema);
    prefs.putUShort("fontSize", settings.fontSize);
    prefs.putUChar("lineSpc", settings.lineSpacingLevel);
    prefs.putUChar("orient", static_cast<uint8_t>(settings.orientation));
    prefs.putUChar("fullRef", settings.fullRefreshInterval);
    prefs.putUShort("sleepMin", settings.sleepTimeoutMin);
    prefs.putUChar("sc2tc", static_cast<uint8_t>(settings.scToTcMode));
    prefs.putString("fontPath", settings.fontPath.c_str());
    prefs.putString("lastBook", settings.lastBookPath.c_str());

    prefs.end();
    return true;
}

std::string SettingsStore::buildProgressPath(const std::string& bookPath) {
    const uint32_t hash = EpubStreamReader::fnv1a32(bookPath.data(), bookPath.size());
    char buf[64];
    std::snprintf(buf, sizeof(buf), "/.cache/prog_%08lX.dat", static_cast<unsigned long>(hash));
    return std::string(buf);
}

bool SettingsStore::loadBookProgress(bool sdMounted, const std::string& bookPath, BookProgress& outProgress) {
    outProgress = BookProgress{};
    if (bookPath.empty()) {
        return false;
    }

    if (sdMounted && bookPath != EpubStreamReader::kDemoBookPath) {
        const std::string pPath = buildProgressPath(bookPath);
        if (SD.exists(pPath.c_str())) {
            File f = SD.open(pPath.c_str(), FILE_READ);
            if (f) {
                ProgressRecordV3 rec{};
                const size_t rd = f.read(reinterpret_cast<uint8_t*>(&rec), sizeof(rec));
                f.close();
                const bool validV1 = (rec.magic == kProgMagic && rd >= sizeof(ProgressRecord));
                const bool validV2 = (rec.magic == kProgMagicV2 && rd == sizeof(ProgressRecordV2));
                const bool validV3 = (rec.magic == kProgMagicV3 && rd == sizeof(ProgressRecordV3));
                if (validV1 || validV2 || validV3) {
                    outProgress.chapterIndex  = rec.chapterIndex;
                    outProgress.byteOffset    = rec.byteOffset;
                    outProgress.totalChapters = (rec.totalChapters > 0) ? rec.totalChapters : 1;
                    outProgress.layoutMode    = ((validV2 || validV3) && rec.layoutMode <= 1)
                                                    ? rec.layoutMode
                                                    : 0;
                    if (validV3) {
                        outProgress.fontSize         = (rec.fontSize >= 20 && rec.fontSize <= 48)
                                                           ? rec.fontSize : 0;
                        outProgress.lineSpacingLevel = (rec.lineSpacingLevel <= 2)
                                                           ? rec.lineSpacingLevel : 0xFF;
                        rec.fontPath[sizeof(rec.fontPath) - 1] = '\0';
                        outProgress.fontPath = rec.fontPath;
                    }
                    outProgress.valid = true;
                    return true;
                }
            }
        }
    }

    Preferences prefs;
    if (prefs.begin(kNvsNamespace, true)) {
        const uint32_t expectedHash = EpubStreamReader::fnv1a32(bookPath.data(), bookPath.size());
        const uint32_t savedHash    = prefs.getUInt("progHash", 0);
        if (savedHash == expectedHash) {
            outProgress.chapterIndex  = prefs.getUInt("progCh", 0);
            outProgress.byteOffset    = prefs.getUInt("progOff", 0);
            outProgress.totalChapters = prefs.getUInt("progTot", 1);
            const uint8_t savedLayout = prefs.getUChar("progLayout", 0);
            outProgress.layoutMode    = (savedLayout <= 1) ? savedLayout : 0;
            const uint16_t savedSize  = prefs.getUShort("progFontSize", 0);
            outProgress.fontSize      = (savedSize >= 20 && savedSize <= 48) ? savedSize : 0;
            const uint8_t savedSpc    = prefs.getUChar("progLineSpc", 0xFF);
            outProgress.lineSpacingLevel = (savedSpc <= 2) ? savedSpc : 0xFF;
            String savedFont          = prefs.getString("progFontPath", "");
            outProgress.fontPath      = savedFont.c_str();
            outProgress.valid         = true;
            prefs.end();
            return true;
        }
        prefs.end();
    }

    return false;
}

bool SettingsStore::saveBookProgress(bool sdMounted, const std::string& bookPath, const BookProgress& progress) {
    if (bookPath.empty()) {
        return false;
    }

    if (sdMounted && bookPath != EpubStreamReader::kDemoBookPath) {
        const std::string pPath = buildProgressPath(bookPath);
        File f = SD.open(pPath.c_str(), FILE_WRITE);
        if (f) {
            ProgressRecordV3 rec{};
            rec.magic            = kProgMagicV3;
            rec.chapterIndex     = progress.chapterIndex;
            rec.byteOffset       = progress.byteOffset;
            rec.totalChapters    = progress.totalChapters;
            rec.layoutMode       = static_cast<uint8_t>(progress.layoutMode <= 1 ? progress.layoutMode : 0);
            rec.lineSpacingLevel = (progress.lineSpacingLevel <= 2) ? progress.lineSpacingLevel : 0xFF;
            rec.fontSize         = progress.fontSize;
            std::snprintf(rec.fontPath, sizeof(rec.fontPath), "%s", progress.fontPath.c_str());
            f.write(reinterpret_cast<const uint8_t*>(&rec), sizeof(rec));
            f.close();
        }
    }

    Preferences prefs;
    if (prefs.begin(kNvsNamespace, false)) {
        const uint32_t hash = EpubStreamReader::fnv1a32(bookPath.data(), bookPath.size());
        prefs.putUInt("progHash", hash);
        prefs.putUInt("progCh", progress.chapterIndex);
        prefs.putUInt("progOff", progress.byteOffset);
        prefs.putUInt("progTot", progress.totalChapters);
        prefs.putUChar("progLayout", static_cast<uint8_t>(progress.layoutMode <= 1 ? progress.layoutMode : 0));
        prefs.putUShort("progFontSize", progress.fontSize);
        prefs.putUChar("progLineSpc", static_cast<uint8_t>(progress.lineSpacingLevel <= 2
                                                               ? progress.lineSpacingLevel : 0xFF));
        prefs.putString("progFontPath", progress.fontPath.c_str());
        prefs.end();
    }

    return true;
}

bool SettingsStore::migrateBookProgress(bool sdMounted, const std::string& oldPath, const std::string& newPath) {
    if (oldPath.empty() || newPath.empty() || oldPath == newPath) {
        return false;
    }

    bool migrated = false;
    if (sdMounted && oldPath != EpubStreamReader::kDemoBookPath && newPath != EpubStreamReader::kDemoBookPath) {
        const std::string oldProg = buildProgressPath(oldPath);
        const std::string newProg = buildProgressPath(newPath);
        if (SD.exists(oldProg.c_str())) {
            if (SD.exists(newProg.c_str())) {
                SD.remove(newProg.c_str());
            }
            migrated = SD.rename(oldProg.c_str(), newProg.c_str());
        }
    }

    // Update NVS mirror & lastBookPath if they point to the moved/renamed book
    Preferences prefs;
    if (prefs.begin(kNvsNamespace, false)) {
        const uint32_t oldHash = EpubStreamReader::fnv1a32(oldPath.data(), oldPath.size());
        const uint32_t newHash = EpubStreamReader::fnv1a32(newPath.data(), newPath.size());
        if (prefs.getUInt("progHash", 0) == oldHash) {
            prefs.putUInt("progHash", newHash);
            migrated = true;
        }
        String lastBook = prefs.getString("lastBook", "");
        if (lastBook == oldPath.c_str()) {
            prefs.putString("lastBook", newPath.c_str());
        }
        prefs.end();
    }

    return migrated;
}

void SettingsStore::removeBookProgress(bool sdMounted, const std::string& bookPath) {
    if (bookPath.empty() || bookPath == EpubStreamReader::kDemoBookPath) {
        return;
    }

    if (sdMounted) {
        const std::string progPath = buildProgressPath(bookPath);
        if (SD.exists(progPath.c_str())) {
            SD.remove(progPath.c_str());
        }
    }

    Preferences prefs;
    if (prefs.begin(kNvsNamespace, false)) {
        const uint32_t targetHash = EpubStreamReader::fnv1a32(bookPath.data(), bookPath.size());
        if (prefs.getUInt("progHash", 0) == targetHash) {
            prefs.putUInt("progHash", 0);
        }
        String lastBook = prefs.getString("lastBook", "");
        if (lastBook == bookPath.c_str()) {
            prefs.putString("lastBook", "");
        }
        prefs.end();
    }
}

} // namespace vbook
