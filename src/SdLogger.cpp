#include "SdLogger.h"
#include <Preferences.h>
#include <SD.h>
#include <sd_diskio.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace vbook {

SdLogger& SdLogger::instance() {
    static SdLogger s_inst;
    return s_inst;
}

SdLogger::SdLogger()
    : _sdReady(false),
      _sramBuf(nullptr) {
    _sramBuf = static_cast<uint8_t*>(
        heap_caps_malloc(512, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

SdLogger::~SdLogger() {
    if (_sramBuf) {
        free(_sramBuf);
        _sramBuf = nullptr;
    }
}

std::string SdLogger::getLogPath(size_t index) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%s/vbook_%u.log", kLogDir, static_cast<unsigned>(index));
    return std::string(buf);
}

bool SdLogger::ensureLogDir() {
    if (SD.exists(kLogDir)) {
        File probe = SD.open(kLogDir);
        if (probe) {
            const bool isDir = probe.isDirectory();
            probe.close();
            if (isDir) {
                return true;
            }
            // Repair chkdsk artifact where '/.logs' became a regular file instead of a directory
            Serial.printf("[SdLogger] WARNING: '%s' is a file (not dir); removing to recreate.\n", kLogDir);
            SD.remove(kLogDir);
        }
    }
    if (!SD.mkdir(kLogDir)) {
        Serial.printf("[SdLogger] ERROR: SD.mkdir('%s') failed (errno=%d)\n", kLogDir, errno);
        return false;
    }
    return true;
}

void SdLogger::setSdReady(bool ready) {
    _sdReady = ready;
    if (_sdReady) {
        ensureLogDir();
        flushPendingPostMortem();
    }
}

void SdLogger::flushPendingPostMortem() {
    uint32_t rRetry = 0, rErr = 0, wRetry = 0, wErr = 0;
    sdcard_get_io_stats(&rRetry, &rErr, &wRetry, &wErr);
    Serial.printf("[SD_DIAG] ready=%d spiFreq=%luHz cardMB=%llu rRetry=%lu rErr=%lu wRetry=%lu wErr=%lu\n",
                  _sdReady ? 1 : 0,
                  static_cast<unsigned long>(SD.getFrequency()),
                  static_cast<unsigned long long>(SD.cardSize() / (1024ULL * 1024ULL)),
                  static_cast<unsigned long>(rRetry),
                  static_cast<unsigned long>(rErr),
                  static_cast<unsigned long>(wRetry),
                  static_cast<unsigned long>(wErr));
    if (!_sdReady) {
        return;
    }
    Preferences prefs;
    if (!prefs.begin("vbook_log", false)) {
        return;
    }
    String saved = prefs.getString("postmortem", "");
    if (saved.length() > 0) {
        prefs.remove("postmortem");
        prefs.end();
        char buf[420];
        const int n = std::snprintf(buf, sizeof(buf), "[POSTMORTEM] %s\n", saved.c_str());
        if (n > 0) {
            const size_t len = std::min<size_t>(static_cast<size_t>(n), sizeof(buf) - 1);
            Serial.write(reinterpret_cast<const uint8_t*>(buf), len);
            appendLineToSd(buf, len);
        }
    } else {
        prefs.end();
    }
}

void SdLogger::recordPersistentError(const char* tag, const char* fmt, ...) {
    char msgBuf[280];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
    va_end(args);

    char lineBuf[360];
    const unsigned long ms = millis();
    std::snprintf(lineBuf,
                  sizeof(lineBuf),
                  "[%08lu][E][%s] %s",
                  ms,
                  tag ? tag : "SYS",
                  msgBuf);

    Serial.println(lineBuf);

    // Always persist to internal Flash NVS first (survives SD lockup + reboot!)
    Preferences prefs;
    if (prefs.begin("vbook_log", false)) {
        prefs.putString("postmortem", lineBuf);
        prefs.end();
    }

    // Also try appending to SD if still responsive (if it succeeds, clear NVS copy to avoid duplicate)
    if (_sdReady) {
        std::string withNl = std::string(lineBuf) + "\n";
        const std::string activePath = getLogPath(0);
        const size_t beforeSz        = SD.exists(activePath.c_str()) ? ([&]() {
            File p = SD.open(activePath.c_str(), FILE_READ);
            size_t s = p ? p.size() : 0;
            if (p) p.close();
            return s;
        })() : 0;

        appendLineToSd(withNl.c_str(), withNl.size());

        const size_t afterSz = SD.exists(activePath.c_str()) ? ([&]() {
            File p = SD.open(activePath.c_str(), FILE_READ);
            size_t s = p ? p.size() : 0;
            if (p) p.close();
            return s;
        })() : 0;

        if (afterSz > beforeSz) {
            Preferences clr;
            if (clr.begin("vbook_log", false)) {
                clr.remove("postmortem");
                clr.end();
            }
        }
    }
}

void SdLogger::rotateIfNeeded() {
    const std::string activePath = getLogPath(0);
    if (!SD.exists(activePath.c_str())) {
        return;
    }

    File probe = SD.open(activePath.c_str(), FILE_READ);
    if (!probe) {
        return;
    }
    const size_t curSize = probe.size();
    probe.close();

    if (curSize < kMaxFileBytes) {
        return;
    }

    // Remove oldest log (kMaxFiles - 1) and shift remaining files up by 1
    const std::string oldest = getLogPath(kMaxFiles - 1);
    if (SD.exists(oldest.c_str())) {
        SD.remove(oldest.c_str());
    }
    for (int i = static_cast<int>(kMaxFiles) - 2; i >= 0; --i) {
        const std::string src = getLogPath(static_cast<size_t>(i));
        const std::string dst = getLogPath(static_cast<size_t>(i + 1));
        if (SD.exists(src.c_str())) {
            if (SD.exists(dst.c_str())) {
                SD.remove(dst.c_str());
            }
            SD.rename(src.c_str(), dst.c_str());
        }
    }
}

void SdLogger::appendLineToSd(const char* line, size_t len) {
    if (!_sdReady || !line || len == 0) {
        return;
    }

    if (!ensureLogDir()) {
        return;
    }

    rotateIfNeeded();

    const std::string activePath = getLogPath(0);
    File f                       = SD.open(activePath.c_str(), FILE_APPEND);
    if (!f) {
        Serial.printf("[SdLogger] ERROR: open '%s' for append failed (errno=%d)\n", activePath.c_str(), errno);
        return;
    }
    // Enforce 512B stdio buffer so FatFs uses pure single-sector CMD24 writes
    f.setBufferSize(512);

    size_t offset = 0;
    bool writeOk  = true;
    while (offset < len) {
        const size_t chunk = std::min<size_t>(512, len - offset);
        if (_sramBuf) {
            std::memcpy(_sramBuf, line + offset, chunk);
            if (f.write(_sramBuf, chunk) != chunk) {
                writeOk = false;
                break;
            }
        } else {
            uint8_t stackTmp[512];
            std::memcpy(stackTmp, line + offset, chunk);
            if (f.write(stackTmp, chunk) != chunk) {
                writeOk = false;
                break;
            }
        }
        offset += chunk;
    }
    if (writeOk) {
        f.flush();
    }
    f.close();
    // Auto-halt SD logging immediately on write failure so we never corrupt logs on a failing SD card!
    if (!writeOk) {
        _sdReady = false;
    }
}

void SdLogger::logf(const char* level, const char* tag, const char* fmt, ...) {
    char msgBuf[320];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
    va_end(args);

    char lineBuf[400];
    const unsigned long ms = millis();
    const int n            = std::snprintf(lineBuf,
                                sizeof(lineBuf),
                                "[%08lu][%s][%s] %s\n",
                                ms,
                                level ? level : "I",
                                tag ? tag : "SYS",
                                msgBuf);
    if (n <= 0) {
        return;
    }
    const size_t len = std::min<size_t>(static_cast<size_t>(n), sizeof(lineBuf) - 1);

    // Always mirror to USB CDC Serial
    Serial.write(reinterpret_cast<const uint8_t*>(lineBuf), len);

    // Append safely to bounded rotating SD log
    appendLineToSd(lineBuf, len);
}

void SdLogger::logDirInventory(const char* tag, const char* dirPath) {
    if (!_sdReady || !dirPath) {
        return;
    }
    if (!SD.exists(dirPath)) {
        logf("W", tag, "Dir '%s' does not exist!", dirPath);
        return;
    }

    File dir = SD.open(dirPath);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        logf("W", tag, "Dir '%s' failed to open as directory!", dirPath);
        return;
    }

    uint32_t count = 0;
    std::string summary;
    File entry = dir.openNextFile();
    while (entry) {
        if (!entry.isDirectory()) {
            ++count;
            if (summary.size() < 200) {
                std::string raw = entry.name();
                const size_t sl = raw.find_last_of('/');
                const std::string base = (sl != std::string::npos) ? raw.substr(sl + 1) : raw;
                char item[80];
                std::snprintf(item,
                              sizeof(item),
                              "%s%s(%lu)",
                              summary.empty() ? "" : ", ",
                              base.c_str(),
                              static_cast<unsigned long>(entry.size()));
                summary += item;
            }
        }
        entry.close();
        entry = dir.openNextFile();
    }
    dir.close();

    logf("I",
         tag,
         "Dir '%s': %lu file(s) [%s]",
         dirPath,
         static_cast<unsigned long>(count),
         summary.empty() ? "empty" : summary.c_str());
}

void SdLogger::dumpToSerial() {
    Serial.println("=== VBOOK_LOG_DUMP_BEGIN ===");
    {
        Preferences prefs;
        if (prefs.begin("vbook_log", true)) {
            String pm = prefs.getString("postmortem", "");
            prefs.end();
            Serial.printf("[NVS_POSTMORTEM] %s\n", pm.length() > 0 ? pm.c_str() : "(none)");
        }
    }
    uint32_t rRetry = 0, rErr = 0, wRetry = 0, wErr = 0;
    sdcard_get_io_stats(&rRetry, &rErr, &wRetry, &wErr);
    Serial.printf("[SD_DIAG] ready=%d spiFreq=%luHz cardMB=%llu rRetry=%lu rErr=%lu wRetry=%lu wErr=%lu\n",
                  _sdReady ? 1 : 0,
                  static_cast<unsigned long>(SD.getFrequency()),
                  static_cast<unsigned long long>(SD.cardSize() / (1024ULL * 1024ULL)),
                  static_cast<unsigned long>(rRetry),
                  static_cast<unsigned long>(rErr),
                  static_cast<unsigned long>(wRetry),
                  static_cast<unsigned long>(wErr));
    if (!_sdReady) {
        Serial.println("[SD_LOG] SD not mounted!");
        Serial.println("=== VBOOK_LOG_DUMP_END ===");
        return;
    }
    const std::string p = getLogPath(0);
    if (!SD.exists(p.c_str())) {
        Serial.printf("[SD_LOG] '%s' does not exist.\n", p.c_str());
        Serial.println("=== VBOOK_LOG_DUMP_END ===");
        return;
    }
    File f = SD.open(p.c_str(), FILE_READ);
    if (!f) {
        Serial.printf("[SD_LOG] Failed to open '%s'.\n", p.c_str());
        Serial.println("=== VBOOK_LOG_DUMP_END ===");
        return;
    }
    Serial.printf("[SD_LOG] File '%s' (%lu bytes):\n", p.c_str(), static_cast<unsigned long>(f.size()));
    uint8_t buf[512];
    while (true) {
        const size_t rd = f.read(buf, sizeof(buf));
        if (rd == 0) {
            break;
        }
        Serial.write(buf, rd);
        yield();
    }
    f.close();
    Serial.println("\n=== VBOOK_LOG_DUMP_END ===");
}

} // namespace vbook
