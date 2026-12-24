#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace vbook {

enum class ScToTcMode : uint8_t {
    Auto     = 0, // Auto-detect Simplified Chinese and convert to Taiwan Traditional
    AlwaysOn = 1, // Force Simplified -> Traditional conversion on all books
    Off      = 2  // Keep original characters untouched
};

class ScToTcConverter {
public:
    // O(log N) binary search in 2,720-entry OpenCC STCharacters + TWVariants table
    static uint32_t convertCodepoint(uint32_t cp);

    // Fast probe to detect Simplified Chinese text without false positives on Traditional books
    static bool isLikelySimplifiedUtf8(const char* text, size_t len);

    // Decide whether conversion should apply for a given text + mode
    static bool shouldConvert(const char* text, size_t len, ScToTcMode mode);

    // Convert UTF-8 string from Simplified Chinese to Taiwan Traditional Chinese
    // (applies high-frequency homograph phrase disambiguation + 1-to-1 OpenCC character table)
    static std::string convertUtf8(const char* text, size_t len, ScToTcMode mode);
    static std::string convertUtf8(const std::string& text, ScToTcMode mode);

    static const char* modeLabel(ScToTcMode mode);
};

} // namespace vbook
