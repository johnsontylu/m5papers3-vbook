#include "HalPaperS3.h"
#include "UsbMassStorage.h"
#include <driver/gpio.h>
#if defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE
#include <driver/usb_serial_jtag.h>
#endif
#include <esp_heap_caps.h>
#include <esp_sleep.h>
#include <algorithm>
#include <utility>

#ifndef PAPERS3_SD_CS
#define PAPERS3_SD_CS 47
#endif
#ifndef PAPERS3_SD_SCK
#define PAPERS3_SD_SCK 39
#endif
#ifndef PAPERS3_SD_MOSI
#define PAPERS3_SD_MOSI 38
#endif
#ifndef PAPERS3_SD_MISO
#define PAPERS3_SD_MISO 40
#endif

namespace vbook {

HalPaperS3::HalPaperS3()
    : _canvasA(&M5.Display),
      _canvasB(&M5.Display),
      _page(&_canvasA),
      _spare(&_canvasB),
      _drawTarget(&_canvasA),
      _orientation(DisplayOrientation::Portrait),
      _width(540),
      _height(960),
      _sdMounted(false),
      _sdFreqHz(0),
      _canvasAllocated(false),
      _isGray8(false),
      _fullRefreshInterval(kDefaultFullRefreshInterval),
      _partialRefreshCount(0),
      _lastTouchMs(0) {}

HalPaperS3::~HalPaperS3() {
    if (_specAllocated) {
        _spare->deleteSprite();
        _specAllocated = false;
    }
    if (_canvasAllocated) {
        _page->deleteSprite();
        _canvasAllocated = false;
    }
}

bool HalPaperS3::begin(DisplayOrientation orientation) {
    const uint32_t beginStartMs = millis();
    auto cfg = M5.config();
    cfg.clear_display = false;
    cfg.output_power  = false;
    cfg.internal_imu  = false;
    cfg.internal_rtc  = true;
    cfg.internal_spk  = false;
    cfg.internal_mic  = false;
    M5.begin(cfg);
    const uint32_t m5DoneMs = millis();
    _beginPerf.m5Ms         = m5DoneMs - beginStartMs;

    // PaperS3 Panel_EPD epd_fastest = 6 frames (~220ms), zero black-flash, crisp B&W text
    M5.Display.setEpdMode(epd_mode_t::epd_fastest);
    // Screen updates are requested explicitly (flushCanvas / commitSpeculative), so a page can be
    // converted into the panel buffer ahead of time without being shown.
    M5.Display.setAutoDisplay(false);

    if (!setOrientation(orientation)) {
        Serial.println("[HalPaperS3] ERROR: Failed to allocate PSRAM framebuffer!");
        return false;
    }
    const uint32_t canvasDoneMs = millis();
    _beginPerf.canvasMs         = canvasDoneMs - m5DoneMs;

    _sdMounted = initSdCard();
    if (_sdMounted) {
        ensureDirectory("/books");
        ensureDirectory("/fonts");
        ensureDirectory("/.cache");
        Serial.println("[HalPaperS3] MicroSD mounted and directories verified.");
    } else {
        Serial.println("[HalPaperS3] MicroSD not detected; running in built-in demo / fallback mode.");
    }
    _beginPerf.sdMs = millis() - canvasDoneMs;

    Serial.printf("[HalPaperS3] Ready: %dx%d (gray8=%d) | PSRAM Free: %.2f MB / %.2f MB | Battery: %d%% (usb=%d)\n",
                  _width,
                  _height,
                  _isGray8 ? 1 : 0,
                  getFreePsramBytes() / (1024.0f * 1024.0f),
                  getTotalPsramBytes() / (1024.0f * 1024.0f),
                  getBatteryPercent(),
                  isUsbOrCharging() ? 1 : 0);
    return true;
}

bool HalPaperS3::remountSd(uint32_t maxFreqHz) {
    Serial.printf("[HalPaperS3] Remounting MicroSD (maxFreq=%lu MHz)...\n",
                  static_cast<unsigned long>(maxFreqHz / 1000000UL));
    SD.end();
    SPI.end();
    delay(80);
    _sdMounted = initSdCard(maxFreqHz);
    if (_sdMounted) {
        ensureDirectory("/books");
        ensureDirectory("/fonts");
        ensureDirectory("/.cache");
    }
    Serial.printf("[HalPaperS3] Remount result: %s\n", _sdMounted ? "OK" : "FAILED");
    return _sdMounted;
}

bool HalPaperS3::setOrientation(DisplayOrientation orientation) {
    _orientation = orientation;

    M5.Display.setRotation(0);
    const int32_t nativeW = M5.Display.width();
    const int32_t nativeH = M5.Display.height();

    if (orientation == DisplayOrientation::Landscape) {
        if (nativeW < nativeH) {
            M5.Display.setRotation(1);
        }
    } else {
        if (nativeW > nativeH) {
            M5.Display.setRotation(1);
        }
    }

    _width  = M5.Display.width();
    _height = M5.Display.height();

    if (_width <= 0 || _height <= 0) {
        _width  = (orientation == DisplayOrientation::Landscape) ? 960 : 540;
        _height = (orientation == DisplayOrientation::Landscape) ? 540 : 960;
    }

    return allocateCanvas(_width, _height);
}

bool HalPaperS3::allocateCanvas(int32_t w, int32_t h) {
    if (_specAllocated) {
        _spare->deleteSprite();
        _specAllocated = false;
    }
    if (_canvasAllocated) {
        _page->deleteSprite();
        _canvasAllocated = false;
        _isGray8         = false;
    }
    _page           = &_canvasA;
    _spare          = &_canvasB;
    _drawTarget     = _page;
    _specPushedRows = 0;

    _page->setPsram(true);
    // Native grayscale_8bit matches Panel_EPD::_write_depth directly -> zero RGB332 conversion overhead
    _page->setColorDepth(lgfx::color_depth_t::grayscale_8bit);
    if (_page->createSprite(w, h) != nullptr) {
        _canvasAllocated = true;
        _isGray8         = true;
        _page->fillSprite(TFT_WHITE);

        // Optional second canvas for the page prepared ahead of time (feature is off without it)
        _spare->setPsram(true);
        _spare->setColorDepth(lgfx::color_depth_t::grayscale_8bit);
        if (_spare->createSprite(w, h) != nullptr) {
            _specAllocated = true;
            _spare->fillSprite(TFT_WHITE);
        } else {
            Serial.println("[HalPaperS3] No PSRAM for the off-screen page canvas; next-page pre-render disabled.");
        }
        return true;
    }

    _page->setColorDepth(4);
    if (_page->createSprite(w, h) != nullptr) {
        _canvasAllocated = true;
        _isGray8         = false;
        _page->fillSprite(TFT_WHITE);
        return true;
    }

    return false;
}

void HalPaperS3::clearCanvas(uint16_t color) {
    if (_canvasAllocated) {
        _drawTarget->fillSprite(color);
    }
}

uint32_t HalPaperS3::flushCanvas(bool forceFullRefresh, bool countTowardsFullRefresh) {
    if (!_canvasAllocated) {
        return 0;
    }

    const uint32_t startMs = millis();

    bool doFullRefresh = forceFullRefresh;
    if (!doFullRefresh && countTowardsFullRefresh) {
        ++_partialRefreshCount;
        if (_partialRefreshCount >= _fullRefreshInterval) {
            doFullRefresh = true;
        }
    }

    if (doFullRefresh) {
        M5.Display.setEpdMode(epd_mode_t::epd_quality);
        _partialRefreshCount = 0;
    } else {
        // epd_fastest = 6 frames (~220ms), zero black-flash!
        M5.Display.setEpdMode(epd_mode_t::epd_fastest);
    }

    const uint32_t pushStartUs = micros();
    _page->pushSprite(0, 0);
    const uint32_t pushEndUs = micros();
    M5.Display.display(); // Hands the update request to the background EPD task
    noteDisplayRequested(doFullRefresh);
    _specPushedRows            = 0; // The panel buffer no longer holds a page prepared ahead of time
    _lastFlushPerf.pushUs      = pushEndUs - pushStartUs;
    _lastFlushPerf.displayUs   = _lastDisplayAtUs - pushEndUs;
    _lastFlushPerf.fullRefresh = doFullRefresh;

    // displayBusy() only reports that the EPD task's request queue is full; it does not wait for
    // the waveform, which keeps running in the background after this function returns.
    while (M5.Display.displayBusy()) {
        pumpTouch();
        delay(5);
    }

    if (doFullRefresh) {
        M5.Display.setEpdMode(epd_mode_t::epd_fastest);
    }

    return millis() - startMs;
}

void HalPaperS3::noteDisplayRequested(bool fullRefresh) {
    _lastDisplayAtUs = micros();
    _lastDisplayAtMs = millis();
    _lastDisplayFull = fullRefresh;
}

uint32_t HalPaperS3::waitDisplayIdle() {
    M5.Display.waitDisplay();
    return micros() - _lastDisplayAtUs;
}

bool HalPaperS3::isDisplaySettled() const {
    const uint32_t settleMs = _lastDisplayFull ? kDisplaySettleFullMs : kDisplaySettleFastMs;
    return (millis() - _lastDisplayAtMs) >= settleMs;
}

void HalPaperS3::beginSpeculativeDraw() {
    if (_specAllocated) {
        _drawTarget     = _spare;
        _specPushedRows = 0; // New content: anything converted earlier is stale
    }
}

void HalPaperS3::endSpeculativeDraw() {
    _drawTarget = _page;
}

bool HalPaperS3::pushSpeculativeBand() {
    if (!_specAllocated) {
        return false;
    }
    if (_specPushedRows >= _height) {
        return true;
    }
    if (_specPushedRows == 0) {
        // Convert for the refresh mode that the next counted page turn will use
        _specPushFull = (_partialRefreshCount + 1 >= _fullRefreshInterval);
    }

    const int32_t bandRows = std::min<int32_t>((_height + kSpeculativeBands - 1) / kSpeculativeBands,
                                               _height - _specPushedRows);
    M5.Display.setEpdMode(_specPushFull ? epd_mode_t::epd_quality : epd_mode_t::epd_fastest);
    M5.Display.setClipRect(0, _specPushedRows, _width, bandRows);
    _spare->pushSprite(0, 0); // Auto-display is off: fills the panel buffer, shows nothing
    M5.Display.clearClipRect();
    M5.Display.setEpdMode(epd_mode_t::epd_fastest);
    _specPushedRows += bandRows;
    return _specPushedRows >= _height;
}

uint32_t HalPaperS3::commitSpeculative(bool countTowardsFullRefresh) {
    if (!_canvasAllocated || !_specAllocated) {
        return 0;
    }
    const uint32_t startMs     = millis();
    const uint32_t pushStartUs = micros();
    while (_specPushedRows < _height) {
        pushSpeculativeBand();
    }
    const uint32_t pushEndUs = micros();

    // The prepared canvas becomes the page canvas (it is what the screen is about to show); the
    // old page canvas becomes the off-screen one. Nothing is copied.
    std::swap(_page, _spare);
    _drawTarget     = _page;
    _specPushedRows = 0;

    const bool wantFull = countTowardsFullRefresh && (_partialRefreshCount + 1 >= _fullRefreshInterval);
    if (wantFull != _specPushFull) {
        // Converted for the other refresh mode: show the page through the regular path instead.
        flushCanvas(false, countTowardsFullRefresh);
        return millis() - startMs;
    }

    M5.Display.setEpdMode(wantFull ? epd_mode_t::epd_quality : epd_mode_t::epd_fastest);
    M5.Display.display(); // The panel buffer already holds this page: just start the refresh
    noteDisplayRequested(wantFull);
    if (wantFull) {
        _partialRefreshCount = 0;
        M5.Display.setEpdMode(epd_mode_t::epd_fastest);
    } else if (countTowardsFullRefresh) {
        ++_partialRefreshCount;
    }

    _lastFlushPerf.pushUs      = pushEndUs - pushStartUs;
    _lastFlushPerf.displayUs   = _lastDisplayAtUs - pushEndUs;
    _lastFlushPerf.fullRefresh = wantFull;
    return millis() - startMs;
}

void HalPaperS3::resetSdCardBus() {
    SPI.end();
    pinMode(PAPERS3_SD_CS, OUTPUT);
    digitalWrite(PAPERS3_SD_CS, HIGH);
    pinMode(PAPERS3_SD_MISO, INPUT_PULLUP);
    delay(20);

    // Pass -1 for SS so SPI peripheral never fights SD.h software CS control on GPIO 47!
    SPI.begin(PAPERS3_SD_SCK, PAPERS3_SD_MISO, PAPERS3_SD_MOSI, -1);
    pinMode(PAPERS3_SD_CS, OUTPUT);
    digitalWrite(PAPERS3_SD_CS, HIGH);

    // Full SD SPI Hard-Unwedge Sequence:
    // Recovers cards wedged mid-CMD24 (waiting for 512B+2B CRC), mid-CMD25, mid-CMD18,
    // or holding MISO LOW during NAND internal erase — without physical card removal!
    SPI.beginTransaction(SPISettings(400000, MSBFIRST, SPI_MODE0));

    // 1. Flush any partial CMD24/CMD25 data block while CS is LOW (0xFD Stop-Tran + 540 x 0xFF)
    digitalWrite(PAPERS3_SD_CS, LOW);
    SPI.transfer(0xFD); // Stop-Tran token for CMD25 (harmless dummy byte in other states)
    for (int i = 0; i < 540; ++i) {
        SPI.transfer(0xFF);
    }
    // Wait up to 1000ms for internal flash programming busy (MISO==0x00) to finish
    const uint32_t busyStart = millis();
    while ((millis() - busyStart) < 1000) {
        if (SPI.transfer(0xFF) == 0xFF) {
            break;
        }
        delay(2);
    }
    digitalWrite(PAPERS3_SD_CS, HIGH);

    // 2. 160 dummy clocks with CS HIGH (SD SPI spec minimum >= 74 clocks)
    for (int i = 0; i < 20; ++i) {
        SPI.transfer(0xFF);
    }

    // 3. Send CMD12 (STOP_TRANSMISSION) to abort any wedged CMD18 multi-sector read
    digitalWrite(PAPERS3_SD_CS, LOW);
    SPI.transfer(0x4C); // CMD12
    SPI.transfer(0x00);
    SPI.transfer(0x00);
    SPI.transfer(0x00);
    SPI.transfer(0x00);
    SPI.transfer(0x61); // Valid CRC7 for CMD12
    const uint32_t stopStart = millis();
    for (int i = 0; i < 32; ++i) {
        SPI.transfer(0xFF);
    }
    while ((millis() - stopStart) < 500) {
        if (SPI.transfer(0xFF) == 0xFF) {
            break;
        }
        delay(2);
    }
    digitalWrite(PAPERS3_SD_CS, HIGH);
    for (int i = 0; i < 10; ++i) {
        SPI.transfer(0xFF);
    }

    // 4. Retry CMD0 (GO_IDLE_STATE) up to 5 times until card responds R1 = 0x01 (SPI IDLE)
    bool idleOk = false;
    for (int tries = 0; tries < 5 && !idleOk; ++tries) {
        digitalWrite(PAPERS3_SD_CS, LOW);
        SPI.transfer(0x40); // CMD0
        SPI.transfer(0x00);
        SPI.transfer(0x00);
        SPI.transfer(0x00);
        SPI.transfer(0x00);
        SPI.transfer(0x95); // Valid CRC7 for CMD0
        for (int r = 0; r < 16; ++r) {
            const uint8_t resp = SPI.transfer(0xFF);
            if (resp == 0x01) {
                idleOk = true;
                break;
            }
        }
        digitalWrite(PAPERS3_SD_CS, HIGH);
        for (int i = 0; i < 10; ++i) {
            SPI.transfer(0xFF);
        }
        if (!idleOk) {
            delay(40);
        }
    }

    SPI.endTransaction();
    Serial.printf("[HalPaperS3] SD SPI bus hard-reset complete (CMD0=%s).\n", idleOk ? "IDLE(0x01)" : "no-resp");
    delay(20);
}

bool HalPaperS3::initSdCard(uint32_t maxFreqHz) {
    // Allow up to 10 concurrent open files (TTF + EPUB + index + progress + dir scan)
    const uint32_t f0             = (maxFreqHz > 0) ? maxFreqHz : kSdSpiFrequencyHz;
    const uint32_t f1             = std::min<uint32_t>(f0, 2000000);
    const uint32_t f2             = std::min<uint32_t>(f1, 1000000);
    const uint32_t freqAttempts[3] = {f0, f1, f2};
    for (int attempt = 0; attempt < 3; ++attempt) {
        resetSdCardBus();
        if (SD.begin(PAPERS3_SD_CS, SPI, freqAttempts[attempt], "/sd", 10)) {
            if (SD.cardType() != CARD_NONE) {
                _sdFreqHz = SD.getFrequency();
                if (_sdFreqHz == 0) {
                    _sdFreqHz = freqAttempts[attempt];
                }
                Serial.printf("[HalPaperS3] SD mounted at %lu MHz (attempt %d, size=%llu MB).\n",
                              static_cast<unsigned long>(_sdFreqHz / 1000000UL),
                              attempt + 1,
                              static_cast<unsigned long long>(SD.cardSize() / (1024ULL * 1024ULL)));
                return true;
            }
            SD.end();
        }
        delay(80);
    }

    _sdFreqHz = 0;
    return false;
}

uint32_t HalPaperS3::getSdFreqHz() const {
    if (!_sdMounted) {
        return 0;
    }
    const uint32_t live = SD.getFrequency();
    return (live > 0) ? live : _sdFreqHz;
}

bool HalPaperS3::ensureDirectory(const char* path) {
    if (!_sdMounted || !path) {
        return false;
    }
    if (SD.exists(path)) {
        File f = SD.open(path);
        if (f) {
            const bool isDir = f.isDirectory();
            const size_t sz  = isDir ? 0 : f.size();
            f.close();
            if (isDir) {
                return true;
            }
            // Self-heal: a regular file is occupying a required system directory path (e.g. /.cache)
            Serial.printf("[HalPaperS3] WARN: '%s' is a regular file (%u bytes), not a directory; recreating...\n",
                          path,
                          static_cast<unsigned>(sz));
            SD.remove(path);
            SD.sync();
            vTaskDelay(15);
        }
    }
    const bool ok = SD.mkdir(path);
    if (ok) {
        SD.sync();
    }
    return ok;
}

void HalPaperS3::pumpTouch() {
    M5.update();
    if (!M5.Touch.isEnabled()) {
        return;
    }
    const auto detail = M5.Touch.getDetail();
    if (detail.wasReleased()) {
        _pendingTap  = true;
        _pendingTapX = detail.x;
        _pendingTapY = detail.y;
    }
}

bool HalPaperS3::isTouchDown() const {
    return M5.Touch.isEnabled() && M5.Touch.getCount() > 0;
}

TouchPointInfo HalPaperS3::pollTouch() {
    M5.update();
    TouchPointInfo info{};

    if (!M5.Touch.isEnabled()) {
        return info;
    }

    const auto detail = M5.Touch.getDetail();
    int32_t tapX = 0;
    int32_t tapY = 0;
    if (detail.wasReleased()) {
        tapX        = detail.x;
        tapY        = detail.y;
        _pendingTap = false;
    } else if (_pendingTap) {
        // A tap that completed while pumpTouch() was keeping the state machine running
        tapX        = _pendingTapX;
        tapY        = _pendingTapY;
        _pendingTap = false;
    } else {
        return info;
    }

    const uint32_t now = millis();
    if (now - _lastTouchMs < 180) {
        return info;
    }
    _lastTouchMs = now;

    info.tapped = true;
    info.x      = tapX;
    info.y      = tapY;

    if (info.y < kTopBarHeight) {
        info.action = TouchAction::TopBar;
    } else if (info.y >= (_height - kBottomBarHeight)) {
        info.action = TouchAction::BottomBar;
    } else if (info.x < (_width / 3)) {
        info.action = TouchAction::NextPage;
    } else if (info.x > (_width * 2 / 3)) {
        info.action = TouchAction::PrevPage;
    } else {
        info.action = TouchAction::CenterMenu;
    }

    return info;
}

bool HalPaperS3::enterTouchLightSleep(uint64_t maxDurationMs) {
    if (maxDurationMs == 0) {
        return false;
    }
    Serial.printf("[HalPaperS3] Entering touch-wake Light Sleep (max %llu ms)...\n",
                  static_cast<unsigned long long>(maxDurationMs));
    Serial.flush();

    // Cleanly unmount SD & latch CS HIGH before Light Sleep so SPI power-down never wedges the SD card!
    if (_sdMounted) {
        SD.end();
        _sdMounted = false;
    }
    SPI.end();
    pinMode(PAPERS3_SD_CS, OUTPUT);
    digitalWrite(PAPERS3_SD_CS, HIGH);
    gpio_hold_en(static_cast<gpio_num_t>(PAPERS3_SD_CS));

    M5.Power.lightSleep(maxDurationMs * 1000ULL, true);

    gpio_hold_dis(static_cast<gpio_num_t>(PAPERS3_SD_CS));
    delay(30);

    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    Serial.printf("[HalPaperS3] Woke from Light Sleep (cause=%d)\n", static_cast<int>(cause));
    return (cause != ESP_SLEEP_WAKEUP_TIMER);
}

void HalPaperS3::enterDeepSleepOrPowerOff() {
    Serial.println("[HalPaperS3] Entering zero-power Deep Sleep / Power-Off...");
    Serial.flush();

    M5.Display.waitDisplay();
    delay(50);

    M5.Power.powerOff();

    delay(100);
    M5.Power.deepSleep(m5::Power_Class::sleep_no_timer, false);

    while (true) {
        delay(1000);
    }
}

namespace {

// Piecewise-linear 1S 3.7V Li-Po OCV -> SoC table (millivolts -> percent)
int32_t voltageMvToPercent(int32_t mv) {
    struct Point {
        int32_t mv;
        int32_t pct;
    };
    static constexpr Point kCurve[] = {
        {3300,   0},
        {3500,   5},
        {3620,  15},
        {3700,  30},
        {3780,  50},
        {3870,  70},
        {3980,  85},
        {4080,  95},
        {4180, 100},
    };
    static constexpr size_t kCount = sizeof(kCurve) / sizeof(kCurve[0]);

    if (mv <= kCurve[0].mv) {
        return 0;
    }
    if (mv >= kCurve[kCount - 1].mv) {
        return 100;
    }
    for (size_t i = 1; i < kCount; ++i) {
        if (mv <= kCurve[i].mv) {
            const int32_t dMv  = kCurve[i].mv - kCurve[i - 1].mv;
            const int32_t dPct = kCurve[i].pct - kCurve[i - 1].pct;
            return kCurve[i - 1].pct + ((mv - kCurve[i - 1].mv) * dPct + dMv / 2) / dMv;
        }
    }
    return 100;
}

} // namespace

int32_t HalPaperS3::getBatteryVoltageMv() const {
    // Take 8 ADC readings and drop min/max to filter EPD switching noise
    int32_t sum = 0;
    int32_t lo  = 10000;
    int32_t hi  = 0;
    for (int i = 0; i < 8; ++i) {
        const int32_t v = M5.Power.getBatteryVoltage();
        sum += v;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    return (sum - lo - hi) / 6;
}

bool HalPaperS3::isBatteryCharging() const {
    return M5.Power.isCharging() == m5::Power_Class::is_charging_t::is_charging;
}

BatteryState HalPaperS3::getBatteryState() const {
    if (isBatteryCharging()) {
        return BatteryState::Charging;
    }
    if (isUsbOrCharging() && getBatteryVoltageMv() >= 4100) {
        return BatteryState::Full;
    }
    return BatteryState::Discharging;
}

int32_t HalPaperS3::getBatteryPercent() const {
    const int32_t mv = getBatteryVoltageMv();
    if (mv <= 0) {
        int32_t fallback = M5.Power.getBatteryLevel();
        return (fallback < 0) ? 0 : (fallback > 100 ? 100 : fallback);
    }

    if (isBatteryCharging()) {
        // Compensate LGS4056H charging voltage rise and cap at 99% while CHG_STAT is still active
        int32_t pct = voltageMvToPercent(mv - kChargingVoltageOffsetMv);
        if (pct > 99) {
            pct = 99;
        }
        return pct;
    }

    if (isUsbOrCharging() && mv >= 4100) {
        return 100;
    }

    return voltageMvToPercent(mv);
}

bool HalPaperS3::isUsbOrCharging() const {
    if (M5.Power.isCharging() == m5::Power_Class::is_charging_t::is_charging) {
        return true;
    }
#if defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE
#if defined(SOC_USB_SERIAL_JTAG_SUPPORTED) && SOC_USB_SERIAL_JTAG_SUPPORTED
    if (usb_serial_jtag_is_connected()) {
        return true;
    }
#endif
#else
    if (UsbMassStorage::isUsbHostActive()) {
        return true;
    }
#endif
    return false;
}

uint32_t HalPaperS3::getFreePsramBytes() const {
    return ESP.getFreePsram();
}

uint32_t HalPaperS3::getTotalPsramBytes() const {
    return ESP.getPsramSize();
}

uint32_t HalPaperS3::getFreeHeapBytes() const {
    return ESP.getFreeHeap();
}

} // namespace vbook
