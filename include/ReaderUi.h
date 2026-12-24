#pragma once

#include "HalPaperS3.h"
#include "FontManager.h"
#include "EpubStreamReader.h"
#include "SettingsStore.h"
#include "WifiTransferServer.h"

#include <cstdint>
#include <string>
#include <vector>

namespace vbook {

enum class UiMode : uint8_t {
    Reading = 0,
    OverlayMenu,
    JumpModal,
    TocModal,
    Bookshelf,
    WifiTransfer,
    UsbPrompt,
    UsbStorage,
    About,
    FontPicker
};

enum class UiCommand : uint8_t {
    None = 0,
    CloseOverlay,
    SetFontSize,       // payload = font size px (24, 28, 32, 36, 40)
    SetLineSpacing,    // payload = 0 (tight), 1 (normal), 2 (loose)
    SetScToTcMode,     // payload = 0 (Auto), 1 (AlwaysOn), 2 (Off)
    SetTextDirection,  // payload = 0 (Vertical), 1 (Horizontal); per book
    SetSleepTimeout,   // payload = minutes (0, 5, 10, 30)
    CycleFontPrev,
    CycleFontNext,
    ToggleOrientation,
    ForceFullRefresh,
    SleepNow,
    OpenToc,
    OpenBookshelf,
    OpenWifiTransfer,
    CloseWifiTransfer,
    TocPrevPage,
    TocNextPage,
    TocSelectChapter,  // payload = chapter index
    ShelfPrevPage,
    ShelfNextPage,
    ShelfSelectBook,   // payload = index in scanned list (folder or book)
    ShelfParentDir,    // return from /books/<collection> to /books root
    ShelfRescan,
    ShelfResumeCurrent,
    JumpChapterDelta,  // payload = signed chapter delta (-5, -1, +1, +5)
    JumpPageDelta,     // payload = signed page delta (-10, -1, +1, +10)
    JumpDigit,         // payload = 0..9
    JumpBackspace,
    JumpClear,
    JumpFirstPage,
    JumpLastPage,
    JumpConfirm,
    UsbPromptAccept,
    UsbPromptDecline,
    UsbStorageExit,
    OpenAbout,
    CloseAbout,
    OpenFontPicker,
    CloseFontPicker,
    FontPickerPrevPage,
    FontPickerNextPage,
    FontPickerSelectFont, // payload = index in FontManager::getAvailableFonts()
    FontPickerRescan
};

struct JumpModalState {
    size_t   targetChapter     = 0;     // 0-based
    size_t   totalChapters     = 1;
    size_t   currentChapter    = 0;     // active chapter in reader
    size_t   currentTotalPages = 1;     // known total pages of currentChapter
    uint32_t inputPage         = 1;     // 1-based page input (0 = cleared)
    bool     typingFresh       = true;  // first digit replaces initial value
    bool     goLastPage        = false; // true if "末頁" selected on another chapter
};

struct UiHitResult {
    UiCommand command = UiCommand::None;
    int32_t   payload = 0;
};

struct BookshelfItemView {
    BookEntry    entry;
    BookProgress progress;
    bool         isCurrentBook = false;
};

struct AboutInfo {
    std::string appVersion;
    std::string buildDate;
    std::string author;
    std::string chipModel;
    uint32_t    cpuFreqMhz     = 240;
    uint32_t    flashSizeMb    = 16;
    uint32_t    psramTotalKb   = 0;
    uint32_t    psramFreeKb    = 0;
    uint32_t    heapTotalKb    = 0;
    uint32_t    heapFreeKb     = 0;
    bool        sdMounted      = false;
    uint64_t    sdCardBytes    = 0;
    uint64_t    sdTotalBytes   = 0;
    uint64_t    sdUsedBytes    = 0;
    uint32_t    bookCount      = 0;
    int32_t      batteryPercent = 0;
    int32_t      batteryMv      = 0;
    BatteryState batteryState   = BatteryState::Discharging;
    bool         usbConnected   = false;
    std::string activeFont;
    std::string orientationStr;
    uint32_t    uptimeSec      = 0;
};

class ReaderUi {
public:
    ReaderUi();

    // Draw large, crisp 24px top & bottom bars onto the reading canvas.
    // preRendered marks a page that was laid out ahead of time in the background: the status bar
    // then shows "預繪 Nms" (time spent preparing it) instead of "翻頁 Nms".
    void drawReadingChrome(HalPaperS3& hal,
                           FontManager& fonts,
                           const EpubStreamReader& reader,
                           size_t currentPage,
                           size_t totalPages,
                           uint32_t renderTimeMs,
                           bool preRendered = false) const;

    // Redraw only the bottom status bar on the current reading canvas (used on charge/unplug auto-refresh)
    void drawReadingBottomBar(HalPaperS3& hal,
                              FontManager& fonts,
                              uint32_t renderTimeMs,
                              bool preRendered = false) const;

    // Overlay a crisp sleep banner at the bottom while preserving book page on E-Ink
    void drawSleepBanner(HalPaperS3& hal, FontManager& fonts) const;

    // Draw floating settings menu centered over the current canvas content
    void renderOverlayMenu(HalPaperS3& hal,
                           FontManager& fonts,
                           const ReaderSettings& settings,
                           uint8_t textDirection = 0); // TextDirection of the open book

    // Draw floating Quick Jump (Chapter + Page numpad) modal over the reading canvas
    void renderJumpModal(HalPaperS3& hal,
                         FontManager& fonts,
                         const JumpModalState& state);

    // Draw full-screen Table of Contents modal
    void renderTocModal(HalPaperS3& hal,
                        FontManager& fonts,
                        const EpubStreamReader& reader,
                        size_t tocPage);

    // Draw full-screen Bookshelf screen (Portrait-first two-row header + two-line cards)
    // Pass non-empty currentDirTitle when inside a 1-level collection subfolder (/books/<name>).
    void renderBookshelf(HalPaperS3& hal,
                         FontManager& fonts,
                         const std::vector<BookshelfItemView>& books,
                         bool hasActiveBook,
                         size_t shelfPage,
                         const std::string& noticeMsg = "",
                         const std::string& currentDirTitle = "");

    // Draw full-screen Wi-Fi Transfer screen with QR codes & upload telemetry
    void renderWifiTransfer(HalPaperS3& hal,
                            FontManager& fonts,
                            const WifiTransferStatus& status);

    // Draw floating USB Mass Storage confirmation prompt (default No, 3s auto-skip)
    void renderUsbPrompt(HalPaperS3& hal, FontManager& fonts);

    // Draw dedicated full-screen USB Mass Storage screen (single Exit button, zero SD access)
    void renderUsbStorage(HalPaperS3& hal,
                          FontManager& fonts,
                          bool hostEjected,
                          uint32_t cardSizeMb);

    // Draw full-screen About / System Info screen (version, build date, author, SD & memory telemetry)
    void renderAbout(HalPaperS3& hal,
                     FontManager& fonts,
                     const AboutInfo& info);

    // Draw full-screen Font Picker screen (list SD:/fonts + built-in font with size & format tags)
    void renderFontPicker(HalPaperS3& hal,
                          FontManager& fonts,
                          size_t pickerPage,
                          const std::string& noticeMsg = "");

    UiHitResult hitTest(UiMode mode, int32_t x, int32_t y) const;

    size_t getTocItemsPerPage(int32_t screenHeight) const;
    size_t getShelfItemsPerPage(int32_t screenWidth,
                                int32_t screenHeight,
                                bool hasNotice,
                                bool inSubDir = false) const;
    size_t getFontPickerItemsPerPage(int32_t screenWidth, int32_t screenHeight) const;

private:
    struct Rect {
        int32_t x = 0;
        int32_t y = 0;
        int32_t w = 0;
        int32_t h = 0;

        bool contains(int32_t px, int32_t py) const {
            return (px >= x && px < (x + w) && py >= y && py < (y + h));
        }
    };

    struct ButtonHitbox {
        Rect      rect;
        UiCommand command;
        int32_t   payload;
    };

    void clearButtons();
    void drawButton(M5Canvas& canvas,
                    FontManager& fonts,
                    const Rect& r,
                    const char* label,
                    uint16_t fontSize,
                    bool selected,
                    bool disabled,
                    UiCommand cmd,
                    int32_t payload = 0);

    static std::string truncateUtf8Display(const std::string& str, size_t maxChars);
    static std::string formatFileSize(uint32_t bytes);

    std::vector<ButtonHitbox> _buttons;
    Rect                      _overlayBounds;
};

} // namespace vbook
