#pragma once

#include "HalPaperS3.h"
#include "ScToTcConverter.h"
#include <cstdint>
#include <string>

namespace vbook {

struct ReaderSettings {
    uint16_t           fontSize            = 32; // Supported presets: 24, 28, 32, 36, 40
    uint8_t            lineSpacingLevel    = 1;  // 0 = Tight (12px), 1 = Normal (18px), 2 = Loose (26px)
    DisplayOrientation orientation         = DisplayOrientation::Portrait; // Default Portrait (540x960)
    std::string        fontPath            = "/fonts/default.ttf";
    std::string        lastBookPath        = "";
    uint8_t            fullRefreshInterval = HalPaperS3::kDefaultFullRefreshInterval;
    uint16_t           sleepTimeoutMin     = 10; // Auto Deep Sleep timeout: 0 (Off), 5, 10, 30 min
    ScToTcMode         scToTcMode          = ScToTcMode::Auto; // 0=Auto, 1=AlwaysOn, 2=Off

    int16_t getLineSpacingPx() const {
        switch (lineSpacingLevel) {
            case 0:  return 12;
            case 2:  return 26;
            case 1:
            default: return 18;
        }
    }

    const char* getLineSpacingLabel() const {
        switch (lineSpacingLevel) {
            case 0:  return "緊密";
            case 2:  return "寬鬆";
            case 1:
            default: return "適中";
        }
    }
};

struct BookProgress {
    uint32_t    chapterIndex     = 0;
    uint32_t    byteOffset       = 0;
    uint32_t    totalChapters    = 1;
    uint8_t     layoutMode       = 0;    // TextDirection: 0=Vertical (default), 1=Horizontal; per book
    uint16_t    fontSize         = 0;    // Per book; 0 = unset (inherit current settings)
    uint8_t     lineSpacingLevel = 0xFF; // Per book; 0xFF = unset
    std::string fontPath;                // Per book; empty = unset
    bool        valid            = false;
};

class SettingsStore {
public:
    static constexpr const char* kNvsNamespace = "vbook";
    static constexpr uint8_t     kConfigSchema = 2; // v2 defaults to Portrait orientation
    static constexpr uint32_t    kProgMagic    = 0x31504256; // "VBP1" (legacy, no layoutMode)
    static constexpr uint32_t    kProgMagicV2  = 0x32504256; // "VBP2" (adds per-book layoutMode)
    static constexpr uint32_t    kProgMagicV3  = 0x33504256; // "VBP3" (adds per-book font size/spacing/font)

    // Global settings persistence (ESP32 NVS, works with or without SD card)
    bool loadSettings(ReaderSettings& outSettings);
    bool saveSettings(const ReaderSettings& settings);

    // Per-book reading progress persistence
    bool loadBookProgress(bool sdMounted, const std::string& bookPath, BookProgress& outProgress);
    bool saveBookProgress(bool sdMounted, const std::string& bookPath, const BookProgress& progress);

    // Migrate or remove reading progress when a book is moved/renamed/deleted via Wi-Fi manager
    static bool migrateBookProgress(bool sdMounted, const std::string& oldPath, const std::string& newPath);
    static void removeBookProgress(bool sdMounted, const std::string& bookPath);

private:
    static std::string buildProgressPath(const std::string& bookPath);
};

} // namespace vbook
