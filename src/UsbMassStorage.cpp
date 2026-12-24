#include "UsbMassStorage.h"

#include <SD.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cstring>

#if defined(SOC_USB_OTG_SUPPORTED) && SOC_USB_OTG_SUPPORTED && (!defined(ARDUINO_USB_MODE) || !ARDUINO_USB_MODE)
#include <USB.h>
#include <USBMSC.h>
#define VBOOK_HAS_TINYUSB_MSC 1
#else
#define VBOOK_HAS_TINYUSB_MSC 0
#endif

namespace vbook {

namespace {

constexpr uint16_t kSectorSize    = 512;
constexpr uint32_t kUsbdYieldMs   = 20; // Yield 1 tick every ~20ms so IDLE0 TWDT (5s) & loopTask never starve!
constexpr uint32_t kMaxBatchSectors = 8; // Batch up to 4KB (8 single-sector CMD17/CMD24 ops) per SPI lock

std::atomic<bool>     s_usbMounted{false};
std::atomic<bool>     s_usbSuspended{false};
std::atomic<bool>     s_plugEventPending{false};
std::atomic<bool>     s_active{false};
std::atomic<bool>     s_hostEjected{false};
std::atomic<uint32_t> s_readSectors{0};
std::atomic<uint32_t> s_writeSectors{0};
std::atomic<uint32_t> s_ioErrors{0};
std::atomic<uint32_t> s_totalSectors{0};
std::atomic<uint32_t> s_lastIoMs{0};

SemaphoreHandle_t s_ioMutex     = nullptr;
uint8_t*          s_bounceBuf   = nullptr; // 512B internal SRAM bounce buffer (DMA-safe, never PSRAM)
uint32_t          s_lastYieldMs = 0;

#if VBOOK_HAS_TINYUSB_MSC

int32_t onMscRead(uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize);
int32_t onMscWrite(uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize);
bool    onMscStartStop(uint8_t power_condition, bool start, bool load_eject);

// Holds USBMSC and configures inquiry strings + callbacks strictly AFTER USBMSC::USBMSC()
// runs (avoids cross-TU static initialization order fiasco) and BEFORE app_main() calls USB.begin().
struct MscStaticHolder {
    USBMSC msc;
    MscStaticHolder() {
        msc.vendorID("M5Stack");
        msc.productID("VBook PaperS3");
        msc.productRevision("1.0");
        msc.onRead(onMscRead);
        msc.onWrite(onMscWrite);
        msc.onStartStop(onMscStartStop);
        msc.mediaPresent(false);
    }
};

MscStaticHolder s_mscHolder;
USBMSC&         s_msc = s_mscHolder.msc;

bool ensureBounceAndMutex() {
    if (!s_ioMutex) {
        s_ioMutex = xSemaphoreCreateMutex();
    }
    if (!s_bounceBuf) {
        s_bounceBuf = static_cast<uint8_t*>(
            heap_caps_malloc(kSectorSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    return (s_ioMutex != nullptr && s_bounceBuf != nullptr);
}

// TinyUSB's "usbd" task runs at configMAX_PRIORITIES-1 (prio 24), which preempts IDLE0
// and loopTask during continuous SPI polling (large file copy / Windows chkdsk scan).
// Sleeping 1 RTOS tick every ~15ms guarantees IDLE0 feeds the 5s TWDT and touch stays live!
inline void yieldUsbdForWatchdog() {
    const uint32_t now = millis();
    if (now - s_lastYieldMs >= kUsbdYieldMs) {
        vTaskDelay(1);
        s_lastYieldMs = millis();
    }
}

int32_t onMscRead(uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize) {
    if (!buffer || bufsize == 0 || !s_active.load(std::memory_order_acquire)) {
        return -1;
    }
    if (!s_ioMutex || !s_bounceBuf) {
        return -1;
    }
    if (xSemaphoreTake(s_ioMutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
        return -1;
    }

    int32_t result = -1;
    if (s_active.load(std::memory_order_acquire)) {
        const uint32_t totalSectors = s_totalSectors.load(std::memory_order_relaxed);
        uint8_t* dst                = static_cast<uint8_t*>(buffer);
        uint32_t remaining          = bufsize;
        uint32_t curLba             = lba + (offset / kSectorSize);
        uint32_t curOff             = offset % kSectorSize;
        uint32_t copied             = 0;
        bool     ok                 = true;

        while (remaining > 0) {
            if (!s_active.load(std::memory_order_acquire) || curLba >= totalSectors) {
                ok = false;
                break;
            }

            // Fast aligned full-sector batch path (still pure single-sector CMD17 inside one SPI lock)
            if (curOff == 0 && remaining >= kSectorSize) {
                uint32_t batch = remaining / kSectorSize;
                if (batch > kMaxBatchSectors) {
                    batch = kMaxBatchSectors;
                }
                if (curLba + batch > totalSectors) {
                    batch = totalSectors - curLba;
                }
                bool batchOk = SD.readRAWMulti(dst + copied, curLba, batch);
                if (!batchOk) {
                    vTaskDelay(2);
                    batchOk = SD.readRAWMulti(dst + copied, curLba, batch);
                }
                if (!batchOk) {
                    s_ioErrors.fetch_add(1, std::memory_order_relaxed);
                    ok = false;
                    break;
                }
                const uint32_t bytes = batch * kSectorSize;
                copied += bytes;
                remaining -= bytes;
                curLba += batch;
                s_readSectors.fetch_add(batch, std::memory_order_relaxed);
                yieldUsbdForWatchdog();
                continue;
            }

            bool sectorOk = SD.readRAW(s_bounceBuf, curLba);
            if (!sectorOk) {
                vTaskDelay(2);
                sectorOk = SD.readRAW(s_bounceBuf, curLba);
            }
            if (!sectorOk) {
                s_ioErrors.fetch_add(1, std::memory_order_relaxed);
                ok = false;
                break;
            }
            const uint32_t chunk = (remaining < (kSectorSize - curOff))
                                       ? remaining
                                       : (kSectorSize - curOff);
            std::memcpy(dst + copied, s_bounceBuf + curOff, chunk);
            copied += chunk;
            remaining -= chunk;
            ++curLba;
            curOff = 0;
            s_readSectors.fetch_add(1, std::memory_order_relaxed);
            yieldUsbdForWatchdog();
        }

        if (ok) {
            s_lastIoMs.store(millis(), std::memory_order_relaxed);
            result = static_cast<int32_t>(copied);
        }
    }

    xSemaphoreGive(s_ioMutex);
    yieldUsbdForWatchdog();
    return result;
}

int32_t onMscWrite(uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize) {
    if (!buffer || bufsize == 0 || !s_active.load(std::memory_order_acquire)) {
        return -1;
    }
    if (!s_ioMutex || !s_bounceBuf) {
        return -1;
    }
    if (xSemaphoreTake(s_ioMutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
        return -1;
    }

    int32_t result = -1;
    if (s_active.load(std::memory_order_acquire)) {
        const uint32_t totalSectors = s_totalSectors.load(std::memory_order_relaxed);
        const uint8_t* src          = buffer;
        uint32_t remaining          = bufsize;
        uint32_t curLba             = lba + (offset / kSectorSize);
        uint32_t curOff             = offset % kSectorSize;
        uint32_t written            = 0;
        bool     ok                 = true;

        while (remaining > 0) {
            if (!s_active.load(std::memory_order_acquire) || curLba >= totalSectors) {
                ok = false;
                break;
            }

            // Fast aligned full-sector batch path (still pure single-sector CMD24 + strict 0x05/CMD13 check)
            if (curOff == 0 && remaining >= kSectorSize) {
                uint32_t batch = remaining / kSectorSize;
                if (batch > kMaxBatchSectors) {
                    batch = kMaxBatchSectors;
                }
                if (curLba + batch > totalSectors) {
                    batch = totalSectors - curLba;
                }
                bool batchOk = SD.writeRAWMulti(src + written, curLba, batch);
                if (!batchOk) {
                    vTaskDelay(2);
                    batchOk = SD.writeRAWMulti(src + written, curLba, batch);
                }
                if (!batchOk) {
                    s_ioErrors.fetch_add(1, std::memory_order_relaxed);
                    ok = false;
                    break;
                }
                const uint32_t bytes = batch * kSectorSize;
                written += bytes;
                remaining -= bytes;
                curLba += batch;
                s_writeSectors.fetch_add(batch, std::memory_order_relaxed);
                yieldUsbdForWatchdog();
                continue;
            }

            const uint32_t chunk = (remaining < (kSectorSize - curOff))
                                       ? remaining
                                       : (kSectorSize - curOff);

            // Partial sector write requires read-modify-write
            if (curOff != 0 || chunk < kSectorSize) {
                bool rOk = SD.readRAW(s_bounceBuf, curLba);
                if (!rOk) {
                    vTaskDelay(2);
                    rOk = SD.readRAW(s_bounceBuf, curLba);
                }
                if (!rOk) {
                    s_ioErrors.fetch_add(1, std::memory_order_relaxed);
                    ok = false;
                    break;
                }
            }
            std::memcpy(s_bounceBuf + curOff, src + written, chunk);

            bool wOk = SD.writeRAW(s_bounceBuf, curLba);
            if (!wOk) {
                vTaskDelay(2);
                wOk = SD.writeRAW(s_bounceBuf, curLba);
            }
            if (!wOk) {
                s_ioErrors.fetch_add(1, std::memory_order_relaxed);
                ok = false;
                break;
            }
            written += chunk;
            remaining -= chunk;
            ++curLba;
            curOff = 0;
            s_writeSectors.fetch_add(1, std::memory_order_relaxed);
            yieldUsbdForWatchdog();
        }

        if (ok) {
            s_lastIoMs.store(millis(), std::memory_order_relaxed);
            result = static_cast<int32_t>(written);
        }
    }

    xSemaphoreGive(s_ioMutex);
    yieldUsbdForWatchdog();
    return result;
}

bool onMscStartStop(uint8_t power_condition, bool start, bool load_eject) {
    (void)power_condition;
    if (!start && load_eject) {
        // Host clicked "Safely Remove / Eject"
        s_hostEjected.store(true, std::memory_order_release);
        s_active.store(false, std::memory_order_release);
        s_msc.mediaPresent(false);
    }
    return true;
}

void onUsbEvent(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    (void)arg;
    (void)event_data;
    if (event_base != ARDUINO_USB_EVENTS) {
        return;
    }

    switch (event_id) {
        case ARDUINO_USB_STARTED_EVENT: {
            const bool wasConnected = s_usbMounted.load(std::memory_order_acquire) &&
                                      !s_usbSuspended.load(std::memory_order_acquire);
            s_usbMounted.store(true, std::memory_order_release);
            s_usbSuspended.store(false, std::memory_order_release);
            // Only trigger prompt on a genuine disconnected/suspended -> connected transition
            if (!wasConnected) {
                s_plugEventPending.store(true, std::memory_order_release);
            }
            break;
        }

        case ARDUINO_USB_STOPPED_EVENT:
            s_usbMounted.store(false, std::memory_order_release);
            s_usbSuspended.store(false, std::memory_order_release);
            s_plugEventPending.store(false, std::memory_order_release);
            break;

        case ARDUINO_USB_SUSPEND_EVENT:
            // On ESP32-S3 without external VBUS sense, cable unplug triggers USB suspend within ~3ms
            s_usbSuspended.store(true, std::memory_order_release);
            s_plugEventPending.store(false, std::memory_order_release);
            break;

        case ARDUINO_USB_RESUME_EVENT:
            s_usbSuspended.store(false, std::memory_order_release);
            break;

        default:
            break;
    }
}

#endif // VBOOK_HAS_TINYUSB_MSC

} // namespace

UsbMassStorage::UsbMassStorage() = default;

UsbMassStorage::~UsbMassStorage() {
    stopStorageMode();
}

void UsbMassStorage::begin() {
    if (_initialized) {
        return;
    }
    _initialized = true;

#if VBOOK_HAS_TINYUSB_MSC
    ensureBounceAndMutex();
    USB.onEvent(onUsbEvent);

    // If USB already finished enumerating before setup() reached here (booted while plugged into PC)
    if (static_cast<bool>(USB)) {
        s_usbMounted.store(true, std::memory_order_release);
        s_usbSuspended.store(false, std::memory_order_release);
        s_plugEventPending.store(true, std::memory_order_release);
        Serial.println("[UsbMSC] USB host already mounted at boot.");
    } else {
        Serial.println("[UsbMSC] Ready (waiting for USB host connection).");
    }
#else
    Serial.println("[UsbMSC] TinyUSB MSC disabled in this build (ARDUINO_USB_MODE!=0).");
#endif
}

bool UsbMassStorage::isUsbHostActive() {
#if VBOOK_HAS_TINYUSB_MSC
    return s_usbMounted.load(std::memory_order_acquire) &&
           !s_usbSuspended.load(std::memory_order_acquire);
#else
    return false;
#endif
}

bool UsbMassStorage::consumePluggedEvent() {
    return s_plugEventPending.exchange(false, std::memory_order_acq_rel);
}

bool UsbMassStorage::startStorageMode() {
#if VBOOK_HAS_TINYUSB_MSC
    if (s_active.load(std::memory_order_acquire)) {
        return true;
    }
    if (!ensureBounceAndMutex()) {
        Serial.println("[UsbMSC] ERROR: Failed to allocate SRAM bounce buffer / mutex.");
        return false;
    }

    const uint32_t sectors = static_cast<uint32_t>(SD.numSectors());
    if (sectors == 0) {
        Serial.println("[UsbMSC] ERROR: SD.numSectors() == 0; cannot expose MSC.");
        return false;
    }

    s_readSectors.store(0, std::memory_order_relaxed);
    s_writeSectors.store(0, std::memory_order_relaxed);
    s_ioErrors.store(0, std::memory_order_relaxed);
    s_totalSectors.store(sectors, std::memory_order_relaxed);
    s_lastIoMs.store(0, std::memory_order_relaxed);
    s_hostEjected.store(false, std::memory_order_release);
    s_lastYieldMs = millis();

    // Ensure inquiry identity & callbacks are always bound before USBMSC::begin()
    s_msc.vendorID("M5Stack");
    s_msc.productID("VBook PaperS3");
    s_msc.productRevision("1.0");
    s_msc.onRead(onMscRead);
    s_msc.onWrite(onMscWrite);
    s_msc.onStartStop(onMscStartStop);

    if (!s_msc.begin(sectors, kSectorSize)) {
        Serial.println("[UsbMSC] ERROR: USBMSC::begin() failed.");
        return false;
    }

    // Ensure any pending SD card internal flash programming finishes before exposing raw sectors
    SD.sync();

    s_msc.isWritable(true);
    s_active.store(true, std::memory_order_release);
    s_msc.mediaPresent(true);

    Serial.printf("[UsbMSC] Mass Storage ACTIVE (%lu sectors, %.1f MB, spiFreq=%luMHz)\n",
                  static_cast<unsigned long>(sectors),
                  (static_cast<double>(sectors) * kSectorSize) / (1024.0 * 1024.0),
                  static_cast<unsigned long>(SD.getFrequency() / 1000000UL));
    return true;
#else
    return false;
#endif
}

void UsbMassStorage::stopStorageMode() {
#if VBOOK_HAS_TINYUSB_MSC
    const bool wasActive = s_active.exchange(false, std::memory_order_acq_rel);
    s_msc.mediaPresent(false);

    if (s_ioMutex) {
        // Wait for any in-flight sector read/write inside usbd task to finish cleanly
        if (xSemaphoreTake(s_ioMutex, pdMS_TO_TICKS(3000)) == pdTRUE) {
            xSemaphoreGive(s_ioMutex);
        }
    }

    if (wasActive || s_hostEjected.load(std::memory_order_acquire)) {
        // Give the USB host a brief window to observe MEDIUM NOT PRESENT before FatFs remounts
        delay(350);
        Serial.printf("[UsbMSC] Mass Storage STOPPED (read=%lu, write=%lu, err=%lu, hostEjected=%d)\n",
                      static_cast<unsigned long>(s_readSectors.load(std::memory_order_relaxed)),
                      static_cast<unsigned long>(s_writeSectors.load(std::memory_order_relaxed)),
                      static_cast<unsigned long>(s_ioErrors.load(std::memory_order_relaxed)),
                      s_hostEjected.load(std::memory_order_relaxed) ? 1 : 0);
    }
    s_hostEjected.store(false, std::memory_order_release);
#endif
}

bool UsbMassStorage::isActive() const {
    return s_active.load(std::memory_order_acquire);
}

bool UsbMassStorage::wasHostEjected() const {
    return s_hostEjected.load(std::memory_order_acquire);
}

UsbStorageStats UsbMassStorage::getStats() const {
    UsbStorageStats st;
    st.active       = s_active.load(std::memory_order_acquire);
    st.hostEjected  = s_hostEjected.load(std::memory_order_acquire);
    st.readSectors  = s_readSectors.load(std::memory_order_relaxed);
    st.writeSectors = s_writeSectors.load(std::memory_order_relaxed);
    st.ioErrors     = s_ioErrors.load(std::memory_order_relaxed);
    st.totalSectors = s_totalSectors.load(std::memory_order_relaxed);
    st.lastIoMs     = s_lastIoMs.load(std::memory_order_relaxed);
    return st;
}

} // namespace vbook
