#pragma once

#include <Arduino.h>
#include <M5Unified.h>
#include <SPI.h>
#include <SD.h>
#include <cstdint>

namespace vbook {

enum class DisplayOrientation : uint8_t {
    Landscape = 0, // 960 x 540
    Portrait  = 1  // 540 x 960 (default handheld reading orientation)
};

enum class BatteryState : uint8_t {
    Discharging = 0,
    Charging, // Hardware CHG_STAT active (LGS4056H still charging; never 100% full yet)
    Full      // USB connected, CHG_STAT de-asserted, and voltage >= 4100mV
};

enum class TouchAction : uint8_t {
    None = 0,
    NextPage,   // Left 1/3 tap (Traditional Chinese vertical book: right-to-left)
    PrevPage,   // Right 1/3 tap
    CenterMenu, // Center 1/3 tap (opens floating settings overlay)
    TopBar,     // Top status bar tap
    BottomBar   // Bottom status bar tap (force full EPD refresh)
};

struct TouchPointInfo {
    bool        tapped = false;
    TouchAction action = TouchAction::None;
    int32_t     x      = 0;
    int32_t     y      = 0;
};

class HalPaperS3 {
public:
    static constexpr uint8_t  kDefaultFullRefreshInterval = 16;       // Anti-ghosting full refresh every 16 reading pages
    static constexpr uint32_t kSdSpiFrequencyHz           = 4000000;  // 4MHz ultra-reliable SPI clock for reading
    static constexpr uint32_t kSdWifiSpiFrequencyHz       = 2000000;  // 2MHz high-margin SPI clock during Wi-Fi RF TX
    static constexpr uint32_t kSdUsbMscSpiFrequencyHz     = 8000000;  // 8MHz USB-powered MSC clock (Wi-Fi OFF, CRC16 + auto step-down)
    static constexpr int32_t  kTopBarHeight               = 46;
    static constexpr int32_t  kBottomBarHeight            = 42;
    // Background EPD waveform duration with margin (measured: ~250ms fastest, ~1260ms quality)
    static constexpr uint32_t kDisplaySettleFastMs        = 350;
    static constexpr uint32_t kDisplaySettleFullMs        = 1450;
    static constexpr int32_t  kSpeculativeBands           = 8;        // ~13ms of conversion per band

    HalPaperS3();
    ~HalPaperS3();

    bool begin(DisplayOrientation orientation = DisplayOrientation::Portrait);

    // Orientation & Display
    bool setOrientation(DisplayOrientation orientation);
    DisplayOrientation getOrientation() const { return _orientation; }
    int32_t width() const { return _width; }
    int32_t height() const { return _height; }

    // Offscreen PSRAM Canvas access (native grayscale_8bit matching PaperS3 Panel_EPD).
    // Returns the canvas being drawn to: the page canvas that mirrors the screen, or the
    // off-screen one between beginSpeculativeDraw() and endSpeculativeDraw().
    // Do not keep the reference across commitSpeculative(): the two canvases swap roles there.
    M5Canvas& canvas() { return *_drawTarget; }
    bool isGrayscale8Canvas() const { return _isGray8; }
    void clearCanvas(uint16_t color = TFT_WHITE);

    // Push PSRAM framebuffer to E-Ink panel.
    // Default uses epd_fastest (6 frames, ~220ms, zero black flash) for snappy UI & page turns.
    // Set countTowardsFullRefresh=true on reading page turns to auto-clean ghosting every N pages.
    uint32_t flushCanvas(bool forceFullRefresh = false, bool countTowardsFullRefresh = false);
    void setFullRefreshInterval(uint8_t pages) { _fullRefreshInterval = pages > 0 ? pages : 1; }
    uint8_t getFullRefreshInterval() const { return _fullRefreshInterval; }

    // Timing of the most recent screen update (microseconds), for diagnostics.
    struct FlushPerf {
        uint32_t pushUs      = 0;     // canvas (8-bit gray) -> panel buffer (4-bit) conversion
        uint32_t displayUs   = 0;     // handing the update request to the background EPD task
        bool     fullRefresh = false; // epd_quality (true) or epd_fastest (false)
    };
    const FlushPerf& getLastFlushPerf() const { return _lastFlushPerf; }
    uint32_t getLastDisplayAtUs() const { return _lastDisplayAtUs; } // micros() of the last update request

    // Duration of the three parts of begin() (diagnostics): M5.begin(), canvases, SD card mount
    struct BeginPerf {
        uint32_t m5Ms     = 0;
        uint32_t canvasMs = 0;
        uint32_t sdMs     = 0;
    };
    const BeginPerf& getBeginPerf() const { return _beginPerf; }

    // Blocks until the background EPD task has finished driving the panel. Returns the time in
    // microseconds since the most recent update request was handed over (diagnostics only).
    uint32_t waitDisplayIdle();

    // True once enough time has passed since the last update request for its waveform to finish.
    bool isDisplaySettled() const;

    // ---- Next page prepared ahead of time (see README: 閒置預繪下一頁) ----
    // A second canvas is drawn while the reader is idle and converted into the panel buffer
    // without being shown, so that turning to it only has to start the EPD refresh.
    bool hasSpeculativeCanvas() const { return _specAllocated; }
    void beginSpeculativeDraw(); // canvas()/clearCanvas() target the off-screen canvas until end
    void endSpeculativeDraw();
    // Converts the next band of the off-screen canvas into the panel buffer (nothing is shown).
    // Returns true once the whole canvas has been converted.
    bool pushSpeculativeBand();
    bool isSpeculativePushStarted() const { return _specAllocated && _specPushedRows > 0; }
    bool isSpeculativePushComplete() const { return _specAllocated && _specPushedRows >= _height; }
    // Shows the prepared page (finishing the conversion first if needed). The off-screen canvas
    // then becomes the page canvas and vice versa, so anything that cached canvas() (such as
    // FontManager::bindCanvas) must be re-bound afterwards. Falls back to a regular flush when
    // the refresh mode it was converted for no longer applies. Returns elapsed milliseconds.
    uint32_t commitSpeculative(bool countTowardsFullRefresh);

    // SD Card status & recovery
    bool     isSdMounted() const { return _sdMounted; }
    uint32_t getSdFreqHz() const;
    bool     remountSd(uint32_t maxFreqHz = kSdSpiFrequencyHz);
    bool     ensureDirectory(const char* path);

    // Touch polling (GT911 via M5Unified)
    TouchPointInfo pollTouch();
    // Keeps the touch state machine running during long background work. A tap completed while
    // pumping is remembered and returned by the next pollTouch().
    void pumpTouch();
    bool hasPendingTap() const { return _pendingTap; }
    bool isTouchDown() const;

    // Two-stage power saving tailored for M5Stack PaperS3
    bool enterTouchLightSleep(uint64_t maxDurationMs);
    [[noreturn]] void enterDeepSleepOrPowerOff();

    // Hardware telemetry
    static constexpr int32_t kChargingVoltageOffsetMv = 110; // Calibrated PaperS3 LGS4056H charge voltage rise
    int32_t      getBatteryVoltageMv() const;
    bool         isBatteryCharging() const;
    BatteryState getBatteryState() const;
    int32_t      getBatteryPercent() const;
    bool         isUsbOrCharging() const;
    uint32_t getFreePsramBytes() const;
    uint32_t getTotalPsramBytes() const;
    uint32_t getFreeHeapBytes() const;

private:
    void resetSdCardBus();
    bool initSdCard(uint32_t maxFreqHz = kSdSpiFrequencyHz);
    bool allocateCanvas(int32_t w, int32_t h);
    void noteDisplayRequested(bool fullRefresh);

    M5Canvas           _canvasA;     // The two canvases swap roles each time a prepared page is shown:
    M5Canvas           _canvasB;
    M5Canvas*          _page;        //   page canvas: always mirrors what was last sent to the screen
    M5Canvas*          _spare;       //   off-screen canvas for the page prepared ahead of time
    M5Canvas*          _drawTarget;  // _page, or _spare while preparing
    DisplayOrientation _orientation;
    int32_t            _width;
    int32_t            _height;
    bool               _sdMounted;
    uint32_t           _sdFreqHz;
    bool               _canvasAllocated;
    bool               _isGray8;
    uint8_t            _fullRefreshInterval;
    uint8_t            _partialRefreshCount;
    uint32_t           _lastTouchMs;
    FlushPerf          _lastFlushPerf;
    BeginPerf          _beginPerf;
    uint32_t           _lastDisplayAtUs = 0;
    uint32_t           _lastDisplayAtMs = 0;
    bool               _lastDisplayFull = false;
    bool               _specAllocated   = false;
    int32_t            _specPushedRows  = 0;     // rows of _specCanvas already in the panel buffer
    bool               _specPushFull    = false; // refresh mode those rows were converted for
    bool               _pendingTap      = false;
    int32_t            _pendingTapX     = 0;
    int32_t            _pendingTapY     = 0;
};

} // namespace vbook
