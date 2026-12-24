#pragma once

#include <Arduino.h>
#include <WebServer.h>
#include <SD.h>
#include <cstdint>
#include <string>

namespace vbook {

struct WifiTransferStatus {
    bool        running          = false;
    bool        sdMounted        = false;
    bool        isApMode         = true;
    std::string ssid;
    std::string password;
    std::string ipAddress;
    std::string url;
    std::string mdnsUrl;
    uint32_t    uploadedCount    = 0;
    std::string lastUploadedFile;
    std::string lastError;
};

class WifiTransferServer {
public:
    static constexpr const char* kDefaultApSsid   = "VBook-PaperS3";
    static constexpr const char* kDefaultApPass   = "12345678";
    static constexpr const char* kWifiConfigPath  = "/wifi.cfg";
    static constexpr const char* kMdnsHostname    = "vbook";
    static constexpr uint32_t    kStaTimeoutMs    = 12000;
    static constexpr const char* kTempUploadPath     = "/.cache/_upload.tmp";
    static constexpr const char* kTempBackupPath     = "/.cache/_backup.tmp";
    static constexpr size_t      kPsramStageBytes    = 128UL * 1024UL;        // 128KB PSRAM staging for smooth book bursts
    static constexpr size_t      kMaxWifiUploadBytes = 5UL * 1024UL * 1024UL; // 5MB cap; larger files & fonts -> USB MSC

    WifiTransferServer();
    ~WifiTransferServer();

    // Starts Wi-Fi (tries SD /wifi.cfg STA first, falls back to SoftAP) and HTTP upload server.
    bool begin(bool sdMounted);

    // Must be called frequently from loop() while in WifiTransfer mode.
    // Returns true when upload or directory state changed and E-Ink screen should refresh.
    bool poll();

    // Cleanly shuts down HTTP server, mDNS, and powers off Wi-Fi radio completely.
    void stop();

    const WifiTransferStatus& getStatus() const { return _status; }
    bool isRunning() const { return _status.running; }

private:
    bool readWifiConfigFromSd(std::string& outSsid, std::string& outPass);
    void setupRoutes();

    void handleRoot();
    void handleListFiles();
    void handleMkdir();
    void handleRename();
    void handleUploadDone();
    void handleUploadChunk();
    void handleRawUploadChunk();
    void handleDeleteFile();
    void handleGetLogs();

    void onUploadStart(const std::string& rawFilename, const std::string& rawTargetDir);
    void onUploadWrite(const uint8_t* data, size_t len);
    void onUploadEnd();
    void onUploadAborted();
    bool flushPsramStagingToSd(bool allowPartial, int* outErrno = nullptr);
    void abortUploadWithError(const std::string& userMsg, const char* logDetail, bool sdIoFault = false);
    void cleanupTempUpload(bool removeFromSd = true);

    // Strict single-level /books/<collection> path validation (guards FAT & prevents traversal)
    static std::string sanitizeFilename(const std::string& rawName);
    static std::string sanitizeFolderName(const std::string& rawName);
    static bool isValidBooksDir(const std::string& dir);        // "/books" or "/books/<single>"
    static bool isValidCollectionDir(const std::string& dir);   // "/books/<single>" only
    static bool isValidBookFilePath(const std::string& path);   // "/books/<file>" or "/books/<single>/<file>"
    static bool hasExtIgnoreCase(const std::string& name, const char* ext);
    static std::string jsonEscape(const std::string& s);

    WebServer          _server;
    WifiTransferStatus _status;
    File               _uploadFile;
    std::string        _uploadTargetPath;
    std::string        _uploadTargetDir;
    uint8_t*           _sramWriteBuf;
    uint8_t*           _psramStageBuf;
    size_t             _psramStageCap;
    size_t             _psramStageFill;
    size_t             _uploadWrittenBytes;
    uint32_t           _uploadStartMs;
    uint32_t           _lastProgressLogBytes;
    bool               _uploadValid;
    bool               _uploadAbortedEarly;
    bool               _statusDirty;
};

} // namespace vbook
