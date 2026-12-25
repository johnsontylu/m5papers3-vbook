#pragma once

#include <Arduino.h>
#include <cstdint>
#include <string>

namespace vbook {

// Bounded rotating SD card diagnostic logger:
// - Stores up to kMaxFiles (3) files of at most kMaxFileBytes (64KB) each in SD:/.logs/
//   (worst-case total footprint <= 192KB; automatically rotates oldest file out).
// - Strictly writes <= 512B chunks from an internal-SRAM buffer and closes the file
//   immediately after each log entry (zero lingering SD handles, pure CMD24 writes).
// - Automatically silenced when disabled (e.g., during USB Mass Storage or SD unmount).
class SdLogger {
public:
    static constexpr const char* kLogDir       = "/.logs";
    static constexpr size_t      kMaxFiles     = 3;
    static constexpr size_t      kMaxFileBytes = 64UL * 1024UL; // 64KB x 3 = 192KB max total

    static SdLogger& instance();

    // Enable or disable SD persistence (Serial mirror always stays active).
    // Must be called with false BEFORE SD.end() / USB MSC / Light Sleep!
    void setSdReady(bool ready);
    bool isSdReady() const { return _sdReady; }

    void logf(const char* level, const char* tag, const char* fmt, ...);
    void logDirInventory(const char* tag, const char* dirPath);

    // Persists a critical error into ESP32 internal Flash (NVS) so even if the MicroSD card
    // hard-locks and drops offline, the exact failure details are flushed into vbook_0.log
    // automatically on the next SD mount/boot!
    void recordPersistentError(const char* tag, const char* fmt, ...);
    void dumpToSerial();

    static std::string getLogPath(size_t index);

private:
    SdLogger();
    ~SdLogger();

    bool ensureLogDir();
    void flushPendingPostMortem();
    void rotateIfNeeded();
    void appendLineToSd(const char* line, size_t len);

    bool     _sdReady;
    uint8_t* _sramBuf; // 512B internal SRAM bounce buffer
};

#define VBOOK_LOGI(tag, fmt, ...) ::vbook::SdLogger::instance().logf("I", tag, fmt, ##__VA_ARGS__)
#define VBOOK_LOGW(tag, fmt, ...) ::vbook::SdLogger::instance().logf("W", tag, fmt, ##__VA_ARGS__)
#define VBOOK_LOGE(tag, fmt, ...) ::vbook::SdLogger::instance().logf("E", tag, fmt, ##__VA_ARGS__)

} // namespace vbook
