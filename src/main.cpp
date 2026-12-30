// Project V-Book: M5Stack PaperS3 Traditional Chinese Vertical E-Book Reader (V3.2 Fast & Rock-Solid)
// Key Optimizations in V3.2:
//  - Native grayscale_8bit PSRAM canvas + direct-memory glyph blitting (~15x faster)
//  - 8KB Read-Ahead BufferedSdFile for FreeType 20MB CJK TTF streaming
//  - epd_fastest (6 frames ~220ms, zero black flash) for snappy UI & page turns
//  - Deferred reflow in settings overlay: tapping font size/spacing/font updates menu in ~220ms
//    and applies page reflow once upon closing overlay
//  - Safe SD remount lifecycle: releases open TTF SD handle BEFORE SD.end() to prevent VFS corruption

#include "HalPaperS3.h"
#include "FontManager.h"
#include "VerticalLayoutEngine.h"
#include "EpubStreamReader.h"
#include "SettingsStore.h"
#include "WifiTransferServer.h"
#include "UsbMassStorage.h"
#include "ReaderUi.h"
#include "SdLogger.h"

#include <Arduino.h>
#include <SD.h>
#include <sd_diskio.h>
#include <esp_heap_caps.h>
#include <esp_rom_sys.h>
#include <esp_system.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace vbook;

namespace {

constexpr const char* kFirmwareVersion          = "V3.25";
constexpr const char* kFirmwareAuthor           = "github.com/johnsontylu";
constexpr uint32_t    kLightSleepIdleThresholdMs = 120000;
constexpr uint32_t    kUsbPromptTimeoutMs        = 3000;
constexpr uint32_t    kUsbUnplugAutoExitMs       = 600;
constexpr uint32_t    kBatteryStatePollMs        = 1500;  // Detect plug/unplug/charge-full transitions promptly
constexpr uint32_t    kChargingPctPollMs         = 60000; // Periodic charging % bar update while sitting on desk

HalPaperS3           g_hal;
FontManager          g_fonts;
VerticalLayoutEngine g_layout;
EpubStreamReader     g_reader;
SettingsStore        g_store;
WifiTransferServer   g_wifi;
UsbMassStorage       g_usbMsc;
ReaderUi             g_ui;

ReaderSettings                 g_settings;
uint8_t                        g_textDirection = 0; // TextDirection of the open book (per-book, persisted)
UiMode                         g_uiMode            = UiMode::Reading;
bool                           g_layoutDirty            = false; // Deferred reflow when closing settings overlay
bool                           g_reloadChOnClose        = false; // Deferred chapter reload when toggling SC->TC
bool                           g_fontFullRefreshPending = false; // Force epd_quality refresh after switching font
std::vector<uint32_t>          g_pageOffsets;
size_t                         g_currentPage      = 0;
uint32_t                       g_lastRenderTimeMs = 0;
uint32_t                       g_lastLayoutTimeMs = 0;
uint32_t                       g_lastActivityMs   = 0;
BatteryState                   g_lastBatteryState = BatteryState::Discharging;
int32_t                        g_lastBatteryPct   = -1;
uint32_t                       g_lastBatPollMs    = 0;
uint32_t                       g_lastChgPctPollMs = 0;

// Per-stage timing of the most recent reading-page render (reported over USB serial as [PERF])
struct PagePerf {
    uint32_t clearUs      = 0; // blank the canvas
    uint32_t layoutUs     = 0; // vertical layout + glyph blits
    uint32_t chromeUs     = 0; // top/bottom status bars
    uint32_t glyphLookups = 0;
    uint32_t glyphMisses  = 0; // glyphs FreeType had to rasterize (not in the PSRAM glyph cache)
    uint32_t glyphMissUs  = 0;
    uint32_t sdSectors    = 0; // 512-byte font-file sectors read from SD for those misses
    uint32_t sdSeekUs     = 0;
    uint32_t sdReadUs     = 0;
};
PagePerf g_pagePerf;

// Timeline of the last boot (milliseconds since app start) and of the book resume inside it.
// Logged once to the SD log as "[BOOT] perf ..." and printed by the serial 'S' command.
struct BootPerf {
    uint32_t setupMs   = 0; // setup() entered
    uint32_t halMs     = 0; // display/touch/SD ready
    uint32_t fontMs    = 0; // font ready
    uint32_t shownMs   = 0; // first screen handed to the display
    uint32_t postMs    = 0; // font list + directory inventories done (after the first screen)
    uint32_t openMs    = 0; // durations inside the book resume:
    uint32_t chapterMs = 0;
    uint32_t paginateMs = 0;
    uint32_t renderMs  = 0;
    uint32_t fontLoadMs   = 0; // font file load
    uint32_t glyphLookups = 0; // first page: glyphs drawn / rasterized / time / SD sectors read
    uint32_t glyphMisses  = 0;
    uint32_t glyphMissMs  = 0;
    uint32_t sdSectors    = 0;
    bool     resumedBook = false;
};
BootPerf    g_bootPerf;
std::string g_bootPerfLine;

// The page after the current one, prepared ahead of time while the reader is idle
// (see serviceSpeculativeNextPage). `rendered` means the HAL's off-screen canvas holds exactly
// the page identified by the other fields.
struct SpeculativePage {
    bool        rendered    = false;
    size_t      chapter     = 0;
    size_t      page        = 0;
    uint32_t    startOffset = 0;
    uint32_t    epoch       = 0;       // g_renderEpoch when it was drawn
    const char* text        = nullptr; // chapter buffer it was drawn from
    size_t      textLen     = 0;
    std::string fontPath;
    uint16_t    fontSize    = 0;
    uint8_t     textDirection = 0;
    uint32_t    renderMs    = 0;       // time spent drawing it in the background
    uint32_t    pushUs      = 0;       // time spent converting it into the panel buffer
    PagePerf    perf;
};
SpeculativePage g_spec;
uint32_t        g_renderEpoch       = 0; // Bumped whenever page boundaries or chapter text may change
uint32_t        g_specLastPumpMs    = 0;
bool            g_specBlocked       = false; // Do not retry this page in the background (font SD error)
size_t          g_specBlockedPage   = 0;
uint32_t        g_specBlockedEpoch  = 0;
bool            g_lastTurnPrepared  = false; // Diagnostics: last page was shown through the prepared path

std::vector<BookshelfItemView> g_shelfBooks;
std::string                    g_shelfDir      = "/books"; // "/books" or 1-level "/books/<collection>"
size_t                         g_shelfPage     = 0;
size_t                         g_shelfRootPage = 0; // Remembered page index at /books root
size_t                         g_tocPage       = 0;
std::string                    g_shelfNotice;
JumpModalState                 g_jumpState;

// USB Mass Storage prompt & Option-3 Smart Return state
using BookFingerprint = std::pair<std::string, uint32_t>;
UiMode                       g_prevModeBeforeUsb        = UiMode::Reading;
UiMode                       g_prevModeBeforeAbout      = UiMode::Reading;
UiMode                       g_prevModeBeforeFontPicker = UiMode::Reading;
AboutInfo                    g_lastAboutInfo;
size_t                       g_fontPickerPage           = 0;
std::string                  g_fontPickerNotice;
uint32_t                     g_usbPromptStartMs     = 0;
uint32_t                     g_usbCardSizeMb        = 0;
bool                         g_usbHostEjectedShown      = false;
uint32_t                     g_usbHostLostSinceMs       = 0;
uint32_t                     g_usbSuppressPromptUntilMs = 0;
bool                         g_usbSavedWasReading       = false;
std::string                  g_usbSavedBookPath;
std::vector<BookFingerprint> g_usbPreBooksSnapshot;

VerticalLayoutConfig buildLayoutConfig() {
    VerticalLayoutConfig cfg;
    cfg.screenWidth          = g_hal.width();
    cfg.screenHeight         = g_hal.height();
    cfg.marginTop            = HalPaperS3::kTopBarHeight + 14;
    cfg.marginBottom         = HalPaperS3::kBottomBarHeight + 14;
    cfg.marginLeft           = 24;
    cfg.marginRight          = 28;
    cfg.fontSize             = g_fonts.getEffectiveCellSize();
    cfg.charSpacing          = 4;
    cfg.lineSpacing          = g_settings.getLineSpacingPx();
    cfg.paragraphIndentChars = 2;
    cfg.enablePunctCentering = true;
    cfg.enableKinsoku        = true;
    cfg.scToTcMode           = static_cast<uint8_t>(g_settings.scToTcMode);
    cfg.textDirection        = static_cast<TextDirection>(g_textDirection);
    return cfg;
}

size_t findPageForByteOffset(uint32_t targetOffset) {
    if (g_pageOffsets.empty()) {
        return 0;
    }
    size_t matched = 0;
    for (size_t i = 0; i < g_pageOffsets.size(); ++i) {
        if (g_pageOffsets[i] <= targetOffset) {
            matched = i;
        } else {
            break;
        }
    }
    return matched;
}

uint32_t getCurrentByteOffset() {
    if (g_pageOffsets.empty() || g_currentPage >= g_pageOffsets.size()) {
        return 0;
    }
    return g_pageOffsets[g_currentPage];
}

bool isReadingBookOpen() {
    return g_uiMode == UiMode::Reading && g_reader.isOpen() && !g_pageOffsets.empty();
}

void saveActiveReadingProgress() {
    if (!g_reader.isOpen()) {
        return;
    }
    BookProgress prog;
    prog.chapterIndex  = static_cast<uint32_t>(g_reader.getCurrentChapterIndex());
    prog.byteOffset    = getCurrentByteOffset();
    prog.totalChapters = static_cast<uint32_t>(std::max<size_t>(1, g_reader.getChapterCount()));
    prog.layoutMode       = g_textDirection;
    prog.fontSize         = g_settings.fontSize;
    prog.lineSpacingLevel = g_settings.lineSpacingLevel;
    prog.fontPath         = g_fonts.getCurrentFontPath();
    prog.valid            = true;
    g_store.saveBookProgress(g_hal.isSdMounted(), g_reader.getBookPath(), prog);
}

// Safely remounts the SD card: suspends the font's card access first, restores it afterwards.
// rescanFonts=false skips re-listing /fonts (waking from light sleep: the card was not touched).
bool safeRemountSdAndRestoreFont(bool rescanFonts = true) {
    const uint32_t t0 = millis();
    SdLogger::instance().setSdReady(false);
    g_fonts.releaseSdHandle();
    const bool ok = g_hal.remountSd();
    const uint32_t t1 = millis();
    SdLogger::instance().setSdReady(ok);
    if (rescanFonts || !ok) {
        g_fonts.scanAvailableFonts(ok, "/fonts");
    }
    const uint32_t t2 = millis();
    g_fonts.loadPreferredOrFallback(g_settings.fontPath, ok);
    const uint32_t t3 = millis();
    if (ok && g_fonts.getCurrentFontPath() != g_settings.fontPath) {
        g_settings.fontPath = g_fonts.getCurrentFontPath();
        g_store.saveSettings(g_settings);
    }
    VBOOK_LOGI("SD",
               "Remount %s | activeFont='%s' (%u opts)",
               ok ? "OK" : "FAILED",
               g_fonts.getCurrentFontPath().c_str(),
               static_cast<unsigned>(g_fonts.getAvailableFonts().size()));
    Serial.printf("[WAKE] remount=%lu scan=%lu font=%lu log=%lu total=%lu ms\n",
                  static_cast<unsigned long>(t1 - t0),
                  static_cast<unsigned long>(t2 - t1),
                  static_cast<unsigned long>(t3 - t2),
                  static_cast<unsigned long>(millis() - t3),
                  static_cast<unsigned long>(millis() - t0));
    return ok;
}

void rebuildChapterPagination(uint32_t preserveOffset = 0, bool usePreserveOffset = false) {
    ++g_renderEpoch; // Any page prepared ahead of time is no longer valid
    const VerticalLayoutConfig cfg = buildLayoutConfig();
    g_layout.setConfig(cfg);
    const uint32_t layoutHash = cfg.computeHash();

    g_pageOffsets.clear();
    const uint32_t t0 = millis();
    const bool cacheHit =
        g_reader.loadPageIndexCache(layoutHash, g_reader.getCurrentChapterIndex(), g_pageOffsets);
    if (!cacheHit) {
        g_pageOffsets = g_layout.paginateAll(g_reader.getChapterText(), g_reader.getChapterTextLength());
        g_reader.savePageIndexCache(layoutHash, g_reader.getCurrentChapterIndex(), g_pageOffsets);
    }
    const uint32_t elapsed = millis() - t0;

    if (usePreserveOffset) {
        g_currentPage = findPageForByteOffset(preserveOffset);
    } else if (g_currentPage >= g_pageOffsets.size()) {
        g_currentPage = g_pageOffsets.empty() ? 0 : (g_pageOffsets.size() - 1);
    }

    Serial.printf("[V-Book] Chapter %u paginated: %u pages in %lu ms (cache %s)\n",
                  static_cast<unsigned>(g_reader.getCurrentChapterIndex() + 1),
                  static_cast<unsigned>(g_pageOffsets.size()),
                  static_cast<unsigned long>(elapsed),
                  cacheHit ? "HIT" : "MISS");
}

// Draws page `pageIndex` of the current chapter (text + status bars) into g_hal.canvas().
// Returns false when abortFn stopped it early (the canvas then holds an incomplete page).
bool drawReadingPage(size_t pageIndex,
                     bool preRendered,
                     PagePerf& perf,
                     uint32_t* outLayoutMs,
                     VerticalLayoutEngine::AbortFn abortFn = nullptr) {
    const uint32_t tStart  = millis();
    const uint32_t clearT0 = micros();
    g_hal.clearCanvas(TFT_WHITE);
    const uint32_t layoutT0 = micros();
    g_fonts.takeGlyphStats(); // Reset glyph cache counters for this page

    bool aborted = false;
    if (pageIndex < g_pageOffsets.size()) {
        const PageLayoutResult result = g_layout.layoutPage(
            g_reader.getChapterText(),
            g_reader.getChapterTextLength(),
            g_pageOffsets[pageIndex],
            &g_fonts,
            false,
            abortFn,
            nullptr);
        aborted = result.aborted;
    }
    const uint32_t chromeT0 = micros();

    const uint32_t layoutMs = millis() - tStart;
    if (!aborted) {
        g_ui.drawReadingChrome(g_hal, g_fonts, g_reader, pageIndex, g_pageOffsets.size(), layoutMs, preRendered);
    }
    const uint32_t chromeT1 = micros();

    const FontManager::GlyphStats glyphStats = g_fonts.takeGlyphStats();
    perf.clearUs      = layoutT0 - clearT0;
    perf.layoutUs     = chromeT0 - layoutT0;
    perf.chromeUs     = chromeT1 - chromeT0;
    perf.glyphLookups = glyphStats.lookups;
    perf.glyphMisses  = glyphStats.misses;
    perf.glyphMissUs  = glyphStats.missUs;
    perf.sdSectors    = glyphStats.sdSectors;
    perf.sdSeekUs     = glyphStats.sdSeekUs;
    perf.sdReadUs     = glyphStats.sdReadUs;

    if (outLayoutMs) {
        *outLayoutMs = layoutMs;
    }
    return !aborted;
}

void drawReadingPageToCanvas(uint32_t* outLayoutMs = nullptr) {
    drawReadingPage(g_currentPage, false, g_pagePerf, outLayoutMs);
}

void renderCurrentReadingPage(bool forceFullRefresh = false, bool countPageTurn = true) {
    g_uiMode           = UiMode::Reading;
    g_layoutDirty      = false;
    g_lastTurnPrepared = false;
    if (g_fontFullRefreshPending) {
        forceFullRefresh         = true;
        g_fontFullRefreshPending = false;
    }

    uint32_t layoutMs = 0;
    drawReadingPageToCanvas(&layoutMs);

    // If the SD TTF stream hit an I/O fault mid-page, safely reset & remount SD once and re-render!
    if (g_fonts.hasSdIoError()) {
        Serial.println("[V-Book] Font SD I/O error detected; attempting safe SD recovery...");
        if (safeRemountSdAndRestoreFont() && g_fonts.isUsingTtf()) {
            drawReadingPageToCanvas(&layoutMs);
        }
    }

    const uint32_t flushMs = g_hal.flushCanvas(forceFullRefresh, countPageTurn);
    g_lastLayoutTimeMs     = layoutMs;
    g_lastRenderTimeMs     = layoutMs + flushMs;
    g_lastBatteryState     = g_hal.getBatteryState();
    g_lastBatteryPct       = g_hal.getBatteryPercent();

    const uint32_t saveStartUs = micros();
    saveActiveReadingProgress();
    const uint32_t saveUs = micros() - saveStartUs;

    Serial.printf("[V-Book] Page %u/%u (Ch.%u/%u) | Layout: %lu ms | EPD: %lu ms | PSRAM Free: %.2f MB\n",
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()),
                  static_cast<unsigned>(g_reader.getCurrentChapterIndex() + 1),
                  static_cast<unsigned>(g_reader.getChapterCount()),
                  static_cast<unsigned long>(layoutMs),
                  static_cast<unsigned long>(flushMs),
                  static_cast<double>(g_hal.getFreePsramBytes()) / (1024.0 * 1024.0));

    const HalPaperS3::FlushPerf& flushPerf = g_hal.getLastFlushPerf();
    Serial.printf("[PERF] path=direct page=%u/%u ch=%u clear=%.1f layout=%.1f chrome=%.1f push=%.1f disp=%.1f save=%.1f ms"
                  " | glyphs=%lu miss=%lu missMs=%.1f sdSectors=%lu sdSeek=%.1f sdRead=%.1f | full=%d\n",
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()),
                  static_cast<unsigned>(g_reader.getCurrentChapterIndex() + 1),
                  g_pagePerf.clearUs / 1000.0,
                  g_pagePerf.layoutUs / 1000.0,
                  g_pagePerf.chromeUs / 1000.0,
                  flushPerf.pushUs / 1000.0,
                  flushPerf.displayUs / 1000.0,
                  saveUs / 1000.0,
                  static_cast<unsigned long>(g_pagePerf.glyphLookups),
                  static_cast<unsigned long>(g_pagePerf.glyphMisses),
                  g_pagePerf.glyphMissUs / 1000.0,
                  static_cast<unsigned long>(g_pagePerf.sdSectors),
                  g_pagePerf.sdSeekUs / 1000.0,
                  g_pagePerf.sdReadUs / 1000.0,
                  flushPerf.fullRefresh ? 1 : 0);
}

// ---------------------------------------------------------------------------------------------
// Next page prepared ahead of time
//
// While the reader looks at a page, the following page of the same chapter is drawn into the
// HAL's off-screen canvas and converted into the panel buffer without being shown. Turning to it
// then only has to start the EPD refresh. Everything else (previous page, jumps, chapter
// boundaries, turning before the preparation has finished) goes through
// renderCurrentReadingPage() exactly as before.
// ---------------------------------------------------------------------------------------------

// True when the off-screen canvas holds exactly the page that follows the current one.
bool speculativeMatchesNextPage() {
    const size_t target = g_currentPage + 1;
    return g_spec.rendered &&
           target < g_pageOffsets.size() &&
           g_spec.page == target &&
           g_spec.chapter == g_reader.getCurrentChapterIndex() &&
           g_spec.startOffset == g_pageOffsets[target] &&
           g_spec.epoch == g_renderEpoch &&
           g_spec.text == g_reader.getChapterText() &&
           g_spec.textLen == g_reader.getChapterTextLength() &&
           g_spec.fontSize == g_fonts.getFontSize() &&
           g_spec.textDirection == g_textDirection &&
           g_spec.fontPath == g_fonts.getCurrentFontPath();
}

// Polled after every glyph of a background render: keeps the touch state machine running and
// stops the render as soon as the reader taps the screen (or a serial command arrives).
bool speculativeAbortRequested(void*) {
    const uint32_t now = millis();
    if (now - g_specLastPumpMs >= 8) {
        g_hal.pumpTouch();
        g_specLastPumpMs = millis();
    }
    return g_hal.hasPendingTap() || Serial.available() > 0;
}

void renderSpeculativeNextPage() {
    const size_t target = g_currentPage + 1;
    g_spec.rendered     = false;

    const uint32_t startMs = millis();
    uint32_t layoutMs      = 0;
    PagePerf perf;

    // Route all canvas drawing (HAL and fonts) to the off-screen canvas while this page is drawn
    g_hal.beginSpeculativeDraw();
    g_fonts.bindCanvas(g_hal.canvas());
    g_specLastPumpMs     = millis();
    const bool completed = drawReadingPage(target, true, perf, &layoutMs, speculativeAbortRequested);
    g_hal.endSpeculativeDraw();
    g_fonts.bindCanvas(g_hal.canvas());

    if (g_fonts.hasSdIoError()) {
        // The page may contain fallback glyphs. Recovery is left to the next regular render;
        // this page is not retried in the background.
        g_specBlocked      = true;
        g_specBlockedPage  = target;
        g_specBlockedEpoch = g_renderEpoch;
        Serial.printf("[SPEC] page=%u dropped: font SD read error\n", static_cast<unsigned>(target + 1));
        return;
    }
    if (!completed) {
        Serial.printf("[SPEC] page=%u stopped after %lu ms (touch or serial input) glyphs=%lu miss=%lu\n",
                      static_cast<unsigned>(target + 1),
                      static_cast<unsigned long>(millis() - startMs),
                      static_cast<unsigned long>(perf.glyphLookups),
                      static_cast<unsigned long>(perf.glyphMisses));
        return;
    }

    g_spec.rendered    = true;
    g_spec.chapter     = g_reader.getCurrentChapterIndex();
    g_spec.page        = target;
    g_spec.startOffset = g_pageOffsets[target];
    g_spec.epoch       = g_renderEpoch;
    g_spec.text        = g_reader.getChapterText();
    g_spec.textLen     = g_reader.getChapterTextLength();
    g_spec.fontPath    = g_fonts.getCurrentFontPath();
    g_spec.fontSize    = g_fonts.getFontSize();
    g_spec.textDirection = g_textDirection;
    g_spec.renderMs    = layoutMs;
    g_spec.pushUs      = 0;
    g_spec.perf        = perf;
}

// Advances the background preparation by one step (draw the page, or convert one band of it).
// Called from loop() when no tap was handled. Returns true if it did any work.
bool serviceSpeculativeNextPage() {
    if (!g_hal.hasSpeculativeCanvas() || !isReadingBookOpen()) {
        return false;
    }
    if (g_layoutDirty || g_reloadChOnClose || g_fontFullRefreshPending || g_fonts.hasSdIoError()) {
        return false;
    }
    const size_t target = g_currentPage + 1;
    if (target >= g_pageOffsets.size()) {
        return false; // Last page of the chapter: the next chapter is loaded on demand as before
    }
    // Wait until the previous refresh has finished and nobody is touching the screen
    if (!g_hal.isDisplaySettled() || g_hal.isTouchDown() || g_hal.hasPendingTap()) {
        return false;
    }

    if (!speculativeMatchesNextPage()) {
        if (g_specBlocked && g_specBlockedPage == target && g_specBlockedEpoch == g_renderEpoch) {
            return false;
        }
        renderSpeculativeNextPage();
        return true;
    }

    if (!g_hal.isSpeculativePushComplete()) {
        if (!g_hal.isSpeculativePushStarted()) {
            g_spec.pushUs = 0;
        }
        const uint32_t bandStartUs = micros();
        const bool done            = g_hal.pushSpeculativeBand();
        g_spec.pushUs += micros() - bandStartUs;
        if (done) {
            Serial.printf("[SPEC] page=%u ready: render=%lu ms push=%.1f ms glyphs=%lu miss=%lu missMs=%.1f sdSectors=%lu sdSeek=%.1f sdRead=%.1f\n",
                          static_cast<unsigned>(target + 1),
                          static_cast<unsigned long>(g_spec.renderMs),
                          g_spec.pushUs / 1000.0,
                          static_cast<unsigned long>(g_spec.perf.glyphLookups),
                          static_cast<unsigned long>(g_spec.perf.glyphMisses),
                          g_spec.perf.glyphMissUs / 1000.0,
                          static_cast<unsigned long>(g_spec.perf.sdSectors),
                          g_spec.perf.sdSeekUs / 1000.0,
                          g_spec.perf.sdReadUs / 1000.0);
        }
        return true;
    }
    return false;
}

// Turns to the next page using the page prepared ahead of time. Returns false, changing nothing,
// when that page is not available (the caller then renders it the regular way).
bool showSpeculativeNextPage() {
    if (!g_hal.hasSpeculativeCanvas() || g_fontFullRefreshPending || g_layoutDirty ||
        !speculativeMatchesNextPage()) {
        return false;
    }

    const uint32_t commitMs = g_hal.commitSpeculative(true);
    g_fonts.bindCanvas(g_hal.canvas()); // The two canvases just swapped roles
    ++g_currentPage;
    g_spec.rendered    = false;
    g_uiMode           = UiMode::Reading;
    g_lastTurnPrepared = true;
    g_lastLayoutTimeMs = g_spec.renderMs;
    g_lastRenderTimeMs = commitMs;
    g_lastBatteryState = g_hal.getBatteryState();
    g_lastBatteryPct   = g_hal.getBatteryPercent();

    const uint32_t saveStartUs = micros();
    saveActiveReadingProgress();
    const uint32_t saveUs = micros() - saveStartUs;

    Serial.printf("[V-Book] Page %u/%u (Ch.%u/%u) | Prepared ahead in %lu ms | Shown in %lu ms | PSRAM Free: %.2f MB\n",
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()),
                  static_cast<unsigned>(g_reader.getCurrentChapterIndex() + 1),
                  static_cast<unsigned>(g_reader.getChapterCount()),
                  static_cast<unsigned long>(g_spec.renderMs),
                  static_cast<unsigned long>(commitMs),
                  static_cast<double>(g_hal.getFreePsramBytes()) / (1024.0 * 1024.0));

    const HalPaperS3::FlushPerf& flushPerf = g_hal.getLastFlushPerf();
    Serial.printf("[PERF] path=prepared page=%u/%u ch=%u finishPush=%.1f disp=%.1f save=%.1f ms"
                  " | prepRender=%lu prepPush=%.1f ms glyphs=%lu miss=%lu missMs=%.1f | full=%d\n",
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()),
                  static_cast<unsigned>(g_reader.getCurrentChapterIndex() + 1),
                  flushPerf.pushUs / 1000.0,
                  flushPerf.displayUs / 1000.0,
                  saveUs / 1000.0,
                  static_cast<unsigned long>(g_spec.renderMs),
                  g_spec.pushUs / 1000.0,
                  static_cast<unsigned long>(g_spec.perf.glyphLookups),
                  static_cast<unsigned long>(g_spec.perf.glyphMisses),
                  g_spec.perf.glyphMissUs / 1000.0,
                  flushPerf.fullRefresh ? 1 : 0);
    return true;
}

// Fast overlay draw: stamps menu directly onto existing reading canvas without re-rendering book text!
void renderOverlayFast() {
    g_uiMode = UiMode::OverlayMenu;
    g_ui.renderOverlayMenu(g_hal, g_fonts, g_settings, g_textDirection);
    const uint32_t ms = g_hal.flushCanvas(false, false);
    Serial.printf("[V-Book] Overlay updated in %lu ms\n", static_cast<unsigned long>(ms));
}

void renderJumpModalFast() {
    g_uiMode = UiMode::JumpModal;
    g_ui.renderJumpModal(g_hal, g_fonts, g_jumpState);
    const uint32_t ms = g_hal.flushCanvas(false, false);
    Serial.printf("[V-Book] JumpModal updated in %lu ms\n", static_cast<unsigned long>(ms));
}

void openJumpModal() {
    g_jumpState.targetChapter     = g_reader.getCurrentChapterIndex();
    g_jumpState.totalChapters     = std::max<size_t>(1, g_reader.getChapterCount());
    g_jumpState.currentChapter    = g_reader.getCurrentChapterIndex();
    g_jumpState.currentTotalPages = std::max<size_t>(1, g_pageOffsets.size());
    g_jumpState.inputPage         = static_cast<uint32_t>(g_currentPage + 1);
    g_jumpState.typingFresh       = true;
    g_jumpState.goLastPage        = false;
    renderJumpModalFast();
}

bool isInShelfSubDir() {
    return g_shelfDir.rfind("/books/", 0) == 0 && g_shelfDir.size() > 7;
}

std::string getCurrentShelfDirTitle() {
    if (!isInShelfSubDir()) {
        return "";
    }
    const std::string rawName = g_shelfDir.substr(7);
    return ScToTcConverter::convertUtf8(rawName, g_settings.scToTcMode);
}

void syncShelfDirToActiveBook() {
    g_shelfDir  = "/books";
    g_shelfPage = g_shelfRootPage;

    if (!g_reader.isOpen() || g_reader.getSource() == BookSource::BuiltInDemo) {
        return;
    }
    const std::string bp = g_reader.getBookPath();
    if (bp.rfind("/books/", 0) != 0) {
        return;
    }
    const size_t lastSlash = bp.find_last_of('/');
    if (lastSlash != std::string::npos && lastSlash > 6) {
        const std::string parentDir = bp.substr(0, lastSlash);
        // Only jump into a 1-level collection folder if it exists on SD
        if (parentDir.find('/', 7) == std::string::npos &&
            g_hal.isSdMounted() && SD.exists(parentDir.c_str())) {
            g_shelfDir  = parentDir;
            g_shelfPage = 0;
        }
    }
}

void refreshBookshelfList() {
    g_shelfBooks.clear();

    // If current collection folder was deleted/renamed (e.g., via Wi-Fi or USB), fall back to /books
    if (isInShelfSubDir()) {
        bool validSub = false;
        if (g_hal.isSdMounted() && SD.exists(g_shelfDir.c_str())) {
            File chk = SD.open(g_shelfDir.c_str());
            validSub = (chk && chk.isDirectory());
            if (chk) chk.close();
        }
        if (!validSub) {
            g_shelfDir  = "/books";
            g_shelfPage = 0;
        }
    }

    auto entries = EpubStreamReader::scanDirectory(g_hal.isSdMounted(), g_shelfDir);

    // Only at /books root: if SD was mounted yet returned only BuiltInDemo, verify SD card once
    if (!isInShelfSubDir() && g_hal.isSdMounted() && entries.size() <= 1) {
        Serial.println("[V-Book] SD mounted but 0 root entries found; verifying SD card...");
        if (safeRemountSdAndRestoreFont()) {
            entries = EpubStreamReader::scanDirectory(g_hal.isSdMounted(), g_shelfDir);
        }
    }

    g_shelfBooks.reserve(entries.size());
    const std::string activePath = g_reader.isOpen() ? g_reader.getBookPath() : "";
    for (const auto& entry : entries) {
        BookshelfItemView item;
        item.entry             = entry;
        item.entry.displayName = ScToTcConverter::convertUtf8(entry.displayName, g_settings.scToTcMode);
        if (entry.source != BookSource::SdFolder) {
            item.isCurrentBook = (!activePath.empty() && activePath == entry.path);
            g_store.loadBookProgress(g_hal.isSdMounted(), entry.path, item.progress);
        }
        g_shelfBooks.push_back(std::move(item));
    }

    const size_t perPage =
        g_ui.getShelfItemsPerPage(g_hal.width(), g_hal.height(), !g_shelfNotice.empty(), isInShelfSubDir());
    const size_t totalPages = std::max<size_t>(1, (g_shelfBooks.size() + perPage - 1) / perPage);
    if (g_shelfPage >= totalPages) {
        g_shelfPage = 0;
    }
}

void openBookshelfView(bool forceFullRefresh = false) {
    g_uiMode = UiMode::Bookshelf;
    refreshBookshelfList();
    g_ui.renderBookshelf(g_hal,
                         g_fonts,
                         g_shelfBooks,
                         g_reader.isOpen(),
                         g_shelfPage,
                         g_shelfNotice,
                         getCurrentShelfDirTitle());
    const uint32_t ms = g_hal.flushCanvas(forceFullRefresh, false);
    Serial.printf("[V-Book] Bookshelf '%s' rendered (%u items) in %lu ms\n",
                  g_shelfDir.c_str(),
                  static_cast<unsigned>(g_shelfBooks.size()),
                  static_cast<unsigned long>(ms));
}

void openTocView(bool resetToCurrentChapter = true) {
    g_uiMode = UiMode::TocModal;
    if (resetToCurrentChapter) {
        const size_t perPage = g_ui.getTocItemsPerPage(g_hal.height());
        g_tocPage            = g_reader.getCurrentChapterIndex() / std::max<size_t>(1, perPage);
    }
    g_ui.renderTocModal(g_hal, g_fonts, g_reader, g_tocPage);
    g_hal.flushCanvas(resetToCurrentChapter, false);
}

void openAboutView() {
    if (g_uiMode != UiMode::About && g_uiMode != UiMode::UsbPrompt) {
        g_prevModeBeforeAbout = g_uiMode;
    }

    AboutInfo info;
    info.appVersion     = kFirmwareVersion;
    info.buildDate      = std::string(__DATE__) + " " + std::string(__TIME__);
    info.author         = kFirmwareAuthor;
    info.chipModel      = ESP.getChipModel();
    info.cpuFreqMhz     = ESP.getCpuFreqMHz();
    info.flashSizeMb    = ESP.getFlashChipSize() / (1024u * 1024u);
    info.psramTotalKb   = g_hal.getTotalPsramBytes() / 1024u;
    info.psramFreeKb    = g_hal.getFreePsramBytes() / 1024u;
    info.heapTotalKb    = ESP.getHeapSize() / 1024u;
    info.heapFreeKb     = g_hal.getFreeHeapBytes() / 1024u;
    info.sdMounted      = g_hal.isSdMounted();
    info.batteryPercent = g_hal.getBatteryPercent();
    info.batteryMv      = g_hal.getBatteryVoltageMv();
    info.batteryState   = g_hal.getBatteryState();
    info.usbConnected   = g_hal.isUsbOrCharging();
    info.activeFont     = g_fonts.getFontLabel();
    info.orientationStr = (g_hal.getOrientation() == DisplayOrientation::Landscape)
                              ? "橫握 960×540"
                              : "直握 540×960";
    info.uptimeSec      = millis() / 1000u;

    if (info.sdMounted) {
        info.sdCardBytes  = SD.cardSize();
        info.sdTotalBytes = SD.totalBytes();
        info.sdUsedBytes  = SD.usedBytes();
        const auto books  = EpubStreamReader::scanBooks(true, "/books");
        uint32_t sdCount  = 0;
        for (const auto& b : books) {
            if (b.source != BookSource::BuiltInDemo) {
                ++sdCount;
            }
        }
        info.bookCount = sdCount;
    }

    g_lastAboutInfo = info;
    g_uiMode        = UiMode::About;
    g_ui.renderAbout(g_hal, g_fonts, g_lastAboutInfo);
    g_hal.flushCanvas(true, false);
}

void applyDeferredReflowAndRender(bool forceFullRefresh);

void closeAboutView() {
    const UiMode target = g_prevModeBeforeAbout;
    g_lastActivityMs    = millis();
    if (target == UiMode::Bookshelf || !g_reader.isOpen()) {
        openBookshelfView(true);
    } else {
        applyDeferredReflowAndRender(true);
    }
}

void openFontPickerView(bool resetToCurrent = true) {
    if (g_uiMode != UiMode::FontPicker && g_uiMode != UiMode::UsbPrompt) {
        g_prevModeBeforeFontPicker = g_uiMode;
    }

    if (resetToCurrent) {
        g_fonts.scanAvailableFonts(g_hal.isSdMounted(), "/fonts");
        g_fontPickerNotice.clear();
        const size_t perPage = g_ui.getFontPickerItemsPerPage(g_hal.width(), g_hal.height());
        g_fontPickerPage     = g_fonts.getCurrentFontIndex() / std::max<size_t>(1, perPage);
    }

    g_uiMode = UiMode::FontPicker;
    g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
    g_hal.flushCanvas(resetToCurrent, false);
}

void closeFontPickerView() {
    const UiMode target = g_prevModeBeforeFontPicker;
    g_lastActivityMs    = millis();
    if (target == UiMode::Bookshelf || !g_reader.isOpen()) {
        openBookshelfView(true);
    } else {
        applyDeferredReflowAndRender(g_fontFullRefreshPending);
    }
}

void openWifiTransferView() {
    saveActiveReadingProgress();
    // Release open TTF handle and close reader state before remounting SD at 2MHz
    g_fonts.releaseSdHandle();
    g_reader.close();
    g_uiMode = UiMode::WifiTransfer;
    VBOOK_LOGI("WiFi", "Entering Wi-Fi Transfer mode");

    g_hal.clearCanvas(TFT_WHITE);
    g_fonts.drawUiText("正在啟動 Wi-Fi 區網傳書…",
                       g_hal.width() / 2,
                       g_hal.height() / 2 - 20,
                       24,
                       TFT_BLACK,
                       TFT_WHITE,
                       false,
                       true,
                       true);
    g_fonts.drawUiText("優先嘗試 SD:/wifi.cfg，否則建立熱點",
                       g_hal.width() / 2,
                       g_hal.height() / 2 + 20,
                       16,
                       TFT_DARKGREY,
                       TFT_WHITE,
                       false,
                       true,
                       true);
    g_hal.flushCanvas(false, false);

    // Remount MicroSD at 2MHz before activating Wi-Fi radio for 2x SPI noise immunity during large writes
    SdLogger::instance().setSdReady(false);
    const bool wifiSdOk = g_hal.remountSd(HalPaperS3::kSdWifiSpiFrequencyHz);
    SdLogger::instance().setSdReady(wifiSdOk);
    VBOOK_LOGI("WiFi", "SD remounted at 2MHz for Wi-Fi Transfer: %s", wifiSdOk ? "OK" : "FAILED");

    g_wifi.begin(g_hal.isSdMounted());
    g_ui.renderWifiTransfer(g_hal, g_fonts, g_wifi.getStatus());
    g_hal.flushCanvas(false, false);
}

void closeWifiTransferAndReturn() {
    const uint32_t t0 = millis();
    VBOOK_LOGI("WiFi", "Exit button tapped -> shutting down Wi-Fi");

    // Instant visual feedback (~220ms) BEFORE stopping Wi-Fi & remounting SD
    g_hal.clearCanvas(TFT_WHITE);
    g_fonts.drawUiText("正在關閉 Wi-Fi 並返回書架…",
                       g_hal.width() / 2,
                       g_hal.height() / 2 - 18,
                       24,
                       TFT_BLACK,
                       TFT_WHITE,
                       false,
                       true,
                       true);
    g_fonts.drawUiText("重新掛載 SD 卡並同步字型書庫",
                       g_hal.width() / 2,
                       g_hal.height() / 2 + 22,
                       24,
                       TFT_BLACK,
                       TFT_WHITE,
                       false,
                       true,
                       true);
    g_hal.flushCanvas(false, false);

    g_wifi.stop();
    // Always run full 540B hard-unwedge remount back to 4MHz (recovers SD automatically even if it glitched!)
    const bool sdOk = safeRemountSdAndRestoreFont();
    SdLogger::instance().logDirInventory("WiFi", "/fonts");
    VBOOK_LOGI("WiFi",
               "Exited Wi-Fi Transfer in %lu ms (sd=%d, font='%s')",
               static_cast<unsigned long>(millis() - t0),
               sdOk ? 1 : 0,
               g_fonts.getCurrentFontPath().c_str());

    g_shelfNotice    = sdOk ? "" : "SD 卡重新掛載失敗，請點「重掃SD」";
    // Reload NVS settings in case Wi-Fi manager moved/renamed/deleted lastBookPath
    g_store.loadSettings(g_settings);
    g_shelfPage      = 0;
    g_lastActivityMs = millis();
    openBookshelfView(true);
}

std::vector<BookFingerprint> captureBooksSnapshot() {
    std::vector<BookFingerprint> snap;
    const auto entries = EpubStreamReader::scanBooks(g_hal.isSdMounted(), "/books");
    snap.reserve(entries.size());
    for (const auto& e : entries) {
        if (e.source != BookSource::BuiltInDemo) {
            snap.emplace_back(e.path, e.fileSizeBytes);
        }
    }
    std::sort(snap.begin(), snap.end());
    return snap;
}

void openUsbPromptModal() {
    g_prevModeBeforeUsb = g_uiMode;
    g_uiMode            = UiMode::UsbPrompt;
    g_ui.renderUsbPrompt(g_hal, g_fonts);
    g_hal.flushCanvas(false, false);
    // Start 3-second countdown AFTER E-Ink finishes drawing so the user gets a full 3.0s
    g_usbPromptStartMs  = millis();
    Serial.println("[V-Book] USB host detected -> showing 3s Mass Storage prompt (default No).");
}

void dismissUsbPrompt() {
    const UiMode target = g_prevModeBeforeUsb;
    g_lastActivityMs    = millis();
    Serial.printf("[V-Book] USB prompt dismissed -> restoring mode %u\n", static_cast<unsigned>(target));

    switch (target) {
        case UiMode::Reading:
            if (g_reader.isOpen()) {
                renderCurrentReadingPage(false, false);
            } else {
                openBookshelfView(false);
            }
            break;

        case UiMode::OverlayMenu:
            if (g_reader.isOpen()) {
                drawReadingPageToCanvas();
                renderOverlayFast();
            } else {
                openBookshelfView(false);
            }
            break;

        case UiMode::JumpModal:
            if (g_reader.isOpen()) {
                drawReadingPageToCanvas();
                renderJumpModalFast();
            } else {
                openBookshelfView(false);
            }
            break;

        case UiMode::TocModal:
            if (g_reader.isOpen()) {
                openTocView(false);
            } else {
                openBookshelfView(false);
            }
            break;

        case UiMode::About:
            g_uiMode = UiMode::About;
            g_ui.renderAbout(g_hal, g_fonts, g_lastAboutInfo);
            g_hal.flushCanvas(false, false);
            break;

        case UiMode::FontPicker:
            g_uiMode = UiMode::FontPicker;
            g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
            g_hal.flushCanvas(false, false);
            break;

        case UiMode::Bookshelf:
        default:
            g_uiMode = UiMode::Bookshelf;
            g_ui.renderBookshelf(g_hal,
                                 g_fonts,
                                 g_shelfBooks,
                                 g_reader.isOpen(),
                                 g_shelfPage,
                                 g_shelfNotice,
                                 getCurrentShelfDirTitle());
            g_hal.flushCanvas(false, false);
            break;
    }
}

bool openBookAndResume(const std::string& path, bool forceFullRefresh = false);

void enterUsbStorageMode() {
    saveActiveReadingProgress();

    g_usbSavedBookPath   = g_reader.isOpen() ? g_reader.getBookPath() : "";
    g_usbSavedWasReading = (g_prevModeBeforeUsb == UiMode::Reading ||
                            g_prevModeBeforeUsb == UiMode::OverlayMenu ||
                            g_prevModeBeforeUsb == UiMode::JumpModal ||
                            g_prevModeBeforeUsb == UiMode::TocModal);

    // Snapshot /books BEFORE closing SD handles so we can detect changes on exit (Smart Return)
    g_usbPreBooksSnapshot = captureBooksSnapshot();
    g_usbCardSizeMb       = g_hal.isSdMounted()
                                ? static_cast<uint32_t>(SD.cardSize() / (1024ULL * 1024ULL))
                                : 0;

    // Release ALL SD handles and disable SD logging before exposing raw sectors to PC!
    VBOOK_LOGI("USB", "Entering USB Mass Storage (preBooks=%u)", static_cast<unsigned>(g_usbPreBooksSnapshot.size()));
    SdLogger::instance().setSdReady(false);
    g_fonts.releaseSdHandle();
    g_reader.close();
    SD.sync();

    // Draw & fast-flush USB Storage screen BEFORE exposing SCSI media to PC so UI updates
    // instantaneously (~220ms) and EPD refresh never contends with Windows LBA 0 enumeration!
    g_uiMode              = UiMode::UsbStorage;
    g_usbHostEjectedShown = false;
    g_usbHostLostSinceMs  = 0;
    g_ui.renderUsbStorage(g_hal, g_fonts, false, g_usbCardSizeMb);
    g_hal.flushCanvas(false, false);

    // Step up to 8MHz during USB-powered MSC (Wi-Fi OFF, CRC16 + auto step-down on retry)
    sdcard_reset_io_stats();
    SD.setFrequency(HalPaperS3::kSdUsbMscSpiFrequencyHz);

    if (!g_usbMsc.startStorageMode()) {
        Serial.println("[V-Book] ERROR: Failed to start USB Mass Storage; recovering SD...");
        SD.setFrequency(HalPaperS3::kSdSpiFrequencyHz);
        safeRemountSdAndRestoreFont();
        if (g_usbSavedWasReading && !g_usbSavedBookPath.empty() &&
            openBookAndResume(g_usbSavedBookPath, true)) {
            return;
        }
        openBookshelfView(true);
        return;
    }
}

void exitUsbStorageMode() {
    Serial.println("[V-Book] Exiting USB Mass Storage mode...");

    // Instant feedback using built-in font only (zero SD access before stopStorageMode!)
    g_hal.clearCanvas(TFT_WHITE);
    g_fonts.drawUiText("正在退出 USB 隨身碟模式…",
                       g_hal.width() / 2,
                       g_hal.height() / 2 - 18,
                       24,
                       TFT_BLACK,
                       TFT_WHITE,
                       false,
                       true,
                       true);
    g_fonts.drawUiText("重新掛載 MicroSD 卡並檢查書庫更新",
                       g_hal.width() / 2,
                       g_hal.height() / 2 + 22,
                       16,
                       TFT_BLACK,
                       TFT_WHITE,
                       false,
                       true,
                       true);
    g_hal.flushCanvas(false, false);

    g_usbMsc.stopStorageMode();
    const UsbStorageStats mscStats = g_usbMsc.getStats();
    uint32_t sdRRetry = 0, sdRErr = 0, sdWRetry = 0, sdWErr = 0;
    sdcard_get_io_stats(&sdRRetry, &sdRErr, &sdWRetry, &sdWErr);
    const uint32_t mscFinalFreqHz = SD.getFrequency();

    const bool sdOk = safeRemountSdAndRestoreFont();
    g_usbMsc.consumePluggedEvent(); // Do not re-trigger prompt for the same plug session

    g_usbHostEjectedShown = false;
    g_usbHostLostSinceMs  = 0;
    g_lastActivityMs      = millis();

    if (!sdOk) {
        g_shelfNotice = "SD 卡重新掛載失敗，請點「重掃SD」";
        g_shelfPage   = 0;
        openBookshelfView(true);
        return;
    }

    VBOOK_LOGI("USB",
               "MSC summary: rd=%lu wr=%lu mscErr=%lu | sdIO rRetry=%lu rErr=%lu wRetry=%lu wErr=%lu endFreq=%luMHz",
               static_cast<unsigned long>(mscStats.readSectors),
               static_cast<unsigned long>(mscStats.writeSectors),
               static_cast<unsigned long>(mscStats.ioErrors),
               static_cast<unsigned long>(sdRRetry),
               static_cast<unsigned long>(sdRErr),
               static_cast<unsigned long>(sdWRetry),
               static_cast<unsigned long>(sdWErr),
               static_cast<unsigned long>(mscFinalFreqHz / 1000000UL));

    // Option 3 Smart Return: compare /books inventory before vs. after MSC
    const auto postSnapshot = captureBooksSnapshot();
    const bool booksChanged = (postSnapshot != g_usbPreBooksSnapshot);

    bool savedBookStillExists = false;
    if (!g_usbSavedBookPath.empty()) {
        if (g_usbSavedBookPath == EpubStreamReader::kDemoBookPath) {
            savedBookStillExists = true;
        } else {
            for (const auto& item : postSnapshot) {
                if (item.first == g_usbSavedBookPath) {
                    savedBookStillExists = true;
                    break;
                }
            }
        }
    }

    VBOOK_LOGI("USB",
               "Exit Smart Return: booksChanged=%d wasReading=%d savedExists=%d",
               booksChanged ? 1 : 0,
               g_usbSavedWasReading ? 1 : 0,
               savedBookStillExists ? 1 : 0);
    SdLogger::instance().logDirInventory("USB", "/fonts");

    if (booksChanged || !g_usbSavedWasReading || !savedBookStillExists) {
        g_shelfNotice.clear();
        g_shelfPage = 0;
        openBookshelfView(true);
    } else {
        if (!openBookAndResume(g_usbSavedBookPath, true)) {
            g_shelfPage = 0;
            openBookshelfView(true);
        }
    }

    // Drain any post-eject USB bus-reset events & suppress prompt briefly while still plugged in
    g_usbMsc.consumePluggedEvent();
    g_usbSuppressPromptUntilMs = millis() + 3000;
}

[[noreturn]] void performDeepSleepNow() {
    if (g_wifi.isRunning()) {
        g_wifi.stop();
    }
    if (g_usbMsc.isActive()) {
        g_usbMsc.stopStorageMode();
    }

    saveActiveReadingProgress();
    VBOOK_LOGI("PWR", "Entering Deep Sleep / Power-Off");
    SdLogger::instance().setSdReady(false);

    if ((g_uiMode == UiMode::OverlayMenu || g_uiMode == UiMode::JumpModal) && g_reader.isOpen()) {
        drawReadingPageToCanvas();
    }

    g_ui.drawSleepBanner(g_hal, g_fonts);
    g_hal.flushCanvas(false, false);

    g_hal.enterDeepSleepOrPowerOff();
}

bool openBookAndResume(const std::string& path, bool forceFullRefresh) {
    const uint32_t openStartMs = millis();
    bool opened = g_reader.openBookPath(path, g_hal.isSdMounted());
    if (!opened && path != EpubStreamReader::kDemoBookPath) {
        VBOOK_LOGW("BOOK",
                   "Open '%s' failed (%s); retrying after SD remount",
                   path.c_str(),
                   g_reader.getLastError());
        if (safeRemountSdAndRestoreFont()) {
            opened = g_reader.openBookPath(path, g_hal.isSdMounted());
        }
    }

    if (!opened) {
        VBOOK_LOGE("BOOK", "Open '%s' permanently failed: %s", path.c_str(), g_reader.getLastError());
        g_shelfNotice = std::string("開啟失敗：") + g_reader.getLastError();
        return false;
    }

    g_shelfNotice.clear();
    g_settings.lastBookPath = g_reader.getBookPath();

    BookProgress prog;
    const bool hasProg = g_store.loadBookProgress(g_hal.isSdMounted(), g_reader.getBookPath(), prog);
    g_textDirection    = prog.layoutMode; // Per-book direction; new books default to vertical
    // Per-book font size / line spacing / font; unset fields inherit current settings
    if (prog.fontSize != 0 && prog.fontSize != g_settings.fontSize) {
        g_settings.fontSize = prog.fontSize;
        g_fonts.setFontSize(prog.fontSize);
    }
    if (prog.lineSpacingLevel != 0xFF) {
        g_settings.lineSpacingLevel = prog.lineSpacingLevel;
    }
    if (!prog.fontPath.empty() && prog.fontPath != g_fonts.getCurrentFontPath()) {
        g_fonts.loadPreferredOrFallback(prog.fontPath, g_hal.isSdMounted());
        g_settings.fontPath = g_fonts.getCurrentFontPath();
    }
    // Persist AFTER applying per-book font/size/spacing so next boot loads the right font directly without a second 16MB reload
    g_store.saveSettings(g_settings);
    const uint32_t chapterStartMs = millis();
    uint32_t paginateStartMs      = chapterStartMs;
    if (hasProg && prog.chapterIndex < g_reader.getChapterCount()) {
        g_reader.loadChapter(prog.chapterIndex);
        paginateStartMs = millis();
        rebuildChapterPagination(prog.byteOffset, true);
    } else {
        g_currentPage = 0;
        rebuildChapterPagination(0, false);
    }
    const uint32_t renderStartMs = millis();

    renderCurrentReadingPage(forceFullRefresh, false);

    g_bootPerf.openMs     = chapterStartMs - openStartMs;
    g_bootPerf.chapterMs  = paginateStartMs - chapterStartMs;
    g_bootPerf.paginateMs = renderStartMs - paginateStartMs;
    g_bootPerf.renderMs   = millis() - renderStartMs;
    return true;
}

void goNextPage() {
    if (g_currentPage + 1 < g_pageOffsets.size()) {
        if (showSpeculativeNextPage()) {
            return;
        }
        ++g_currentPage;
        renderCurrentReadingPage(false, true);
    } else if (g_reader.getCurrentChapterIndex() + 1 < g_reader.getChapterCount()) {
        bool ok = g_reader.nextChapter();
        if (!ok && g_reader.getSource() != BookSource::BuiltInDemo) {
            if (safeRemountSdAndRestoreFont()) {
                ok = g_reader.nextChapter();
            }
        }
        if (ok) {
            g_currentPage = 0;
            rebuildChapterPagination(0, false);
            renderCurrentReadingPage(false, true);
        }
    } else if (g_reader.getSource() == BookSource::BuiltInDemo) {
        g_reader.loadChapter(0);
        g_currentPage = 0;
        rebuildChapterPagination(0, false);
        renderCurrentReadingPage(false, true);
    }
}

void goPrevPage() {
    if (g_currentPage > 0) {
        --g_currentPage;
        renderCurrentReadingPage(false, true);
    } else if (g_reader.getCurrentChapterIndex() > 0) {
        bool ok = g_reader.prevChapter();
        if (!ok && g_reader.getSource() != BookSource::BuiltInDemo) {
            if (safeRemountSdAndRestoreFont()) {
                ok = g_reader.prevChapter();
            }
        }
        if (ok) {
            rebuildChapterPagination(0, false);
            g_currentPage = g_pageOffsets.empty() ? 0 : (g_pageOffsets.size() - 1);
            renderCurrentReadingPage(false, true);
        }
    }
}

void applyDeferredReflowAndRender(bool forceFullRefresh) {
    if (g_fontFullRefreshPending) {
        forceFullRefresh         = true;
        g_fontFullRefreshPending = false;
    }
    if (g_reloadChOnClose && g_reader.isOpen()) {
        const uint32_t anchorOffset = getCurrentByteOffset();
        const size_t curCh          = g_reader.getCurrentChapterIndex();
        g_reader.setScToTcMode(g_settings.scToTcMode);
        if (!g_reader.loadChapter(curCh) && g_reader.getSource() != BookSource::BuiltInDemo) {
            if (safeRemountSdAndRestoreFont()) {
                g_reader.loadChapter(curCh);
            }
        }
        rebuildChapterPagination(anchorOffset, true);
        g_reloadChOnClose = false;
        g_layoutDirty     = false;
        forceFullRefresh  = true;
    } else if (g_layoutDirty) {
        const uint32_t anchorOffset = getCurrentByteOffset();
        rebuildChapterPagination(anchorOffset, true);
        g_layoutDirty = false;
    }
    renderCurrentReadingPage(forceFullRefresh, false);
}

void handleUiCommand(const UiHitResult& hit) {
    Serial.printf("[V-Book] UI cmd=%u payload=%ld\n",
                  static_cast<unsigned>(hit.command),
                  static_cast<long>(hit.payload));

    switch (hit.command) {
        case UiCommand::CloseOverlay:
            applyDeferredReflowAndRender(false);
            break;

        case UiCommand::SetFontSize: {
            const uint16_t newSize = static_cast<uint16_t>(hit.payload);
            if (newSize != g_settings.fontSize) {
                g_settings.fontSize = newSize;
                g_fonts.setFontSize(newSize);
                g_store.saveSettings(g_settings);
                saveActiveReadingProgress(); // Per-book font size
                g_layoutDirty = true;
                renderOverlayFast(); // Instant ~220ms button update; reflows on close!
            }
            break;
        }

        case UiCommand::SetLineSpacing: {
            const uint8_t newLevel = static_cast<uint8_t>(hit.payload);
            if (newLevel != g_settings.lineSpacingLevel && newLevel <= 2) {
                g_settings.lineSpacingLevel = newLevel;
                g_store.saveSettings(g_settings);
                saveActiveReadingProgress(); // Per-book line spacing
                g_layoutDirty = true;
                renderOverlayFast();
            }
            break;
        }

        case UiCommand::SetScToTcMode: {
            const uint8_t rawMode = static_cast<uint8_t>(hit.payload);
            if (rawMode <= 2 && static_cast<ScToTcMode>(rawMode) != g_settings.scToTcMode) {
                g_settings.scToTcMode = static_cast<ScToTcMode>(rawMode);
                g_reader.setScToTcMode(g_settings.scToTcMode);
                g_store.saveSettings(g_settings);
                g_reloadChOnClose = true;
                g_layoutDirty     = true;
                renderOverlayFast();
            }
            break;
        }

        case UiCommand::SetTextDirection: {
            const uint8_t newDir = static_cast<uint8_t>(hit.payload);
            if (newDir <= 1 && newDir != g_textDirection) {
                g_textDirection = newDir;
                g_spec.rendered = false; // Prepared page is in the old direction
                saveActiveReadingProgress(); // Persist per-book choice immediately
                g_layoutDirty            = true;
                g_fontFullRefreshPending = true; // Direction change earns a quality refresh
                renderOverlayFast();
            }
            break;
        }

        case UiCommand::SetSleepTimeout: {
            const uint16_t newMin = static_cast<uint16_t>(hit.payload);
            if (newMin != g_settings.sleepTimeoutMin) {
                g_settings.sleepTimeoutMin = newMin;
                g_store.saveSettings(g_settings);
                renderOverlayFast();
            }
            break;
        }

        case UiCommand::CycleFontPrev:
        case UiCommand::CycleFontNext: {
            const int delta = (hit.command == UiCommand::CycleFontNext) ? 1 : -1;
            if (g_fonts.cycleFont(delta, g_hal.isSdMounted())) {
                g_settings.fontPath      = g_fonts.getCurrentFontPath();
                g_store.saveSettings(g_settings);
                saveActiveReadingProgress(); // Per-book font
                g_fontFullRefreshPending = true;
                renderOverlayFast();
            }
            break;
        }

        case UiCommand::ToggleOrientation: {
            const uint32_t anchorOffset = getCurrentByteOffset();
            const DisplayOrientation nextOrient =
                (g_settings.orientation == DisplayOrientation::Landscape)
                    ? DisplayOrientation::Portrait
                    : DisplayOrientation::Landscape;

            if (g_hal.setOrientation(nextOrient)) {
                g_settings.orientation = nextOrient;
                g_store.saveSettings(g_settings);
                g_fonts.bindCanvas(g_hal.canvas());
                rebuildChapterPagination(anchorOffset, true);
                renderCurrentReadingPage(true, false);
            }
            break;
        }

        case UiCommand::ForceFullRefresh:
            applyDeferredReflowAndRender(true);
            break;

        case UiCommand::SleepNow:
            performDeepSleepNow();
            break;

        case UiCommand::OpenToc:
            if (g_layoutDirty) {
                const uint32_t anchorOffset = getCurrentByteOffset();
                rebuildChapterPagination(anchorOffset, true);
                g_layoutDirty = false;
            }
            openTocView(true);
            break;

        case UiCommand::OpenBookshelf:
            saveActiveReadingProgress();
            g_shelfNotice.clear();
            syncShelfDirToActiveBook();
            openBookshelfView(true);
            break;

        case UiCommand::OpenWifiTransfer:
            openWifiTransferView();
            break;

        case UiCommand::CloseWifiTransfer:
            closeWifiTransferAndReturn();
            break;

        case UiCommand::TocPrevPage:
            if (g_tocPage > 0) {
                --g_tocPage;
                openTocView(false);
            }
            break;

        case UiCommand::TocNextPage: {
            const size_t perPage    = g_ui.getTocItemsPerPage(g_hal.height());
            const size_t totalPages = std::max<size_t>(1, (g_reader.getChapterCount() + perPage - 1) / perPage);
            if (g_tocPage + 1 < totalPages) {
                ++g_tocPage;
                openTocView(false);
            }
            break;
        }

        case UiCommand::TocSelectChapter: {
            const size_t targetCh = static_cast<size_t>(hit.payload);
            if (targetCh < g_reader.getChapterCount()) {
                // Instant visual feedback so large/first-time chapters never look frozen while rasterizing
                {
                    M5Canvas& canvas = g_hal.canvas();
                    const int32_t bw = std::min<int32_t>(g_hal.width() - 60, 320);
                    const int32_t bh = 54;
                    const int32_t bx = (g_hal.width() - bw) / 2;
                    const int32_t by = (g_hal.height() - bh) / 2;
                    canvas.fillRoundRect(bx, by, bw, bh, 8, TFT_BLACK);
                    char msg[48];
                    std::snprintf(msg, sizeof(msg), "正在開啟第 %u 章…", static_cast<unsigned>(targetCh + 1));
                    g_fonts.drawUiText(msg, g_hal.width() / 2, by + 15, 24, TFT_WHITE, TFT_BLACK, false, true, true);
                    g_hal.flushCanvas(false, false);
                }

                bool loaded = g_reader.loadChapter(targetCh);
                if (!loaded && g_reader.getSource() != BookSource::BuiltInDemo) {
                    Serial.printf("[V-Book] loadChapter(%u) failed (%s); attempting safe SD remount retry...\n",
                                  static_cast<unsigned>(targetCh),
                                  g_reader.getLastError());
                    if (safeRemountSdAndRestoreFont()) {
                        loaded = g_reader.loadChapter(targetCh);
                    }
                }
                if (loaded) {
                    g_currentPage = 0;
                    rebuildChapterPagination(0, false);
                    renderCurrentReadingPage(true, false);
                } else {
                    Serial.printf("[V-Book] ERROR: Failed to switch to chapter %u (%s)\n",
                                  static_cast<unsigned>(targetCh + 1),
                                  g_reader.getLastError());
                    openTocView(false);
                }
            }
            break;
        }

        case UiCommand::ShelfPrevPage:
            if (g_shelfPage > 0) {
                --g_shelfPage;
                if (!isInShelfSubDir()) {
                    g_shelfRootPage = g_shelfPage;
                }
                g_ui.renderBookshelf(g_hal,
                                     g_fonts,
                                     g_shelfBooks,
                                     g_reader.isOpen(),
                                     g_shelfPage,
                                     g_shelfNotice,
                                     getCurrentShelfDirTitle());
                g_hal.flushCanvas(false, false);
            }
            break;

        case UiCommand::ShelfNextPage: {
            const size_t perPage =
                g_ui.getShelfItemsPerPage(g_hal.width(), g_hal.height(), !g_shelfNotice.empty(), isInShelfSubDir());
            const size_t totalPages = std::max<size_t>(1, (g_shelfBooks.size() + perPage - 1) / perPage);
            if (g_shelfPage + 1 < totalPages) {
                ++g_shelfPage;
                if (!isInShelfSubDir()) {
                    g_shelfRootPage = g_shelfPage;
                }
                g_ui.renderBookshelf(g_hal,
                                     g_fonts,
                                     g_shelfBooks,
                                     g_reader.isOpen(),
                                     g_shelfPage,
                                     g_shelfNotice,
                                     getCurrentShelfDirTitle());
                g_hal.flushCanvas(false, false);
            }
            break;
        }

        case UiCommand::ShelfSelectBook: {
            const size_t idx = static_cast<size_t>(hit.payload);
            if (idx < g_shelfBooks.size()) {
                const auto& entry = g_shelfBooks[idx].entry;
                if (entry.source == BookSource::SdFolder) {
                    g_shelfRootPage = g_shelfPage;
                    g_shelfDir      = entry.path;
                    g_shelfPage     = 0;
                    g_shelfNotice.clear();
                    openBookshelfView(false);
                } else if (!openBookAndResume(entry.path, false)) {
                    openBookshelfView(false);
                }
            }
            break;
        }

        case UiCommand::ShelfParentDir:
            if (isInShelfSubDir()) {
                g_shelfDir  = "/books";
                g_shelfPage = g_shelfRootPage;
                g_shelfNotice.clear();
                openBookshelfView(false);
            }
            break;

        case UiCommand::ShelfRescan: {
            g_shelfNotice = "正在重新掃描 SD 卡…";
            g_ui.renderBookshelf(g_hal,
                                 g_fonts,
                                 g_shelfBooks,
                                 g_reader.isOpen(),
                                 g_shelfPage,
                                 g_shelfNotice,
                                 getCurrentShelfDirTitle());
            g_hal.flushCanvas(false, false);

            const bool ok = safeRemountSdAndRestoreFont();
            g_shelfNotice = ok ? "" : "偵測不到 SD 卡，請檢查記憶卡插槽";
            g_shelfPage   = 0;
            openBookshelfView(false);
            break;
        }

        case UiCommand::ShelfResumeCurrent:
            if (g_reader.isOpen()) {
                applyDeferredReflowAndRender(false);
            }
            break;

        case UiCommand::JumpChapterDelta: {
            const int32_t maxCh = static_cast<int32_t>(g_jumpState.totalChapters > 0 ? g_jumpState.totalChapters - 1 : 0);
            int32_t nextCh      = static_cast<int32_t>(g_jumpState.targetChapter) + hit.payload;
            if (nextCh < 0) nextCh = 0;
            if (nextCh > maxCh) nextCh = maxCh;
            if (static_cast<size_t>(nextCh) != g_jumpState.targetChapter) {
                g_jumpState.targetChapter = static_cast<size_t>(nextCh);
                g_jumpState.inputPage     = (g_jumpState.targetChapter == g_jumpState.currentChapter)
                                                ? static_cast<uint32_t>(g_currentPage + 1)
                                                : 1u;
                g_jumpState.typingFresh   = true;
                g_jumpState.goLastPage    = false;
                renderJumpModalFast();
            }
            break;
        }

        case UiCommand::JumpPageDelta: {
            const bool sameCh  = (g_jumpState.targetChapter == g_jumpState.currentChapter);
            const int32_t maxP = sameCh ? static_cast<int32_t>(g_jumpState.currentTotalPages) : 9999;
            int32_t baseP      = g_jumpState.goLastPage ? maxP : static_cast<int32_t>(g_jumpState.inputPage);
            if (baseP <= 0) baseP = 1;
            int32_t nextP = baseP + hit.payload;
            if (nextP < 1) nextP = 1;
            if (nextP > maxP) nextP = maxP;
            g_jumpState.inputPage   = static_cast<uint32_t>(nextP);
            g_jumpState.goLastPage  = false;
            g_jumpState.typingFresh = true;
            renderJumpModalFast();
            break;
        }

        case UiCommand::JumpDigit: {
            const uint32_t digit = static_cast<uint32_t>(hit.payload);
            uint32_t nextVal     = g_jumpState.typingFresh ? digit : (g_jumpState.inputPage * 10u + digit);
            if (nextVal > 9999u) {
                nextVal = 9999u;
            }
            g_jumpState.inputPage   = nextVal;
            g_jumpState.goLastPage  = false;
            g_jumpState.typingFresh = false;
            renderJumpModalFast();
            break;
        }

        case UiCommand::JumpBackspace:
            if (g_jumpState.goLastPage) {
                g_jumpState.goLastPage = false;
                g_jumpState.inputPage  = 0;
            } else {
                g_jumpState.inputPage /= 10u;
            }
            g_jumpState.typingFresh = false;
            renderJumpModalFast();
            break;

        case UiCommand::JumpClear:
            g_jumpState.inputPage   = 0;
            g_jumpState.goLastPage  = false;
            g_jumpState.typingFresh = false;
            renderJumpModalFast();
            break;

        case UiCommand::JumpFirstPage:
            g_jumpState.inputPage   = 1;
            g_jumpState.goLastPage  = false;
            g_jumpState.typingFresh = true;
            renderJumpModalFast();
            break;

        case UiCommand::JumpLastPage:
            if (g_jumpState.targetChapter == g_jumpState.currentChapter) {
                g_jumpState.inputPage  = static_cast<uint32_t>(g_jumpState.currentTotalPages);
                g_jumpState.goLastPage = false;
            } else {
                g_jumpState.goLastPage = true;
            }
            g_jumpState.typingFresh = true;
            renderJumpModalFast();
            break;

        case UiCommand::JumpConfirm: {
            const size_t targetCh = g_jumpState.targetChapter;
            bool ok               = true;
            if (targetCh != g_reader.getCurrentChapterIndex()) {
                ok = g_reader.loadChapter(targetCh);
                if (!ok && g_reader.getSource() != BookSource::BuiltInDemo) {
                    if (safeRemountSdAndRestoreFont()) {
                        ok = g_reader.loadChapter(targetCh);
                    }
                }
                if (ok) {
                    rebuildChapterPagination(0, false);
                }
            }
            if (ok) {
                const size_t totalP = std::max<size_t>(1, g_pageOffsets.size());
                if (g_jumpState.goLastPage) {
                    g_currentPage = totalP - 1;
                } else {
                    const uint32_t req = (g_jumpState.inputPage == 0) ? 1u : g_jumpState.inputPage;
                    g_currentPage      = (req >= totalP) ? (totalP - 1) : static_cast<size_t>(req - 1);
                }
                renderCurrentReadingPage(true, false);
            } else {
                renderCurrentReadingPage(false, false);
            }
            break;
        }

        case UiCommand::UsbPromptAccept:
            enterUsbStorageMode();
            break;

        case UiCommand::UsbPromptDecline:
            dismissUsbPrompt();
            break;

        case UiCommand::UsbStorageExit:
            exitUsbStorageMode();
            break;

        case UiCommand::OpenAbout:
            openAboutView();
            break;

        case UiCommand::CloseAbout:
            closeAboutView();
            break;

        case UiCommand::OpenFontPicker:
            openFontPickerView(true);
            break;

        case UiCommand::CloseFontPicker:
            closeFontPickerView();
            break;

        case UiCommand::FontPickerPrevPage:
            if (g_fontPickerPage > 0) {
                --g_fontPickerPage;
                g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
                g_hal.flushCanvas(false, false);
            }
            break;

        case UiCommand::FontPickerNextPage: {
            const size_t perPage    = g_ui.getFontPickerItemsPerPage(g_hal.width(), g_hal.height());
            const size_t totalPages = std::max<size_t>(1, (g_fonts.getAvailableFonts().size() + perPage - 1) / perPage);
            if (g_fontPickerPage + 1 < totalPages) {
                ++g_fontPickerPage;
                g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
                g_hal.flushCanvas(false, false);
            }
            break;
        }

        case UiCommand::FontPickerRescan: {
            g_fontPickerNotice = "正在重新掃描 SD:/fonts…";
            g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
            g_hal.flushCanvas(false, false);

            const bool ok      = safeRemountSdAndRestoreFont();
            g_fontPickerNotice = ok ? "已更新字型清單" : "偵測不到 SD 卡，請檢查插槽";
            g_fontPickerPage   = 0;
            g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
            g_hal.flushCanvas(false, false);
            break;
        }

        case UiCommand::FontPickerSelectFont: {
            const auto& fontList = g_fonts.getAvailableFonts();
            const size_t idx     = static_cast<size_t>(hit.payload);
            if (idx < fontList.size() && fontList[idx].supported) {
                const std::string targetPath = fontList[idx].path;
                if (targetPath == g_fonts.getCurrentFontPath()) {
                    closeFontPickerView();
                    break;
                }

                // Instant visual feedback before loading TTF (especially <=4MB PSRAM preloads)
                {
                    M5Canvas& canvas = g_hal.canvas();
                    const int32_t bw = std::min<int32_t>(g_hal.width() - 60, 320);
                    const int32_t bh = 54;
                    const int32_t bx = (g_hal.width() - bw) / 2;
                    const int32_t by = (g_hal.height() - bh) / 2;
                    canvas.fillRoundRect(bx, by, bw, bh, 8, TFT_BLACK);
                    g_fonts.drawUiText("正在載入字型…", g_hal.width() / 2, by + 15, 24, TFT_WHITE, TFT_BLACK, false, true, true);
                    g_hal.flushCanvas(false, false);
                }

                const bool ok            = g_fonts.loadFontByPath(targetPath, g_hal.isSdMounted());
                g_settings.fontPath      = g_fonts.getCurrentFontPath();
                g_store.saveSettings(g_settings);
                if (g_prevModeBeforeFontPicker != UiMode::Bookshelf && g_reader.isOpen()) {
                    saveActiveReadingProgress(); // Per-book font
                }
                g_fontFullRefreshPending = true;
                VBOOK_LOGI("FONT",
                           "Select '%s' -> %s (active='%s', note='%s')",
                           targetPath.c_str(),
                           ok ? "OK" : "FAIL",
                           g_fonts.getCurrentFontPath().c_str(),
                           g_fonts.getLastLoadNote().c_str());

                const std::string& note = g_fonts.getLastLoadNote();
                if (!ok || !note.empty()) {
                    g_fontPickerNotice = note.empty() ? "字型載入失敗，改用內建字" : note;
                    g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
                    g_hal.flushCanvas(false, false);
                } else if (g_prevModeBeforeFontPicker == UiMode::Bookshelf || !g_reader.isOpen()) {
                    g_fontPickerNotice = std::string("已套用：") + g_fonts.getFontLabel();
                    g_ui.renderFontPicker(g_hal, g_fonts, g_fontPickerPage, g_fontPickerNotice);
                    g_hal.flushCanvas(false, false);
                } else {
                    // Came from Reading / OverlayMenu -> jump straight back to book page with crisp full refresh!
                    applyDeferredReflowAndRender(true);
                }
            }
            break;
        }

        case UiCommand::None:
        default:
            break;
    }
}

void checkIdlePowerSaving() {
    if (g_uiMode == UiMode::WifiTransfer ||
        g_uiMode == UiMode::UsbPrompt ||
        g_uiMode == UiMode::UsbStorage ||
        g_settings.sleepTimeoutMin == 0) {
        return;
    }

    // Never auto-sleep (neither Stage 1 Light Sleep nor Stage 2 Deep Sleep) while USB-powered
    // or charging. Refresh idle timestamp so unplugging USB starts a fresh countdown.
    if (g_hal.isUsbOrCharging()) {
        g_lastActivityMs = millis();
        return;
    }

    const uint64_t idleMs      = static_cast<uint64_t>(millis() - g_lastActivityMs);
    const uint64_t deepLimitMs = static_cast<uint64_t>(g_settings.sleepTimeoutMin) * 60ULL * 1000ULL;

    if (idleMs >= deepLimitMs) {
        performDeepSleepNow();
    }

    if (g_uiMode == UiMode::Reading && idleMs >= kLightSleepIdleThresholdMs) {
        const uint64_t remainingMs = deepLimitMs - idleMs;
        if (remainingMs > 2000) {
            SdLogger::instance().setSdReady(false);
            g_fonts.releaseSdHandle();
            const bool wokenByTouch = g_hal.enterTouchLightSleep(remainingMs);
            if (wokenByTouch) {
                safeRemountSdAndRestoreFont(false);
                g_lastActivityMs = millis();
            } else {
                performDeepSleepNow();
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// USB serial diagnostics (single-character commands; see handleSerialCommand)
// ---------------------------------------------------------------------------------------------

// Records the boot timeline in the SD log (one "[BOOT] perf ..." line) and keeps it for 'S'.
void logBootPerf() {
    const HalPaperS3::BeginPerf& bp = g_hal.getBeginPerf();
    char buf[300];
    std::snprintf(buf,
                  sizeof(buf),
                  "perf ms: setup=%lu hal=%lu(m5 %lu, canvas %lu, sd %lu) font=%lu(load %lu) shown=%lu post=%lu"
                  " | book=%d open=%lu chapter=%lu paginate=%lu render=%lu glyphs=%lu miss=%lu missMs=%lu sdSectors=%lu",
                  static_cast<unsigned long>(g_bootPerf.setupMs),
                  static_cast<unsigned long>(g_bootPerf.halMs),
                  static_cast<unsigned long>(bp.m5Ms),
                  static_cast<unsigned long>(bp.canvasMs),
                  static_cast<unsigned long>(bp.sdMs),
                  static_cast<unsigned long>(g_bootPerf.fontMs),
                  static_cast<unsigned long>(g_bootPerf.fontLoadMs),
                  static_cast<unsigned long>(g_bootPerf.shownMs),
                  static_cast<unsigned long>(g_bootPerf.postMs),
                  g_bootPerf.resumedBook ? 1 : 0,
                  static_cast<unsigned long>(g_bootPerf.openMs),
                  static_cast<unsigned long>(g_bootPerf.chapterMs),
                  static_cast<unsigned long>(g_bootPerf.paginateMs),
                  static_cast<unsigned long>(g_bootPerf.renderMs),
                  static_cast<unsigned long>(g_bootPerf.glyphLookups),
                  static_cast<unsigned long>(g_bootPerf.glyphMisses),
                  static_cast<unsigned long>(g_bootPerf.glyphMissMs),
                  static_cast<unsigned long>(g_bootPerf.sdSectors));
    g_bootPerfLine = buf;
    VBOOK_LOGI("BOOT", "%s", buf);
}

void printDeviceState() {
    if (!g_bootPerfLine.empty()) {
        Serial.printf("[BOOTPERF] %s\n", g_bootPerfLine.c_str());
    }
    // Query heap diagnostics only on request, never in the page-turn path.
    constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const auto& cache = g_fonts.glyphCache();
    Serial.printf("[MEM] internalFreeKB=%u internalMinKB=%u internalLargestKB=%u psramLargestKB=%u"
                  " glyphCount=%u glyphUsedKB=%u glyphPoolKB=%u\n",
                  static_cast<unsigned>(heap_caps_get_free_size(internal) / 1024u),
                  static_cast<unsigned>(heap_caps_get_minimum_free_size(internal) / 1024u),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(internal) / 1024u),
                  static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024u),
                  static_cast<unsigned>(cache.size()),
                  static_cast<unsigned>(cache.usedBytes() / 1024u),
                  static_cast<unsigned>(cache.reservedBytes() / 1024u));
    Serial.printf("[STATE] fw=%s up=%lus mode=%u open=%d book='%s' ch=%u/%u page=%u/%u font='%s' ttf=%d size=%u orient=%u dir=%c"
                  " sd=%d psramFreeKB=%lu heapFreeKB=%lu\n",
                  kFirmwareVersion,
                  static_cast<unsigned long>(millis() / 1000UL),
                  static_cast<unsigned>(g_uiMode),
                  g_reader.isOpen() ? 1 : 0,
                  g_reader.isOpen() ? g_reader.getBookPath() : "",
                  static_cast<unsigned>(g_reader.getCurrentChapterIndex() + 1),
                  static_cast<unsigned>(g_reader.getChapterCount()),
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()),
                  g_fonts.getCurrentFontPath().c_str(),
                  g_fonts.isUsingTtf() ? 1 : 0,
                  static_cast<unsigned>(g_fonts.getFontSize()),
                  static_cast<unsigned>(g_hal.getOrientation()),
                  (g_textDirection == static_cast<uint8_t>(TextDirection::Horizontal)) ? 'H' : 'V',
                  g_hal.isSdMounted() ? 1 : 0,
                  static_cast<unsigned long>(g_hal.getFreePsramBytes() / 1024u),
                  static_cast<unsigned long>(g_hal.getFreeHeapBytes() / 1024u));
}

// Runs the background page preparation the way loop() does while the reader looks at a page.
// waitPrepared: keep going until the next page is fully prepared (or timeoutMs has passed);
// otherwise just for pauseMs.
void benchIdle(uint32_t pauseMs, bool waitPrepared, uint32_t timeoutMs) {
    const uint32_t startMs = millis();
    for (;;) {
        const bool worked      = serviceSpeculativeNextPage();
        const uint32_t elapsed = millis() - startMs;
        if (waitPrepared) {
            const bool prepared = speculativeMatchesNextPage() && g_hal.isSpeculativePushComplete();
            const bool nothing  = !g_hal.hasSpeculativeCanvas() || (g_currentPage + 1 >= g_pageOffsets.size());
            if (prepared || nothing || elapsed >= timeoutMs) {
                break;
            }
        } else if (elapsed >= pauseMs) {
            break;
        }
        if (!worked) {
            delay(2);
        }
    }
}

// Serial 'B' / 'b' / 'R': turns pages through the same code path as a tap and reports per-turn
// timing. Goes `turns` pages one way and the same number back, so the reading position and the
// saved progress end exactly where they started.
//   waitPrepared = true : pause like a reader would, until the next page has been prepared
//   waitPrepared = false: fixed pause of pauseMs between turns
void runPageTurnBenchmark(size_t turns, uint32_t pauseMs, bool waitPrepared) {
    if (!isReadingBookOpen() || g_pageOffsets.size() < 2) {
        Serial.printf("[BENCH] ERROR: open a book page first (mode=%u, pages=%u)\n",
                      static_cast<unsigned>(g_uiMode),
                      static_cast<unsigned>(g_pageOffsets.size()));
        return;
    }

    const size_t startPage = g_currentPage;
    const size_t lastPage  = g_pageOffsets.size() - 1;
    bool   forwardFirst    = true;
    size_t n               = std::min(turns, lastPage - startPage);
    if (n < 3 && startPage > n) {
        // Too close to the end of the chapter: go backwards first, then return.
        forwardFirst = false;
        n            = std::min(turns, startPage);
    }

    Serial.printf("[BENCH] BEGIN turns=%u pauseMs=%lu waitPrepared=%d first=%s startPage=%u/%u\n",
                  static_cast<unsigned>(n),
                  static_cast<unsigned long>(pauseMs),
                  waitPrepared ? 1 : 0,
                  forwardFirst ? "next" : "prev",
                  static_cast<unsigned>(startPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()));
    printDeviceState();

    g_hal.waitDisplayIdle();
    for (int pass = 0; pass < 2; ++pass) {
        const bool goNext = (pass == 0) ? forwardFirst : !forwardFirst;
        for (size_t i = 0; i < n; ++i) {
            benchIdle(pauseMs, waitPrepared && goNext, 30000);
            const uint32_t tapUs = micros();
            if (goNext) {
                goNextPage();
            } else {
                goPrevPage();
            }
            const uint32_t handlerUs = micros() - tapUs;
            const uint32_t startUs   = g_hal.getLastDisplayAtUs() - tapUs;
            const uint32_t waveUs    = g_hal.waitDisplayIdle();
            const uint32_t totalUs   = micros() - tapUs;
            Serial.printf("[BENCH] turn=%s i=%u page=%u path=%s tapToRefresh=%.1f handler=%.1f wave=%.1f tapToIdle=%.1f ms\n",
                          goNext ? "next" : "prev",
                          static_cast<unsigned>(i + 1),
                          static_cast<unsigned>(g_currentPage + 1),
                          g_lastTurnPrepared ? "prepared" : "direct",
                          startUs / 1000.0,
                          handlerUs / 1000.0,
                          waveUs / 1000.0,
                          totalUs / 1000.0);
        }
    }

    Serial.printf("[BENCH] END page=%u start=%u restored=%d\n",
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(startPage + 1),
                  (g_currentPage == startPage) ? 1 : 0);
    g_lastActivityMs = millis();
}

uint32_t fnv1aUpdate(uint32_t hash, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        hash ^= data[i];
        hash *= 16777619u;
    }
    return hash;
}

// Checksums of the page area (everything above the bottom status bar, whose text legitimately
// differs between the two paths): `canvas` is the page canvas, `panel` what the EPD panel
// buffer holds.
void pageAreaChecksums(uint32_t& canvasSum, uint32_t& panelSum) {
    const int32_t w    = g_hal.width();
    const int32_t rows = g_hal.height() - HalPaperS3::kBottomBarHeight;
    canvasSum          = 2166136261u;
    panelSum           = 2166136261u;

    const uint8_t* fb = static_cast<const uint8_t*>(g_hal.canvas().getBuffer());
    if (fb && g_hal.isGrayscale8Canvas()) {
        canvasSum = fnv1aUpdate(canvasSum, fb, static_cast<size_t>(w) * static_cast<size_t>(rows));
    }

    std::vector<uint8_t> row(static_cast<size_t>(w));
    for (int32_t y = 0; y < rows; ++y) {
        M5.Display.readRect(0, y, w, 1, row.data());
        panelSum = fnv1aUpdate(panelSum, row.data(), row.size());
    }
}

// Serial 'V': for the next `pages` pages, shows each one through the prepared path and then
// redraws the same page through the regular path, comparing the page canvas and the panel
// buffer between the two. Returns to the starting page afterwards.
void runPreparedPageVerify(size_t pages) {
    if (!isReadingBookOpen() || !g_hal.hasSpeculativeCanvas()) {
        Serial.printf("[VERIFY] ERROR: needs a book page and the off-screen canvas (mode=%u, canvas=%d)\n",
                      static_cast<unsigned>(g_uiMode),
                      g_hal.hasSpeculativeCanvas() ? 1 : 0);
        return;
    }
    const size_t startPage = g_currentPage;
    const size_t n         = std::min(pages, g_pageOffsets.size() - 1 - startPage);
    Serial.printf("[VERIFY] BEGIN pages=%u startPage=%u/%u\n",
                  static_cast<unsigned>(n),
                  static_cast<unsigned>(startPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()));

    unsigned passed = 0;
    unsigned failed = 0;
    g_hal.waitDisplayIdle();
    for (size_t i = 0; i < n; ++i) {
        benchIdle(0, true, 30000);
        goNextPage();
        const bool prepared = g_lastTurnPrepared;
        const bool full     = g_hal.getLastFlushPerf().fullRefresh;
        g_hal.waitDisplayIdle();
        uint32_t canvasA = 0;
        uint32_t panelA  = 0;
        pageAreaChecksums(canvasA, panelA);

        renderCurrentReadingPage(false, false); // Same page through the regular path
        g_hal.waitDisplayIdle();
        uint32_t canvasB = 0;
        uint32_t panelB  = 0;
        pageAreaChecksums(canvasB, panelB);

        // A full refresh converts with 16 gray levels instead of 1 bit, so only the canvas is
        // comparable for that turn.
        const bool canvasOk = (canvasA == canvasB);
        const bool panelOk  = full || (panelA == panelB);
        if (prepared && canvasOk && panelOk) {
            ++passed;
        } else {
            ++failed;
        }
        Serial.printf("[VERIFY] page=%u prepared=%d full=%d canvas=%s (%08lx/%08lx) panel=%s (%08lx/%08lx)\n",
                      static_cast<unsigned>(g_currentPage + 1),
                      prepared ? 1 : 0,
                      full ? 1 : 0,
                      canvasOk ? "same" : "DIFFERENT",
                      static_cast<unsigned long>(canvasA),
                      static_cast<unsigned long>(canvasB),
                      full ? "n/a" : (panelOk ? "same" : "DIFFERENT"),
                      static_cast<unsigned long>(panelA),
                      static_cast<unsigned long>(panelB));
    }

    while (g_currentPage > startPage) {
        goPrevPage();
        g_hal.waitDisplayIdle();
    }
    Serial.printf("[VERIFY] END passed=%u failed=%u page=%u start=%u\n",
                  passed,
                  failed,
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(startPage + 1));
    g_lastActivityMs = millis();
}

// Serial 'C': reloads the current font (which empties the glyph cache and the SD block cache,
// exactly as after boot or wake-up) and redraws the current page, to measure a fully cold render.
void runColdRenderTest() {
    if (!isReadingBookOpen()) {
        Serial.printf("[BENCH] ERROR: open a book page first (mode=%u)\n", static_cast<unsigned>(g_uiMode));
        return;
    }
    g_hal.waitDisplayIdle();
    g_fonts.unloadFont();
    const uint32_t loadStartUs = micros();
    g_fonts.loadPreferredOrFallback(g_settings.fontPath, g_hal.isSdMounted());
    Serial.printf("[BENCH] COLD fontLoad=%.1f ms font='%s'\n",
                  (micros() - loadStartUs) / 1000.0,
                  g_fonts.getCurrentFontPath().c_str());
    renderCurrentReadingPage(false, false);
    const uint32_t waveUs = g_hal.waitDisplayIdle();
    Serial.printf("[BENCH] COLD END wave=%.1f ms\n", waveUs / 1000.0);
    g_lastActivityMs = millis();
}

// Serial 'F': reads sectors of the open font both through the FatFs file API and directly by
// sector number, and compares them (checks the raw-sector font reader against the filesystem).
void runFontReadVerify() {
    uint32_t checked    = 0;
    uint32_t mismatches = 0;
    const uint32_t t0   = millis();
    const bool ran      = g_fonts.verifySdReads(300, checked, mismatches);
    Serial.printf("[FONTCHK] END sectors ran=%d raw=%d checked=%lu mismatches=%lu in %lu ms\n",
                  ran ? 1 : 0,
                  g_fonts.isRawSdMode() ? 1 : 0,
                  static_cast<unsigned long>(checked),
                  static_cast<unsigned long>(mismatches),
                  static_cast<unsigned long>(millis() - t0));
    g_lastActivityMs = millis();
}

// Serial 'G' / 'g': reloads the font from scratch, reading it through the FatFs file API ('G') or
// by raw sectors ('g'). With 'K' this compares what the two readers render.
void reloadFontForTest(bool forceFileApi) {
    g_hal.waitDisplayIdle();
    FontManager::setForceFileApi(forceFileApi);
    g_fonts.unloadFont();
    g_fonts.loadPreferredOrFallback(g_settings.fontPath, g_hal.isSdMounted());
    FontManager::setForceFileApi(false);
    Serial.printf("[FONTCHK] END reload raw=%d ttf=%d load=%lu ms\n",
                  g_fonts.isRawSdMode() ? 1 : 0,
                  g_fonts.isUsingTtf() ? 1 : 0,
                  static_cast<unsigned long>(g_fonts.getLastLoadMs()));
    g_lastActivityMs = millis();
}

// Serial 'K': redraws the current page and prints checksums of the page canvas and panel buffer.
void printPageChecksum() {
    if (!isReadingBookOpen()) {
        Serial.printf("[FONTCHK] ERROR: open a book page first (mode=%u)\n", static_cast<unsigned>(g_uiMode));
        return;
    }
    g_hal.waitDisplayIdle();
    renderCurrentReadingPage(false, false);
    g_hal.waitDisplayIdle();
    uint32_t canvasSum = 0;
    uint32_t panelSum  = 0;
    pageAreaChecksums(canvasSum, panelSum);
    Serial.printf("[FONTCHK] END page=%u/%u ch=%u raw=%d canvas=%08lx panel=%08lx glyphs=%lu miss=%lu\n",
                  static_cast<unsigned>(g_currentPage + 1),
                  static_cast<unsigned>(g_pageOffsets.size()),
                  static_cast<unsigned>(g_reader.getCurrentChapterIndex() + 1),
                  g_fonts.isRawSdMode() ? 1 : 0,
                  static_cast<unsigned long>(canvasSum),
                  static_cast<unsigned long>(panelSum),
                  static_cast<unsigned long>(g_pagePerf.glyphLookups),
                  static_cast<unsigned long>(g_pagePerf.glyphMisses));
    g_lastActivityMs = millis();
}

// Serial 'W': runs the same steps as waking from the 2-minute light sleep (release the font's SD
// handle, remount the SD card, restore the font) without actually sleeping, and times them.
// 'w' does the same but pretends the font file was replaced meanwhile (as can happen in USB
// drive mode), which must end in a full font reload.
void runWakePathTest(bool pretendFontChanged) {
    if (!isReadingBookOpen()) {
        Serial.printf("[WAKE] ERROR: open a book page first (mode=%u)\n", static_cast<unsigned>(g_uiMode));
        return;
    }
    g_hal.waitDisplayIdle();
    const uint32_t t0 = micros();
    SdLogger::instance().setSdReady(false);
    g_fonts.releaseSdHandle();
    if (pretendFontChanged) {
        FontManager::debugMarkFontFileChanged();
    }
    const uint32_t t1 = micros();
    const bool ok     = safeRemountSdAndRestoreFont(false);
    const uint32_t t2 = micros();
    Serial.printf("[WAKE] END release=%.1f restore=%.1f ms ok=%d ttf=%d\n",
                  (t1 - t0) / 1000.0,
                  (t2 - t1) / 1000.0,
                  ok ? 1 : 0,
                  g_fonts.isUsingTtf() ? 1 : 0);
    g_lastActivityMs = millis();
}

// Serial 'M...;': read-only look at how things are stored on the SD card (filesystem diagnostics).
//   M;                  volume layout and where the active log file is stored
//   M/path;             where that file is stored
//   M<sector>,<n>;      hex dump of n raw sectors
//   Mc<cluster>,<n>;    FAT entries (both copies) of n clusters and the start of each one's data
void runSdInspect() {
    char arg[96];
    size_t len              = 0;
    const uint32_t deadline = millis() + 400;
    while (millis() < deadline && len < sizeof(arg) - 1) {
        if (!Serial.available()) {
            delay(2);
            continue;
        }
        const int c = Serial.read();
        if (c == ';' || c == '\n' || c == '\r') {
            break;
        }
        arg[len++] = static_cast<char>(c);
    }
    arg[len] = 0;
    g_lastActivityMs = millis();

    fs::SdVolumeGeometry geo;
    if (!g_hal.isSdMounted() || !SD.volumeGeometry(geo)) {
        Serial.println("[SDINSP] END error: SD not mounted");
        return;
    }
    uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!buf) {
        Serial.println("[SDINSP] END error: no memory");
        return;
    }

    if (len == 0 || arg[0] == '/') {
        const std::string path = (len == 0) ? SdLogger::getLogPath(0) : std::string(arg);
        Serial.printf("[SDINSP] volume FAT%u spc=%lu fat@%lu x%lu (%lu sectors each) data@%lu clusters=%lu free=%lu lastAlloc=%lu\n",
                      static_cast<unsigned>(geo.fatType),
                      static_cast<unsigned long>(geo.sectorsPerCluster),
                      static_cast<unsigned long>(geo.fatFirstSector),
                      static_cast<unsigned long>(geo.fatCopies),
                      static_cast<unsigned long>(geo.fatSectors),
                      static_cast<unsigned long>(geo.dataFirstSector),
                      static_cast<unsigned long>(geo.clusterEntries - 2),
                      static_cast<unsigned long>(geo.freeClusters),
                      static_cast<unsigned long>(geo.lastAllocated));
        fs::SdFileMap map;
        if (!SD.mapFile(path.c_str(), map)) {
            Serial.printf("[SDINSP] END error: cannot map '%s'\n", path.c_str());
        } else {
            Serial.printf("[SDINSP] file '%s' size=%lu stamp=%08lx extents=%u\n",
                          path.c_str(),
                          static_cast<unsigned long>(map.fileSize),
                          static_cast<unsigned long>(map.timestamp),
                          static_cast<unsigned>(map.extents.size()));
            for (const auto& e : map.extents) {
                Serial.printf("[SDINSP]   sector=%lu count=%lu cluster=%lu\n",
                              static_cast<unsigned long>(e.firstSector),
                              static_cast<unsigned long>(e.sectorCount),
                              static_cast<unsigned long>((e.firstSector - geo.dataFirstSector) / geo.sectorsPerCluster + 2));
            }
            Serial.println("[SDINSP] END map");
        }
    } else if (arg[0] == 'c' || arg[0] == 'C') {
        unsigned long clst = 0;
        unsigned long n    = 1;
        std::sscanf(arg + 1, "%lu,%lu", &clst, &n);
        n = std::min<unsigned long>(n, 64);
        for (unsigned long i = 0; i < n; ++i) {
            const uint32_t c = static_cast<uint32_t>(clst + i);
            if (geo.fatType != 32 || c < 2 || c >= geo.clusterEntries) {
                Serial.printf("[SDINSP] cluster %lu: out of range / not FAT32\n", static_cast<unsigned long>(c));
                continue;
            }
            const uint32_t fatSec = geo.fatFirstSector + (c * 4u) / 512u;
            const uint32_t fatOff = (c * 4u) % 512u;
            uint32_t e1           = 0xDEADBEEF;
            uint32_t e2           = 0xDEADBEEF;
            if (SD.readRAW(buf, fatSec)) {
                std::memcpy(&e1, buf + fatOff, 4);
            }
            if (geo.fatCopies > 1 && SD.readRAW(buf, fatSec + geo.fatSectors)) {
                std::memcpy(&e2, buf + fatOff, 4);
            }
            const uint32_t dataSec = geo.dataFirstSector + (c - 2u) * geo.sectorsPerCluster;
            const bool rd          = SD.readRAW(buf, dataSec);
            Serial.printf("[SDINSP] cluster %lu fat1=%08lx fat2=%08lx sector=%lu rd=%d head=",
                          static_cast<unsigned long>(c),
                          static_cast<unsigned long>(e1),
                          static_cast<unsigned long>(e2),
                          static_cast<unsigned long>(dataSec),
                          rd ? 1 : 0);
            for (int k = 0; k < 96; ++k) {
                Serial.printf("%02x", buf[k]);
            }
            Serial.println();
        }
        Serial.println("[SDINSP] END clusters");
    } else {
        unsigned long sector = 0;
        unsigned long n      = 1;
        std::sscanf(arg, "%lu,%lu", &sector, &n);
        n = std::min<unsigned long>(n, 64);
        for (unsigned long i = 0; i < n; ++i) {
            const bool rd = SD.readRAW(buf, static_cast<uint32_t>(sector + i));
            Serial.printf("[SDINSP] sector %lu rd=%d\n", sector + i, rd ? 1 : 0);
            for (int row = 0; rd && row < 32; ++row) {
                Serial.printf("[SDINSP] %03x:", row * 16);
                for (int k = 0; k < 16; ++k) {
                    Serial.printf(" %02x", buf[row * 16 + k]);
                }
                Serial.println();
            }
        }
        Serial.println("[SDINSP] END sectors");
    }
    free(buf);
}

// Single-character diagnostic commands over the USB serial port:
//   L = dump power state, SD driver counters and the SD log     S = print reader state
//   N / P = next / previous page (same as a tap)                C = cold-cache render test
//   B = page-turn benchmark, pausing until the next page has been prepared (normal reading)
//   b = same with a fixed 150 ms pause (turning faster than pages can be prepared)
//   R = same with a fixed 600 ms pause (turning while the next page is half prepared)
//   V = check that prepared pages are pixel-identical to regularly drawn ones
//   W = time the light-sleep wake path (without sleeping)       X = restart (to time a boot)
//   w = same as W, pretending the font file was replaced meanwhile (must reload the font)
//   F = compare raw-sector font reads with FatFs reads          K = redraw page, print checksums
//   G / g = reload the font cold through the file API / by raw sectors
void handleSerialCommand(int ch) {
    switch (ch) {
        case 'L':
        case 'l': {
            const int32_t mv = g_hal.getBatteryVoltageMv();
            const BatteryState bs = g_hal.getBatteryState();
            const char* bsStr = (bs == BatteryState::Charging) ? "CHG" : (bs == BatteryState::Full ? "FULL" : "DISCHG");
            Serial.printf("[PWR_DIAG] usbOrChg=%d charging=%d usbHost=%d bat=%ld%% batMv=%ldmV state=%s rawM5=%d%% sleepMin=%u idleSec=%lu\n",
                          g_hal.isUsbOrCharging() ? 1 : 0,
                          g_hal.isBatteryCharging() ? 1 : 0,
                          UsbMassStorage::isUsbHostActive() ? 1 : 0,
                          static_cast<long>(g_hal.getBatteryPercent()),
                          static_cast<long>(mv),
                          bsStr,
                          static_cast<int>(M5.Power.getBatteryLevel()),
                          static_cast<unsigned>(g_settings.sleepTimeoutMin),
                          static_cast<unsigned long>((millis() - g_lastActivityMs) / 1000UL));
            SdLogger::instance().dumpToSerial();
            break;
        }

        case 'S':
        case 's':
            printDeviceState();
            break;

        case 'N':
        case 'n':
        case 'P':
        case 'p':
            if (isReadingBookOpen()) {
                g_lastActivityMs = millis();
                if (ch == 'N' || ch == 'n') {
                    goNextPage();
                } else {
                    goPrevPage();
                }
            } else {
                Serial.printf("[STATE] ignored '%c': not on a book page (mode=%u)\n",
                              static_cast<char>(ch),
                              static_cast<unsigned>(g_uiMode));
            }
            break;

        case 'B':
            runPageTurnBenchmark(10, 150, true);
            break;

        case 'b':
            runPageTurnBenchmark(10, 150, false);
            break;

        case 'R':
        case 'r':
            runPageTurnBenchmark(10, 600, false);
            break;

        case 'V':
        case 'v':
            runPreparedPageVerify(10);
            break;

        case 'W':
            runWakePathTest(false);
            break;

        case 'w':
            runWakePathTest(true);
            break;

        case 'F':
        case 'f':
            runFontReadVerify();
            break;

        case 'G':
            reloadFontForTest(true);
            break;

        case 'g':
            reloadFontForTest(false);
            break;

        case 'K':
        case 'k':
            printPageChecksum();
            break;

        case 'X':
        case 'x':
            Serial.println("[STATE] restarting on request");
            Serial.flush();
            delay(100);
            ESP.restart();
            break;

        case 'M':
        case 'm':
            runSdInspect();
            break;

        case 'C':
        case 'c':
            runColdRenderTest();
            break;

        default:
            break;
    }
}

} // namespace

void setup() {
    g_bootPerf.setupMs = millis();
    Serial.begin(115200);
    Serial.printf("\n=== Project V-Book %s: M5Stack PaperS3 EPUB & USB-MSC Reader (resetReason=%d) ===\n",
                  kFirmwareVersion,
                  static_cast<int>(esp_reset_reason()));

    g_usbMsc.begin();
    g_store.loadSettings(g_settings);
    g_reader.setScToTcMode(g_settings.scToTcMode);

    if (!g_hal.begin(g_settings.orientation)) {
        Serial.println("[V-Book] FATAL: HAL initialization failed.");
        return;
    }
    g_bootPerf.halMs = millis();
    SdLogger::instance().setSdReady(g_hal.isSdMounted());
    VBOOK_LOGI("BOOT",
               "V-Book %s started (reset=%d rom=%d/%d, sd=%d, sdFreq=%luMHz, psramFree=%luKB, heapFree=%luKB)",
               kFirmwareVersion,
               static_cast<int>(esp_reset_reason()),
               static_cast<int>(esp_rom_get_reset_reason(0)),
               static_cast<int>(esp_rom_get_reset_reason(1)),
               g_hal.isSdMounted() ? 1 : 0,
               static_cast<unsigned long>(g_hal.getSdFreqHz() / 1000000UL),
               static_cast<unsigned long>(g_hal.getFreePsramBytes() / 1024u),
               static_cast<unsigned long>(g_hal.getFreeHeapBytes() / 1024u));
    g_hal.setFullRefreshInterval(g_settings.fullRefreshInterval);

    g_fonts.begin(g_hal.canvas(),
                  g_hal.isSdMounted(),
                  g_settings.fontPath.c_str(),
                  g_settings.fontSize,
                  FontManager::kDefaultCacheBytes);
    if (g_hal.isSdMounted()) {
        g_settings.fontPath = g_fonts.getCurrentFontPath();
    }
    g_bootPerf.fontMs     = millis();
    g_bootPerf.fontLoadMs = g_fonts.getLastLoadMs();

    bool resumed = false;
    if (!g_settings.lastBookPath.empty()) {
        resumed = openBookAndResume(g_settings.lastBookPath, true);
        if (!resumed && g_hal.isSdMounted()) {
            // Clear broken/deleted lastBookPath so future boots don't repeatedly fail & remount SD
            VBOOK_LOGW("BOOT", "Clearing unreadable lastBookPath '%s'", g_settings.lastBookPath.c_str());
            g_settings.lastBookPath.clear();
            g_store.saveSettings(g_settings);
        }
    }

    if (!resumed) {
        const auto bootBooks = EpubStreamReader::scanBooks(g_hal.isSdMounted(), "/books");
        if (g_hal.isSdMounted() && bootBooks.size() > 1) {
            openBookshelfView(true);
        } else {
            openBookAndResume(EpubStreamReader::kDemoBookPath, true);
        }
    }
    g_bootPerf.shownMs      = millis();
    g_bootPerf.resumedBook  = resumed;
    g_bootPerf.glyphLookups = g_pagePerf.glyphLookups;
    g_bootPerf.glyphMisses  = g_pagePerf.glyphMisses;
    g_bootPerf.glyphMissMs  = g_pagePerf.glyphMissUs / 1000u;
    g_bootPerf.sdSectors    = g_pagePerf.sdSectors;

    // Not needed to show the first screen, so done while the panel is already refreshing:
    // the font list for the font picker, and the directory inventories for the SD log.
    g_fonts.scanAvailableFonts(g_hal.isSdMounted(), "/fonts");
    SdLogger::instance().logDirInventory("BOOT", "/fonts");
    SdLogger::instance().logDirInventory("BOOT", "/books");
    g_bootPerf.postMs = millis();
    logBootPerf();

    g_lastActivityMs   = millis();
    g_lastBatteryState = g_hal.getBatteryState();
    g_lastBatteryPct   = g_hal.getBatteryPercent();
    g_lastBatPollMs    = g_lastActivityMs;
    g_lastChgPctPollMs = g_lastActivityMs;
}

void pollBatteryStateChange() {
    if (g_uiMode == UiMode::UsbStorage ||
        g_uiMode == UiMode::WifiTransfer ||
        g_uiMode == UiMode::UsbPrompt) {
        return;
    }

    const uint32_t now = millis();
    if (now - g_lastBatPollMs < kBatteryStatePollMs) {
        return;
    }
    g_lastBatPollMs = now;

    const BatteryState curState = g_hal.getBatteryState();
    bool needRefresh            = (curState != g_lastBatteryState);

    if (needRefresh) {
        // Brief settle after plug/unplug so VBAT ADC stabilizes before reading
        delay(250);
    } else if (curState == BatteryState::Charging && (now - g_lastChgPctPollMs >= kChargingPctPollMs)) {
        g_lastChgPctPollMs = now;
        const int32_t curPct = g_hal.getBatteryPercent();
        if (g_lastBatteryPct < 0 || std::abs(curPct - g_lastBatteryPct) >= 2) {
            needRefresh = true;
        }
    }

    if (!needRefresh) {
        return;
    }

    g_lastBatteryState = g_hal.getBatteryState();
    g_lastBatteryPct   = g_hal.getBatteryPercent();
    g_lastChgPctPollMs = millis();

    if (g_uiMode == UiMode::Reading && g_reader.isOpen()) {
        // Fast partial update of bottom status bar only (zero flash, book text untouched)
        g_ui.drawReadingBottomBar(g_hal, g_fonts, g_lastLayoutTimeMs, g_lastTurnPrepared);
        g_hal.flushCanvas(false, false);
        g_spec.rendered = false; // Re-prepare next page with updated battery label when idle
    } else if (g_uiMode == UiMode::Bookshelf) {
        g_ui.renderBookshelf(g_hal,
                             g_fonts,
                             g_shelfBooks,
                             g_reader.isOpen(),
                             g_shelfPage,
                             g_shelfNotice,
                             getCurrentShelfDirTitle());
        g_hal.flushCanvas(false, false);
    } else if (g_uiMode == UiMode::About) {
        g_lastAboutInfo.batteryPercent = g_lastBatteryPct;
        g_lastAboutInfo.batteryMv      = g_hal.getBatteryVoltageMv();
        g_lastAboutInfo.batteryState   = g_lastBatteryState;
        g_lastAboutInfo.usbConnected   = g_hal.isUsbOrCharging();
        g_ui.renderAbout(g_hal, g_fonts, g_lastAboutInfo);
        g_hal.flushCanvas(false, false);
    }
}

void loop() {
    // USB serial diagnostic commands (see handleSerialCommand)
    while (Serial.available() > 0) {
        handleSerialCommand(Serial.read());
    }

    // Poll touch FIRST so tapping Exit during Wi-Fi Transfer responds immediately without waiting for HTTP
    const TouchPointInfo touch = g_hal.pollTouch();
    if (touch.tapped) {
        g_lastActivityMs = millis();
        Serial.printf("[Touch] mode=%u x=%ld y=%ld action=%u\n",
                      static_cast<unsigned>(g_uiMode),
                      static_cast<long>(touch.x),
                      static_cast<long>(touch.y),
                      static_cast<unsigned>(touch.action));

        if (g_uiMode == UiMode::Reading) {
            switch (touch.action) {
                case TouchAction::NextPage:
                    // Hal zones assume vertical (right-to-left): left=next, right=prev.
                    // Horizontal text reads left-to-right, so mirror the zones.
                    if (g_textDirection == static_cast<uint8_t>(TextDirection::Horizontal)) {
                        goPrevPage();
                    } else {
                        goNextPage();
                    }
                    break;
                case TouchAction::PrevPage:
                    if (g_textDirection == static_cast<uint8_t>(TextDirection::Horizontal)) {
                        goNextPage();
                    } else {
                        goPrevPage();
                    }
                    break;
                case TouchAction::CenterMenu:
                    renderOverlayFast();
                    break;
                case TouchAction::TopBar:
                    if (touch.x >= (g_hal.width() / 2)) {
                        openJumpModal();
                    } else {
                        renderOverlayFast();
                    }
                    break;
                case TouchAction::BottomBar:
                    renderCurrentReadingPage(true, false);
                    break;
                case TouchAction::None:
                default:
                    break;
            }
        } else {
            const UiHitResult hit = g_ui.hitTest(g_uiMode, touch.x, touch.y);
            if (hit.command != UiCommand::None) {
                handleUiCommand(hit);
            }
        }
    } else {
        checkIdlePowerSaving();
    }

    if (g_uiMode == UiMode::WifiTransfer) {
        if (g_wifi.poll()) {
            g_ui.renderWifiTransfer(g_hal, g_fonts, g_wifi.getStatus());
            g_hal.flushCanvas(false, false);
        }
    }

    // Monitor USB host connection for 3-second Mass Storage prompt & live MSC status
    if (g_uiMode == UiMode::UsbStorage) {
        if (g_usbMsc.wasHostEjected() && !g_usbHostEjectedShown) {
            g_usbHostEjectedShown = true;
            g_ui.renderUsbStorage(g_hal, g_fonts, true, g_usbCardSizeMb);
            g_hal.flushCanvas(false, false);
        }
        if (!UsbMassStorage::isUsbHostActive()) {
            if (g_usbHostLostSinceMs == 0) {
                g_usbHostLostSinceMs = millis();
            } else if (millis() - g_usbHostLostSinceMs >= kUsbUnplugAutoExitMs) {
                Serial.println("[V-Book] USB cable unplugged during MSC -> auto-exiting.");
                exitUsbStorageMode();
            }
        } else {
            g_usbHostLostSinceMs = 0;
        }
    } else if (g_uiMode == UiMode::UsbPrompt) {
        if (!UsbMassStorage::isUsbHostActive() ||
            (millis() - g_usbPromptStartMs >= kUsbPromptTimeoutMs)) {
            dismissUsbPrompt();
        }
    } else if (g_uiMode != UiMode::WifiTransfer && g_hal.isSdMounted()) {
        if (g_usbMsc.consumePluggedEvent() && UsbMassStorage::isUsbHostActive()) {
            const uint32_t now = millis();
            if (static_cast<int32_t>(now - g_usbSuppressPromptUntilMs) >= 0) {
                openUsbPromptModal();
            }
        }
    }

    // Auto-refresh battery/charging label promptly when USB/charger is plugged, unplugged, or reaches Full
    pollBatteryStateChange();

    // While a book page is on screen and nobody is touching it, prepare the next page.
    // Each call does one step (draw the page, or convert one band) and keeps polling touch
    // while it works, stopping as soon as the reader taps.
    const bool backgroundWork = !touch.tapped && serviceSpeculativeNextPage();

    delay(backgroundWork ? 1 : ((g_uiMode == UiMode::WifiTransfer) ? 2 : 8));
}
