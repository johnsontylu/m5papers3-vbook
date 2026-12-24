#pragma once

#include <Arduino.h>
#include <cstdint>

namespace vbook {

struct UsbStorageStats {
    bool     active       = false;
    bool     hostEjected  = false;
    uint32_t readSectors  = 0;
    uint32_t writeSectors = 0;
    uint32_t ioErrors     = 0;
    uint32_t totalSectors = 0;
    uint32_t lastIoMs     = 0;
};

// Manages TinyUSB Mass Storage Class (MSC) exposure of the PaperS3 MicroSD card.
// MUST be instantiated once as a global/static object so its internal USBMSC
// constructor registers the MSC USB interface BEFORE app_main() calls USB.begin().
class UsbMassStorage {
public:
    UsbMassStorage();
    ~UsbMassStorage();

    // Registers TinyUSB connect/disconnect/suspend/resume event callbacks.
    // Call once inside setup().
    void begin();

    // True when an active USB host (PC) is currently mounted and not suspended.
    static bool isUsbHostActive();

    // Returns true once when a new USB host connection is detected (e.g. cable plugged into PC).
    bool consumePluggedEvent();

    // Expose the currently mounted SD card as a writable USB Mass Storage drive.
    // Caller MUST close all open SD files (including FontManager TTF handle) beforehand
    // and MUST NOT call any SD/FatFs APIs while storage mode is active.
    bool startStorageMode();

    // Cleanly detach the USB drive from the host and wait for any in-flight sector I/O to finish.
    // Caller should call safeRemountSdAndRestoreFont() immediately afterwards so FatFs reloads
    // any changes written by the host.
    void stopStorageMode();

    bool isActive() const;
    bool wasHostEjected() const;
    UsbStorageStats getStats() const;

private:
    bool _initialized = false;
};

} // namespace vbook
