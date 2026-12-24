#include "ReaderUi.h"
#include <algorithm>
#include <cstdio>

namespace vbook {

namespace {
constexpr uint16_t kLightGrayFill = 0xE71C;
constexpr uint16_t kMidGrayBorder = 0x8410;
} // namespace

ReaderUi::ReaderUi() = default;

void ReaderUi::clearButtons() {
    _buttons.clear();
    _overlayBounds = Rect{};
}

std::string ReaderUi::truncateUtf8Display(const std::string& str, size_t maxChars) {
    if (str.empty() || maxChars == 0) {
        return "";
    }
    size_t count = 0;
    size_t i     = 0;
    while (i < str.size()) {
        const uint8_t b = static_cast<uint8_t>(str[i]);
        size_t charLen  = 1;
        if ((b & 0xE0) == 0xC0) {
            charLen = 2;
        } else if ((b & 0xF0) == 0xE0) {
            charLen = 3;
        } else if ((b & 0xF8) == 0xF0) {
            charLen = 4;
        }
        if (count + 1 > maxChars) {
            return str.substr(0, i) + "…";
        }
        i += std::min<size_t>(charLen, str.size() - i);
        ++count;
    }
    return str;
}

std::string ReaderUi::formatFileSize(uint32_t bytes) {
    char buf[32];
    if (bytes >= 1024UL * 1024UL) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024UL) {
        std::snprintf(buf, sizeof(buf), "%u KB", static_cast<unsigned>(bytes / 1024UL));
    } else {
        std::snprintf(buf, sizeof(buf), "%u B", static_cast<unsigned>(bytes));
    }
    return std::string(buf);
}

void ReaderUi::drawButton(M5Canvas& canvas,
                          FontManager& fonts,
                          const Rect& r,
                          const char* label,
                          uint16_t fontSize,
                          bool selected,
                          bool disabled,
                          UiCommand cmd,
                          int32_t payload) {
    const uint16_t bgColor     = selected ? TFT_BLACK : (disabled ? TFT_WHITE : kLightGrayFill);
    const uint16_t fgColor     = selected ? TFT_WHITE : (disabled ? kMidGrayBorder : TFT_BLACK);
    const uint16_t borderColor = disabled ? kMidGrayBorder : TFT_BLACK;

    canvas.fillRoundRect(r.x, r.y, r.w, r.h, 6, bgColor);
    canvas.drawRoundRect(r.x, r.y, r.w, r.h, 6, borderColor);
    if (selected) {
        canvas.drawRoundRect(r.x + 1, r.y + 1, r.w - 2, r.h - 2, 5, borderColor);
    }

    const int32_t textH = (fontSize >= 20) ? 24 : 16;
    const int32_t textY = r.y + (r.h - textH) / 2;
    fonts.drawUiText(label, r.x + r.w / 2, textY, fontSize, fgColor, bgColor, false, true, true);

    if (!disabled && cmd != UiCommand::None) {
        _buttons.push_back({r, cmd, payload});
    }
}

void ReaderUi::drawReadingChrome(HalPaperS3& hal,
                                 FontManager& fonts,
                                 const EpubStreamReader& reader,
                                 size_t currentPage,
                                 size_t totalPages,
                                 uint32_t renderTimeMs,
                                 bool preRendered) const {
    M5Canvas& canvas = hal.canvas();
    const int32_t w  = hal.width();
    const int32_t h  = hal.height();

    // Top bar (46px high, crisp 24px efontTW_24 — clearly legible at arm's length)
    const int32_t topLineY = HalPaperS3::kTopBarHeight - 2;
    canvas.drawFastHLine(16, topLineY, w - 32, TFT_BLACK);

    const size_t maxTitleChars = (w >= 700) ? 22 : 11;
    const std::string title    = truncateUtf8Display(reader.getBookTitle(), maxTitleChars);
    fonts.drawUiText(title.c_str(), 18, 10, 24, TFT_BLACK, TFT_WHITE, false, false, true);

    char headerRight[96];
    std::snprintf(headerRight,
                  sizeof(headerRight),
                  "%u/%u章  %u/%u頁",
                  static_cast<unsigned>(reader.getCurrentChapterIndex() + 1),
                  static_cast<unsigned>(std::max<size_t>(1, reader.getChapterCount())),
                  static_cast<unsigned>(currentPage + 1),
                  static_cast<unsigned>(std::max<size_t>(1, totalPages)));
    fonts.drawUiText(headerRight, w - 18, 10, 24, TFT_BLACK, TFT_WHITE, true, false, true);

    // Bottom status bar (42px high, crisp 24px efontTW_24!)
    drawReadingBottomBar(hal, fonts, renderTimeMs, preRendered);
}

void ReaderUi::drawReadingBottomBar(HalPaperS3& hal,
                                    FontManager& fonts,
                                    uint32_t renderTimeMs,
                                    bool preRendered) const {
    M5Canvas& canvas = hal.canvas();
    const int32_t w  = hal.width();
    const int32_t h  = hal.height();

    const int32_t botLineY = h - HalPaperS3::kBottomBarHeight;
    canvas.fillRect(0, botLineY, w, HalPaperS3::kBottomBarHeight, TFT_WHITE);
    canvas.drawFastHLine(16, botLineY, w - 32, TFT_BLACK);

    const float freePsramMb      = static_cast<float>(hal.getFreePsramBytes()) / (1024.0f * 1024.0f);
    const int32_t battPct        = hal.getBatteryPercent();
    const BatteryState battState = hal.getBatteryState();
    const char* battLabel        = (battState == BatteryState::Charging)
                                       ? "充電"
                                       : (battState == BatteryState::Full ? "滿電" : "電量");

    const char* timeLabel = preRendered ? "預繪" : "翻頁";
    char statusBuf[160];
    if (w >= 700) {
        const std::string shortFont = truncateUtf8Display(fonts.getFontLabel(), 12);
        std::snprintf(statusBuf,
                      sizeof(statusBuf),
                      "%s %lums | PSRAM %.1fMB | %s %ld%% | %s",
                      timeLabel,
                      static_cast<unsigned long>(renderTimeMs),
                      static_cast<double>(freePsramMb),
                      battLabel,
                      static_cast<long>(battPct),
                      shortFont.c_str());
    } else {
        std::snprintf(statusBuf,
                      sizeof(statusBuf),
                      "%s%lums | RAM %.1fM | %s%ld%%",
                      timeLabel,
                      static_cast<unsigned long>(renderTimeMs),
                      static_cast<double>(freePsramMb),
                      battLabel,
                      static_cast<long>(battPct));
    }

    fonts.drawUiText(statusBuf,
                     w / 2,
                     botLineY + (HalPaperS3::kBottomBarHeight - 24) / 2 + 1,
                     24,
                     TFT_BLACK,
                     TFT_WHITE,
                     false,
                     true,
                     true);
}

void ReaderUi::drawSleepBanner(HalPaperS3& hal, FontManager& fonts) const {
    M5Canvas& canvas   = hal.canvas();
    const int32_t w    = hal.width();
    const int32_t h    = hal.height();
    const int32_t barH = HalPaperS3::kBottomBarHeight + 6;
    const int32_t y    = h - barH;

    canvas.fillRect(0, y, w, barH, TFT_BLACK);

    const BatteryState battState = hal.getBatteryState();
    const char* battLabel        = (battState == BatteryState::Charging)
                                       ? "充電"
                                       : (battState == BatteryState::Full ? "滿電" : "電量");
    char msg[128];
    std::snprintf(msg,
                  sizeof(msg),
                  "省電休眠 · 按電源鍵喚醒 | %s%ld%%",
                  battLabel,
                  static_cast<long>(hal.getBatteryPercent()));
    fonts.drawUiText(msg, w / 2, y + (barH - 24) / 2, 24, TFT_WHITE, TFT_BLACK, false, true, true);
}

void ReaderUi::renderOverlayMenu(HalPaperS3& hal,
                                 FontManager& fonts,
                                 const ReaderSettings& settings,
                                 uint8_t textDirection) {
    clearButtons();

    M5Canvas& canvas    = hal.canvas();
    const int32_t w     = hal.width();
    const int32_t h     = hal.height();
    const bool portrait = (h > w);

    const int32_t panelW = std::min<int32_t>(w - 28, 504);
    const int32_t panelH = portrait ? 600 : 524;
    const int32_t px     = (w - panelW) / 2;
    const int32_t py     = (h - panelH) / 2;

    _overlayBounds = {px, py, panelW, panelH};

    canvas.fillRoundRect(px + 6, py + 6, panelW, panelH, 10, kMidGrayBorder);
    canvas.fillRoundRect(px, py, panelW, panelH, 10, TFT_WHITE);
    canvas.drawRoundRect(px, py, panelW, panelH, 10, TFT_BLACK);
    canvas.drawRoundRect(px + 1, py + 1, panelW - 2, panelH - 2, 9, TFT_BLACK);
    canvas.drawRoundRect(px + 5, py + 5, panelW - 10, panelH - 10, 6, kMidGrayBorder);

    const int32_t innerX = px + 18;
    const int32_t innerW = panelW - 36;
    int32_t curY         = py + (portrait ? 16 : 12);

    // Header row
    fonts.drawUiText("閱讀設定選單", innerX, curY + 6, 24, TFT_BLACK, TFT_WHITE, false, false, true);
    drawButton(canvas,
               fonts,
               {innerX + innerW - 96 - 10 - 78, curY, 78, 38},
               "關於",
               20,
               false,
               false,
               UiCommand::OpenAbout);
    drawButton(canvas,
               fonts,
               {innerX + innerW - 96, curY, 96, 38},
               "× 關閉",
               20,
               false,
               false,
               UiCommand::CloseOverlay);

    curY += (portrait ? 46 : 42);
    canvas.drawFastHLine(innerX, curY, innerW, kMidGrayBorder);
    curY += (portrait ? 12 : 8);

    const int32_t labelW = 62;
    const int32_t ctrlX  = innerX + labelW;
    const int32_t ctrlW  = innerW - labelW;
    const int32_t rowH   = portrait ? 44 : 34;
    const int32_t rowGap = portrait ? 10 : 6;
    const int32_t btnGap = 8;
    const int32_t lblOff = (rowH - 24) / 2;

    // Row 1: Font Size presets [24] [28] [32] [36] [40]
    fonts.drawUiText("字級", innerX, curY + lblOff, 24, TFT_BLACK, TFT_WHITE, false, false, true);
    static constexpr uint16_t kFontPresets[5] = {24, 28, 32, 36, 40};
    const int32_t fsBtnW = (ctrlW - btnGap * 4) / 5;
    for (int i = 0; i < 5; ++i) {
        char lbl[8];
        std::snprintf(lbl, sizeof(lbl), "%u", kFontPresets[i]);
        drawButton(canvas,
                   fonts,
                   {ctrlX + i * (fsBtnW + btnGap), curY, fsBtnW, rowH},
                   lbl,
                   24,
                   settings.fontSize == kFontPresets[i],
                   false,
                   UiCommand::SetFontSize,
                   kFontPresets[i]);
    }
    curY += rowH + rowGap;

    // Row 2: Line Spacing presets [緊密] [適中] [寬鬆]
    fonts.drawUiText("行距", innerX, curY + lblOff, 24, TFT_BLACK, TFT_WHITE, false, false, true);
    static const char* kSpacingLabels[3] = {"緊密", "適中", "寬鬆"};
    const int32_t lsBtnW = (ctrlW - btnGap * 2) / 3;
    for (int i = 0; i < 3; ++i) {
        drawButton(canvas,
                   fonts,
                   {ctrlX + i * (lsBtnW + btnGap), curY, lsBtnW, rowH},
                   kSpacingLabels[i],
                   24,
                   settings.lineSpacingLevel == static_cast<uint8_t>(i),
                   false,
                   UiCommand::SetLineSpacing,
                   i);
    }
    curY += rowH + rowGap;

    // Row 3: Text direction (per book) [直排] [橫排]
    fonts.drawUiText("排版", innerX, curY + lblOff, 24, TFT_BLACK, TFT_WHITE, false, false, true);
    static const char* kDirectionLabels[2] = {"直排", "橫排"};
    const int32_t dirBtnW = (ctrlW - btnGap) / 2;
    for (int i = 0; i < 2; ++i) {
        drawButton(canvas,
                   fonts,
                   {ctrlX + i * (dirBtnW + btnGap), curY, dirBtnW, rowH},
                   kDirectionLabels[i],
                   24,
                   textDirection == static_cast<uint8_t>(i),
                   false,
                   UiCommand::SetTextDirection,
                   i);
    }
    curY += rowH + rowGap;

    // Row 4: Font Family Picker button [ <Current Font Name>    選擇 → ]
    fonts.drawUiText("字型", innerX, curY + lblOff, 24, TFT_BLACK, TFT_WHITE, false, false, true);
    const Rect fontBtn{ctrlX, curY, ctrlW, rowH};
    canvas.fillRoundRect(fontBtn.x, fontBtn.y, fontBtn.w, fontBtn.h, 6, kLightGrayFill);
    canvas.drawRoundRect(fontBtn.x, fontBtn.y, fontBtn.w, fontBtn.h, 6, TFT_BLACK);
    const std::string fontName = truncateUtf8Display(fonts.getFontLabel(), 11);
    fonts.drawUiText(fontName.c_str(), fontBtn.x + 14, fontBtn.y + lblOff, 24, TFT_BLACK, kLightGrayFill, false, false, true);
    fonts.drawUiText("選擇 →", fontBtn.x + fontBtn.w - 14, fontBtn.y + lblOff, 24, TFT_BLACK, kLightGrayFill, true, false, true);
    _buttons.push_back({fontBtn, UiCommand::OpenFontPicker, 0});
    curY += rowH + rowGap;

    // Row 5: Simplified -> Traditional Chinese conversion [自動] [開] [關]
    fonts.drawUiText("簡繁", innerX, curY + lblOff, 24, TFT_BLACK, TFT_WHITE, false, false, true);
    static const char* kScTcLabels[3] = {"自動", "開", "關"};
    for (int i = 0; i < 3; ++i) {
        drawButton(canvas,
                   fonts,
                   {ctrlX + i * (lsBtnW + btnGap), curY, lsBtnW, rowH},
                   kScTcLabels[i],
                   24,
                   static_cast<uint8_t>(settings.scToTcMode) == static_cast<uint8_t>(i),
                   false,
                   UiCommand::SetScToTcMode,
                   i);
    }
    curY += rowH + rowGap;

    // Row 6: Auto Deep Sleep timeout [關閉] [5分] [10分] [30分]
    fonts.drawUiText("休眠", innerX, curY + lblOff, 24, TFT_BLACK, TFT_WHITE, false, false, true);
    static constexpr uint16_t kSleepPresets[4] = {0, 5, 10, 30};
    static const char* kSleepLabels[4]         = {"關閉", "5分", "10分", "30分"};
    const int32_t slBtnW = (ctrlW - btnGap * 3) / 4;
    for (int i = 0; i < 4; ++i) {
        drawButton(canvas,
                   fonts,
                   {ctrlX + i * (slBtnW + btnGap), curY, slBtnW, rowH},
                   kSleepLabels[i],
                   24,
                   settings.sleepTimeoutMin == kSleepPresets[i],
                   false,
                   UiCommand::SetSleepTimeout,
                   kSleepPresets[i]);
    }
    curY += rowH + rowGap + (portrait ? 6 : 4);

    canvas.drawFastHLine(innerX, curY - (portrait ? 7 : 5), innerW, kMidGrayBorder);

    // Row 7: Orientation | Sleep Now | Full Refresh
    const int32_t triW = (innerW - btnGap * 2) / 3;
    const char* orientLabel = (settings.orientation == DisplayOrientation::Landscape)
                                  ? "切換直握"
                                  : "切換橫握";
    drawButton(canvas,
               fonts,
               {innerX, curY, triW, rowH + 2},
               orientLabel,
               24,
               false,
               false,
               UiCommand::ToggleOrientation);
    drawButton(canvas,
               fonts,
               {innerX + triW + btnGap, curY, triW, rowH + 2},
               "立即休眠",
               24,
               false,
               false,
               UiCommand::SleepNow);
    drawButton(canvas,
               fonts,
               {innerX + (triW + btnGap) * 2, curY, triW, rowH + 2},
               "清除殘影",
               24,
               false,
               false,
               UiCommand::ForceFullRefresh);
    curY += rowH + rowGap + 2;

    // Row 8: TOC | Wi-Fi Transfer | Bookshelf
    drawButton(canvas,
               fonts,
               {innerX, curY, triW, rowH + 4},
               "章節目錄",
               24,
               false,
               false,
               UiCommand::OpenToc);
    drawButton(canvas,
               fonts,
               {innerX + triW + btnGap, curY, triW, rowH + 4},
               "Wi-Fi傳書",
               24,
               false,
               false,
               UiCommand::OpenWifiTransfer);
    drawButton(canvas,
               fonts,
               {innerX + (triW + btnGap) * 2, curY, triW, rowH + 4},
               "返回書架",
               24,
               true,
               false,
               UiCommand::OpenBookshelf);

    // Optional font load diagnostic or dismissal hint at bottom
    const std::string& note = fonts.getLastLoadNote();
    const char* footerHint  = note.empty() ? "點擊選單外部空白處即可關閉" : note.c_str();
    fonts.drawUiText(footerHint,
                     px + panelW / 2,
                     py + panelH - (portrait ? 26 : 22),
                     16,
                     note.empty() ? kMidGrayBorder : TFT_BLACK,
                     TFT_WHITE,
                     false,
                     true,
                     true);
}

void ReaderUi::renderJumpModal(HalPaperS3& hal,
                               FontManager& fonts,
                               const JumpModalState& state) {
    clearButtons();

    M5Canvas& canvas    = hal.canvas();
    const int32_t w     = hal.width();
    const int32_t h     = hal.height();
    const bool portrait = (h > w);

    const bool sameChapter = (state.targetChapter == state.currentChapter);

    char chText[32];
    std::snprintf(chText,
                  sizeof(chText),
                  "%u / %u",
                  static_cast<unsigned>(state.targetChapter + 1),
                  static_cast<unsigned>(std::max<size_t>(1, state.totalChapters)));

    char pgText[32];
    if (state.goLastPage) {
        std::snprintf(pgText, sizeof(pgText), "末頁");
    } else if (state.inputPage == 0) {
        if (sameChapter) {
            std::snprintf(pgText, sizeof(pgText), "_ / %u", static_cast<unsigned>(state.currentTotalPages));
        } else {
            std::snprintf(pgText, sizeof(pgText), "_ 頁");
        }
    } else if (sameChapter) {
        std::snprintf(pgText,
                      sizeof(pgText),
                      "%lu / %u",
                      static_cast<unsigned long>(state.inputPage),
                      static_cast<unsigned>(state.currentTotalPages));
    } else {
        std::snprintf(pgText, sizeof(pgText), "第 %lu 頁", static_cast<unsigned long>(state.inputPage));
    }

    if (portrait) {
        const int32_t panelW = std::min<int32_t>(w - 28, 504);
        const int32_t panelH = 528;
        const int32_t px     = (w - panelW) / 2;
        const int32_t py     = (h - panelH) / 2;
        _overlayBounds       = {px, py, panelW, panelH};

        canvas.fillRoundRect(px + 6, py + 6, panelW, panelH, 10, kMidGrayBorder);
        canvas.fillRoundRect(px, py, panelW, panelH, 10, TFT_WHITE);
        canvas.drawRoundRect(px, py, panelW, panelH, 10, TFT_BLACK);
        canvas.drawRoundRect(px + 1, py + 1, panelW - 2, panelH - 2, 9, TFT_BLACK);
        canvas.drawRoundRect(px + 5, py + 5, panelW - 10, panelH - 10, 6, kMidGrayBorder);

        const int32_t innerX = px + 18;
        const int32_t innerW = panelW - 36;
        int32_t curY         = py + 14;

        // Header
        fonts.drawUiText("快速跳頁 / 跳章", innerX, curY + 7, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        drawButton(canvas, fonts, {innerX + innerW - 96, curY, 96, 38}, "× 關閉", 20, false, false, UiCommand::CloseOverlay);
        curY += 46;
        canvas.drawFastHLine(innerX, curY, innerW, kMidGrayBorder);
        curY += 12;

        // Row 1: Chapter [-5] [-1] [ X / N ] [+1] [+5]
        const int32_t lblW  = 56;
        const int32_t ctrlX = innerX + lblW;
        const int32_t ctrlW = innerW - lblW;
        const int32_t gap   = 6;
        const int32_t stepW = 54;
        const int32_t boxW  = ctrlW - stepW * 4 - gap * 4;
        const int32_t rowH  = 46;

        fonts.drawUiText("章節", innerX, curY + 11, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        int32_t cx = ctrlX;
        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "-5", 20, false, state.targetChapter == 0, UiCommand::JumpChapterDelta, -5);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "-1", 20, false, state.targetChapter == 0, UiCommand::JumpChapterDelta, -1);
        cx += stepW + gap;

        canvas.fillRoundRect(cx, curY, boxW, rowH, 6, TFT_WHITE);
        canvas.drawRoundRect(cx, curY, boxW, rowH, 6, TFT_BLACK);
        fonts.drawUiText(chText, cx + boxW / 2, curY + 11, 24, TFT_BLACK, TFT_WHITE, false, true, true);
        cx += boxW + gap;

        const bool atLastCh = (state.targetChapter + 1 >= state.totalChapters);
        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "+1", 20, false, atLastCh, UiCommand::JumpChapterDelta, 1);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "+5", 20, false, atLastCh, UiCommand::JumpChapterDelta, 5);
        curY += rowH + 12;

        // Row 2: Page [-10] [-1] [ P / M ] [+1] [+10]
        fonts.drawUiText("頁數", innerX, curY + 11, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        cx = ctrlX;
        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "-10", 20, false, false, UiCommand::JumpPageDelta, -10);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "-1", 20, false, false, UiCommand::JumpPageDelta, -1);
        cx += stepW + gap;

        canvas.fillRoundRect(cx, curY, boxW, rowH, 6, kLightGrayFill);
        canvas.drawRoundRect(cx, curY, boxW, rowH, 6, TFT_BLACK);
        canvas.drawRoundRect(cx + 1, curY + 1, boxW - 2, rowH - 2, 5, TFT_BLACK);
        fonts.drawUiText(pgText, cx + boxW / 2, curY + 11, 24, TFT_BLACK, kLightGrayFill, false, true, true);
        cx += boxW + gap;

        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "+1", 20, false, false, UiCommand::JumpPageDelta, 1);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, curY, stepW, rowH}, "+10", 20, false, false, UiCommand::JumpPageDelta, 10);
        curY += rowH + 14;

        canvas.drawFastHLine(innerX, curY - 5, innerW, kMidGrayBorder);
        curY += 6;

        // 4x3 Numeric Keypad
        const int32_t padGap = 8;
        const int32_t keyW   = (innerW - padGap * 2) / 3;
        const int32_t keyH   = 50;
        static const char* kPadLabels[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "清除", "0", "退格"};
        static constexpr UiCommand kPadCmds[12] = {
            UiCommand::JumpDigit, UiCommand::JumpDigit, UiCommand::JumpDigit,
            UiCommand::JumpDigit, UiCommand::JumpDigit, UiCommand::JumpDigit,
            UiCommand::JumpDigit, UiCommand::JumpDigit, UiCommand::JumpDigit,
            UiCommand::JumpClear, UiCommand::JumpDigit, UiCommand::JumpBackspace};
        static constexpr int32_t kPadVals[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0, 0};

        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 3; ++c) {
                const int idx = r * 3 + c;
                drawButton(canvas,
                           fonts,
                           {innerX + c * (keyW + padGap), curY + r * (keyH + padGap), keyW, keyH},
                           kPadLabels[idx],
                           24,
                           false,
                           false,
                           kPadCmds[idx],
                           kPadVals[idx]);
            }
        }
        curY += 4 * (keyH + padGap) + 6;

        // Bottom actions: [首頁] [末頁] [前往跳轉]
        const int32_t actGap = 8;
        const int32_t smW    = 110;
        const int32_t goW    = innerW - smW * 2 - actGap * 2;
        const int32_t actH   = 48;
        drawButton(canvas, fonts, {innerX, curY, smW, actH}, "首頁", 24, false, false, UiCommand::JumpFirstPage);
        drawButton(canvas, fonts, {innerX + smW + actGap, curY, smW, actH}, "末頁", 24, false, false, UiCommand::JumpLastPage);
        drawButton(canvas, fonts, {innerX + (smW + actGap) * 2, curY, goW, actH}, "前往跳轉", 24, true, false, UiCommand::JumpConfirm);
    } else {
        // Landscape 960x540: side-by-side controls (left) + numpad (right)
        const int32_t panelW = std::min<int32_t>(w - 40, 720);
        const int32_t panelH = 408;
        const int32_t px     = (w - panelW) / 2;
        const int32_t py     = (h - panelH) / 2;
        _overlayBounds       = {px, py, panelW, panelH};

        canvas.fillRoundRect(px + 6, py + 6, panelW, panelH, 10, kMidGrayBorder);
        canvas.fillRoundRect(px, py, panelW, panelH, 10, TFT_WHITE);
        canvas.drawRoundRect(px, py, panelW, panelH, 10, TFT_BLACK);
        canvas.drawRoundRect(px + 1, py + 1, panelW - 2, panelH - 2, 9, TFT_BLACK);
        canvas.drawRoundRect(px + 5, py + 5, panelW - 10, panelH - 10, 6, kMidGrayBorder);

        const int32_t innerX = px + 18;
        const int32_t innerW = panelW - 36;
        int32_t curY         = py + 14;

        fonts.drawUiText("快速跳頁 / 跳章", innerX, curY + 7, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        drawButton(canvas, fonts, {innerX + innerW - 96, curY, 96, 38}, "× 關閉", 20, false, false, UiCommand::CloseOverlay);
        curY += 46;
        canvas.drawFastHLine(innerX, curY, innerW, kMidGrayBorder);
        curY += 14;

        const int32_t leftW  = 386;
        const int32_t rightX = innerX + leftW + 18;
        const int32_t rightW = innerW - leftW - 18;

        // Left column: Chapter + Page + First/Last + Confirm
        int32_t ly          = curY;
        const int32_t gap   = 6;
        const int32_t stepW = 54;
        const int32_t boxW  = leftW - stepW * 4 - gap * 4;
        const int32_t rowH  = 46;

        fonts.drawUiText("章節", innerX, ly, 20, TFT_BLACK, TFT_WHITE, false, false, true);
        ly += 28;
        int32_t cx = innerX;
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "-5", 20, false, state.targetChapter == 0, UiCommand::JumpChapterDelta, -5);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "-1", 20, false, state.targetChapter == 0, UiCommand::JumpChapterDelta, -1);
        cx += stepW + gap;
        canvas.fillRoundRect(cx, ly, boxW, rowH, 6, TFT_WHITE);
        canvas.drawRoundRect(cx, ly, boxW, rowH, 6, TFT_BLACK);
        fonts.drawUiText(chText, cx + boxW / 2, ly + 11, 24, TFT_BLACK, TFT_WHITE, false, true, true);
        cx += boxW + gap;
        const bool atLastCh = (state.targetChapter + 1 >= state.totalChapters);
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "+1", 20, false, atLastCh, UiCommand::JumpChapterDelta, 1);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "+5", 20, false, atLastCh, UiCommand::JumpChapterDelta, 5);
        ly += rowH + 16;

        fonts.drawUiText("目標頁數", innerX, ly, 20, TFT_BLACK, TFT_WHITE, false, false, true);
        ly += 28;
        cx = innerX;
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "-10", 20, false, false, UiCommand::JumpPageDelta, -10);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "-1", 20, false, false, UiCommand::JumpPageDelta, -1);
        cx += stepW + gap;
        canvas.fillRoundRect(cx, ly, boxW, rowH, 6, kLightGrayFill);
        canvas.drawRoundRect(cx, ly, boxW, rowH, 6, TFT_BLACK);
        canvas.drawRoundRect(cx + 1, ly + 1, boxW - 2, rowH - 2, 5, TFT_BLACK);
        fonts.drawUiText(pgText, cx + boxW / 2, ly + 11, 24, TFT_BLACK, kLightGrayFill, false, true, true);
        cx += boxW + gap;
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "+1", 20, false, false, UiCommand::JumpPageDelta, 1);
        cx += stepW + gap;
        drawButton(canvas, fonts, {cx, ly, stepW, rowH}, "+10", 20, false, false, UiCommand::JumpPageDelta, 10);
        ly += rowH + 18;

        const int32_t halfW = (leftW - 8) / 2;
        drawButton(canvas, fonts, {innerX, ly, halfW, 44}, "首頁", 24, false, false, UiCommand::JumpFirstPage);
        drawButton(canvas, fonts, {innerX + halfW + 8, ly, halfW, 44}, "末頁", 24, false, false, UiCommand::JumpLastPage);
        ly += 54;
        drawButton(canvas, fonts, {innerX, ly, leftW, 50}, "前往跳轉", 24, true, false, UiCommand::JumpConfirm);

        // Right column: 4x3 Numeric Keypad
        const int32_t padGap = 8;
        const int32_t keyW   = (rightW - padGap * 2) / 3;
        const int32_t keyH   = 68;
        static const char* kPadLabels[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "清除", "0", "退格"};
        static constexpr UiCommand kPadCmds[12] = {
            UiCommand::JumpDigit, UiCommand::JumpDigit, UiCommand::JumpDigit,
            UiCommand::JumpDigit, UiCommand::JumpDigit, UiCommand::JumpDigit,
            UiCommand::JumpDigit, UiCommand::JumpDigit, UiCommand::JumpDigit,
            UiCommand::JumpClear, UiCommand::JumpDigit, UiCommand::JumpBackspace};
        static constexpr int32_t kPadVals[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0, 0};

        for (int r = 0; r < 4; ++r) {
            for (int c = 0; c < 3; ++c) {
                const int idx = r * 3 + c;
                drawButton(canvas,
                           fonts,
                           {rightX + c * (keyW + padGap), curY + r * (keyH + padGap), keyW, keyH},
                           kPadLabels[idx],
                           24,
                           false,
                           false,
                           kPadCmds[idx],
                           kPadVals[idx]);
            }
        }
    }
}

size_t ReaderUi::getTocItemsPerPage(int32_t screenHeight) const {
    const int32_t usable = screenHeight - 62 - 76 - 16;
    const int32_t count  = std::max<int32_t>(4, usable / 58);
    return static_cast<size_t>(std::min<int32_t>(count, 13));
}

void ReaderUi::renderTocModal(HalPaperS3& hal,
                              FontManager& fonts,
                              const EpubStreamReader& reader,
                              size_t tocPage) {
    clearButtons();

    M5Canvas& canvas = hal.canvas();
    const int32_t w  = hal.width();
    const int32_t h  = hal.height();

    canvas.fillSprite(TFT_WHITE);

    const int32_t headerH = 60;
    canvas.fillRect(0, 0, w, headerH, kLightGrayFill);
    canvas.drawFastHLine(0, headerH, w, TFT_BLACK);

    const std::string bookTitle = truncateUtf8Display(reader.getBookTitle(), (w >= 700) ? 24 : 11);
    char hdrTitle[128];
    std::snprintf(hdrTitle, sizeof(hdrTitle), "目錄 | %s", bookTitle.c_str());
    fonts.drawUiText(hdrTitle, 18, 18, 24, TFT_BLACK, kLightGrayFill, false, false, true);

    drawButton(canvas,
               fonts,
               {w - 114, 11, 96, 38},
               "× 返回",
               24,
               true,
               false,
               UiCommand::CloseOverlay);

    const auto& chapters       = reader.getChapters();
    const size_t totalChapters = chapters.size();
    const size_t perPage       = getTocItemsPerPage(h);
    const size_t totalPages    = std::max<size_t>(1, (totalChapters + perPage - 1) / perPage);
    const size_t clampedPage   = std::min<size_t>(tocPage, totalPages - 1);
    const size_t startIdx      = clampedPage * perPage;
    const size_t endIdx        = std::min<size_t>(totalChapters, startIdx + perPage);

    const int32_t rowH    = 56;
    int32_t curY          = headerH + 10;
    const int32_t marginX = 18;
    const int32_t rowW    = w - marginX * 2;
    const size_t maxChars = (w >= 700) ? 34 : 16;

    for (size_t idx = startIdx; idx < endIdx; ++idx) {
        const bool isCurrent = (idx == reader.getCurrentChapterIndex());
        const Rect r{marginX, curY, rowW, rowH - 6};

        const uint16_t bg = isCurrent ? kLightGrayFill : TFT_WHITE;
        canvas.fillRoundRect(r.x, r.y, r.w, r.h, 6, bg);
        canvas.drawRoundRect(r.x, r.y, r.w, r.h, 6, isCurrent ? TFT_BLACK : kMidGrayBorder);

        if (isCurrent) {
            canvas.fillRect(r.x + 2, r.y + 4, 6, r.h - 8, TFT_BLACK);
        }

        char lineBuf[192];
        const std::string chTitle = truncateUtf8Display(chapters[idx].title, maxChars);
        std::snprintf(lineBuf,
                      sizeof(lineBuf),
                      "%s%02u. %s",
                      isCurrent ? "● " : "  ",
                      static_cast<unsigned>(idx + 1),
                      chTitle.c_str());
        fonts.drawUiText(lineBuf, r.x + 14, r.y + 13, 24, TFT_BLACK, bg, false, false, true);

        _buttons.push_back({r, UiCommand::TocSelectChapter, static_cast<int32_t>(idx)});
        curY += rowH;
    }

    const int32_t footerH = 76;
    const int32_t footerY = h - footerH;
    canvas.drawFastHLine(0, footerY, w, TFT_BLACK);

    const bool prevDisabled = (clampedPage == 0);
    const bool nextDisabled = (clampedPage + 1 >= totalPages);
    const int32_t btnW      = 146;
    const int32_t btnH      = 52;
    const int32_t btnY      = footerY + 10;

    drawButton(canvas,
               fonts,
               {18, btnY, btnW, btnH},
               "← 上一頁",
               24,
               false,
               prevDisabled,
               UiCommand::None);
    if (!prevDisabled) {
        // Generous bottom-left corner hitbox (edge-to-edge + 12px above divider)
        _buttons.push_back({{0, footerY - 12, w / 3 + 20, footerH + 12}, UiCommand::TocPrevPage, 0});
    }

    char pageInfo[64];
    std::snprintf(pageInfo,
                  sizeof(pageInfo),
                  "%u / %u 頁",
                  static_cast<unsigned>(clampedPage + 1),
                  static_cast<unsigned>(totalPages));
    fonts.drawUiText(pageInfo, w / 2, footerY + 24, 24, TFT_BLACK, TFT_WHITE, false, true, true);

    drawButton(canvas,
               fonts,
               {w - btnW - 18, btnY, btnW, btnH},
               "下一頁 →",
               24,
               false,
               nextDisabled,
               UiCommand::None);
    if (!nextDisabled) {
        // Generous bottom-right corner hitbox (edge-to-edge + 12px above divider)
        const int32_t rx = w * 2 / 3 - 20;
        _buttons.push_back({{rx, footerY - 12, w - rx, footerH + 12}, UiCommand::TocNextPage, 0});
    }
}

size_t ReaderUi::getShelfItemsPerPage(int32_t screenWidth,
                                      int32_t screenHeight,
                                      bool hasNotice,
                                      bool inSubDir) const {
    const bool portrait   = (screenHeight > screenWidth);
    const int32_t headerH = portrait ? 104 : 62;
    const int32_t noticeH = hasNotice ? 36 : 0;
    const int32_t backH   = inSubDir ? 60 : 0;
    const int32_t rowH    = portrait ? 82 : 68;
    const int32_t usable  = screenHeight - headerH - noticeH - backH - 76 - 16;
    const int32_t count   = std::max<int32_t>(3, usable / rowH);
    return static_cast<size_t>(std::min<int32_t>(count, 10));
}

void ReaderUi::renderBookshelf(HalPaperS3& hal,
                               FontManager& fonts,
                               const std::vector<BookshelfItemView>& books,
                               bool hasActiveBook,
                               size_t shelfPage,
                               const std::string& noticeMsg,
                               const std::string& currentDirTitle) {
    clearButtons();

    M5Canvas& canvas    = hal.canvas();
    const int32_t w     = hal.width();
    const int32_t h     = hal.height();
    const bool portrait = (h > w);
    const bool inSubDir = !currentDirTitle.empty();

    canvas.fillSprite(TFT_WHITE);

    // Header bar (2-row spacious layout in Portrait 540x960; 1-row in Landscape 960x540)
    const int32_t headerH = portrait ? 104 : 62;
    canvas.fillRect(0, 0, w, headerH, kLightGrayFill);
    canvas.drawFastHLine(0, headerH, w, TFT_BLACK);

    const BatteryState battState = hal.getBatteryState();
    const char* battLabel        = (battState == BatteryState::Charging)
                                       ? "充電"
                                       : (battState == BatteryState::Full ? "滿電" : "電量");
    char subInfo[96];
    std::snprintf(subInfo,
                  sizeof(subInfo),
                  "SD:%s | %s%ld%%",
                  hal.isSdMounted() ? "已就緒" : "未插入",
                  battLabel,
                  static_cast<long>(hal.getBatteryPercent()));

    if (portrait) {
        // Row 1: Title (root or collection name) + About button + SD/Battery status
        const std::string hdrTitle = inSubDir
                                         ? truncateUtf8Display(currentDirTitle, 6)
                                         : "V-Book 書架";
        fonts.drawUiText(hdrTitle.c_str(), 18, 12, 24, TFT_BLACK, kLightGrayFill, false, false, true);
        drawButton(canvas, fonts, {166, 7, 74, 36}, "關於", 20, false, false, UiCommand::OpenAbout);
        fonts.drawUiText(subInfo, w - 18, 12, 24, TFT_BLACK, kLightGrayFill, true, false, true);

        // Row 2: Action buttons (4 proportional 24px buttons when reading; 3 equal buttons otherwise)
        const int32_t btnY = 52;
        const int32_t btnH = 42;
        const int32_t padX = 18;
        if (hasActiveBook) {
            const int32_t gap = 8;
            int32_t bx        = padX;
            drawButton(canvas, fonts, {bx, btnY, 126, btnH}, "繼續閱讀", 24, true, false, UiCommand::ShelfResumeCurrent);
            bx += 126 + gap;
            drawButton(canvas, fonts, {bx, btnY, 94, btnH}, "字型", 24, false, false, UiCommand::OpenFontPicker);
            bx += 94 + gap;
            drawButton(canvas, fonts, {bx, btnY, 144, btnH}, "Wi-Fi傳書", 24, false, false, UiCommand::OpenWifiTransfer);
            bx += 144 + gap;
            drawButton(canvas, fonts, {bx, btnY, 116, btnH}, "重掃SD", 24, false, false, UiCommand::ShelfRescan);
        } else {
            const int32_t gap  = 10;
            const int32_t btnW = (w - padX * 2 - gap * 2) / 3;
            int32_t bx         = padX;
            drawButton(canvas, fonts, {bx, btnY, btnW, btnH}, "字型", 24, false, false, UiCommand::OpenFontPicker);
            bx += btnW + gap;
            drawButton(canvas, fonts, {bx, btnY, btnW, btnH}, "Wi-Fi傳書", 24, false, false, UiCommand::OpenWifiTransfer);
            bx += btnW + gap;
            drawButton(canvas, fonts, {bx, btnY, btnW, btnH}, "重掃SD", 24, false, false, UiCommand::ShelfRescan);
        }
    } else {
        const std::string hdrTitle = inSubDir
                                         ? ("書架 / " + truncateUtf8Display(currentDirTitle, 11))
                                         : "V-Book 書架";
        fonts.drawUiText(hdrTitle.c_str(), 20, 10, 24, TFT_BLACK, kLightGrayFill, false, false, true);
        fonts.drawUiText(subInfo, 20, 38, 16, TFT_BLACK, kLightGrayFill, false, false, true);

        int32_t rightCursor = w - 16;
        if (hasActiveBook) {
            rightCursor -= 124;
            drawButton(canvas, fonts, {rightCursor, 11, 124, 40}, "繼續閱讀", 24, true, false, UiCommand::ShelfResumeCurrent);
            rightCursor -= 10;
        }
        rightCursor -= 130;
        drawButton(canvas, fonts, {rightCursor, 11, 130, 40}, "Wi-Fi傳書", 24, false, false, UiCommand::OpenWifiTransfer);
        rightCursor -= 10;

        rightCursor -= 104;
        drawButton(canvas, fonts, {rightCursor, 11, 104, 40}, "重掃SD", 24, false, false, UiCommand::ShelfRescan);
        rightCursor -= 10;

        rightCursor -= 82;
        drawButton(canvas, fonts, {rightCursor, 11, 82, 40}, "字型", 24, false, false, UiCommand::OpenFontPicker);
        rightCursor -= 10;

        rightCursor -= 78;
        drawButton(canvas, fonts, {rightCursor, 11, 78, 40}, "關於", 24, false, false, UiCommand::OpenAbout);
    }

    int32_t curY          = headerH + 10;
    const int32_t marginX = 18;
    const int32_t rowW    = w - marginX * 2;

    // Optional error/diagnostic banner (e.g., if an EPUB failed to parse)
    if (!noticeMsg.empty()) {
        const Rect nr{marginX, curY, rowW, 32};
        canvas.fillRoundRect(nr.x, nr.y, nr.w, nr.h, 5, TFT_BLACK);
        const std::string shortMsg = truncateUtf8Display(noticeMsg, portrait ? 24 : 44);
        fonts.drawUiText(shortMsg.c_str(), w / 2, nr.y + 7, 16, TFT_WHITE, TFT_BLACK, false, true, true);
        curY += 38;
    }

    // Persistent "← 返回書架" navigation bar on every page when inside a collection subfolder
    if (inSubDir) {
        const Rect backR{marginX, curY, rowW, 52};
        canvas.fillRoundRect(backR.x, backR.y, backR.w, backR.h, 8, kLightGrayFill);
        canvas.drawRoundRect(backR.x, backR.y, backR.w, backR.h, 8, TFT_BLACK);
        canvas.drawRoundRect(backR.x + 1, backR.y + 1, backR.w - 2, backR.h - 2, 7, TFT_BLACK);

        const std::string backLabel = "← 返回書架";
        fonts.drawUiText(backLabel.c_str(), backR.x + 16, backR.y + 14, 24, TFT_BLACK, kLightGrayFill, false, false, true);

        const std::string dirHint = truncateUtf8Display(currentDirTitle, portrait ? 10 : 22);
        fonts.drawUiText(dirHint.c_str(), backR.x + backR.w - 16, backR.y + 18, 16, TFT_BLACK, kLightGrayFill, true, false, true);

        _buttons.push_back({backR, UiCommand::ShelfParentDir, 0});
        curY += 60;
    }

    const size_t totalBooks  = books.size();
    const size_t perPage     = getShelfItemsPerPage(w, h, !noticeMsg.empty(), inSubDir);
    const size_t totalPages  = std::max<size_t>(1, (totalBooks + perPage - 1) / perPage);
    const size_t clampedPage = std::min<size_t>(shelfPage, totalPages - 1);
    const size_t startIdx    = clampedPage * perPage;
    const size_t endIdx      = std::min<size_t>(totalBooks, startIdx + perPage);

    const int32_t rowH = portrait ? 82 : 68;

    if (totalBooks == 0) {
        const int32_t midY = curY + (h - 76 - curY) / 2 - 24;
        fonts.drawUiText("此分類目前沒有書籍", w / 2, midY, 24, TFT_BLACK, TFT_WHITE, false, true, true);
        fonts.drawUiText("可透過 Wi-Fi 傳書或 USB 隨身碟放入", w / 2, midY + 34, 16, kMidGrayBorder, TFT_WHITE, false, true, true);
    }

    for (size_t idx = startIdx; idx < endIdx; ++idx) {
        const auto& item = books[idx];
        const Rect r{marginX, curY, rowW, rowH - 8};

        if (item.entry.source == BookSource::SdFolder) {
            // Distinct Collection folder card: double-bordered white card + [分類] badge + → arrow
            canvas.fillRoundRect(r.x, r.y, r.w, r.h, 8, TFT_WHITE);
            canvas.drawRoundRect(r.x, r.y, r.w, r.h, 8, TFT_BLACK);
            canvas.drawRoundRect(r.x + 1, r.y + 1, r.w - 2, r.h - 2, 7, TFT_BLACK);

            const Rect badgeR{r.x + 12, r.y + (r.h - 30) / 2, 62, 30};
            canvas.fillRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, kLightGrayFill);
            canvas.drawRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, TFT_BLACK);
            fonts.drawUiText("分類",
                             badgeR.x + badgeR.w / 2,
                             badgeR.y + 7,
                             16,
                             TFT_BLACK,
                             kLightGrayFill,
                             false,
                             true,
                             true);

            const std::string title = truncateUtf8Display(item.entry.displayName, portrait ? 14 : 26);
            fonts.drawUiText(title.c_str(), r.x + 86, r.y + (r.h - 24) / 2, 24, TFT_BLACK, TFT_WHITE, false, false, true);
            fonts.drawUiText("→", r.x + r.w - 18, r.y + (r.h - 24) / 2, 24, TFT_BLACK, TFT_WHITE, true, false, true);

            _buttons.push_back({r, UiCommand::ShelfSelectBook, static_cast<int32_t>(idx)});
            curY += rowH;
            continue;
        }

        const uint16_t cardBg = item.isCurrentBook ? kLightGrayFill : TFT_WHITE;
        canvas.fillRoundRect(r.x, r.y, r.w, r.h, 8, cardBg);
        canvas.drawRoundRect(r.x, r.y, r.w, r.h, 8, item.isCurrentBook ? TFT_BLACK : kMidGrayBorder);
        if (item.isCurrentBook) {
            canvas.drawRoundRect(r.x + 1, r.y + 1, r.w - 2, r.h - 2, 7, TFT_BLACK);
        }

        const char* badgeText = "DEMO";
        bool badgeFilled      = false;
        if (item.entry.source == BookSource::SdEpub) {
            badgeText   = "EPUB";
            badgeFilled = true;
        } else if (item.entry.source == BookSource::SdTxt) {
            badgeText   = "TXT";
            badgeFilled = false;
        }

        const std::string szStr = formatFileSize(item.entry.fileSizeBytes);
        char progBuf[96];
        if (item.progress.valid) {
            std::snprintf(progBuf,
                          sizeof(progBuf),
                          "%s已讀至 第%lu/%lu章",
                          item.isCurrentBook ? "● 閱讀中 · " : "",
                          static_cast<unsigned long>(item.progress.chapterIndex + 1),
                          static_cast<unsigned long>(std::max<uint32_t>(1, item.progress.totalChapters)));
        } else {
            std::snprintf(progBuf,
                          sizeof(progBuf),
                          "%s未讀",
                          item.isCurrentBook ? "● 閱讀中 · " : "");
        }

        if (portrait) {
            // Two-line card: Line 1 = [Badge] + 24px Title; Line 2 = Progress (left) + Size (right)
            const Rect badgeR{r.x + 12, r.y + 10, 62, 28};
            canvas.fillRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, badgeFilled ? TFT_BLACK : TFT_WHITE);
            canvas.drawRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, TFT_BLACK);
            fonts.drawUiText(badgeText,
                             badgeR.x + badgeR.w / 2,
                             badgeR.y + 6,
                             16,
                             badgeFilled ? TFT_WHITE : TFT_BLACK,
                             badgeFilled ? TFT_BLACK : TFT_WHITE,
                             false,
                             true,
                             true);

            const std::string title = truncateUtf8Display(item.entry.displayName, 16);
            fonts.drawUiText(title.c_str(), r.x + 84, r.y + 12, 24, TFT_BLACK, cardBg, false, false, true);

            fonts.drawUiText(progBuf, r.x + 14, r.y + 46, 16, TFT_BLACK, cardBg, false, false, true);
            fonts.drawUiText(szStr.c_str(), r.x + r.w - 14, r.y + 46, 16, TFT_BLACK, cardBg, true, false, true);
        } else {
            const Rect badgeR{r.x + 12, r.y + 15, 62, 30};
            canvas.fillRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, badgeFilled ? TFT_BLACK : TFT_WHITE);
            canvas.drawRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, TFT_BLACK);
            fonts.drawUiText(badgeText,
                             badgeR.x + badgeR.w / 2,
                             badgeR.y + 7,
                             16,
                             badgeFilled ? TFT_WHITE : TFT_BLACK,
                             badgeFilled ? TFT_BLACK : TFT_WHITE,
                             false,
                             true,
                             true);

            const std::string title = truncateUtf8Display(item.entry.displayName, 24);
            fonts.drawUiText(title.c_str(), r.x + 86, r.y + 18, 24, TFT_BLACK, cardBg, false, false, true);

            char rightMeta[128];
            std::snprintf(rightMeta, sizeof(rightMeta), "%s (%s)", progBuf, szStr.c_str());
            fonts.drawUiText(rightMeta, r.x + r.w - 14, r.y + 22, 16, TFT_BLACK, cardBg, true, false, true);
        }

        _buttons.push_back({r, UiCommand::ShelfSelectBook, static_cast<int32_t>(idx)});
        curY += rowH;
    }

    const int32_t footerH = 76;
    const int32_t footerY = h - footerH;
    canvas.drawFastHLine(0, footerY, w, TFT_BLACK);

    const bool prevDisabled = (clampedPage == 0);
    const bool nextDisabled = (clampedPage + 1 >= totalPages);
    const int32_t btnW      = 146;
    const int32_t btnH      = 52;
    const int32_t btnY      = footerY + 10;

    drawButton(canvas,
               fonts,
               {18, btnY, btnW, btnH},
               "← 上一頁",
               24,
               false,
               prevDisabled,
               UiCommand::None);
    if (!prevDisabled) {
        // Generous bottom-left corner hitbox (edge-to-edge + 12px above divider)
        _buttons.push_back({{0, footerY - 12, w / 3 + 20, footerH + 12}, UiCommand::ShelfPrevPage, 0});
    }

    bool hasFolders = false;
    for (const auto& b : books) {
        if (b.entry.source == BookSource::SdFolder) {
            hasFolders = true;
            break;
        }
    }
    char footerInfo[64];
    std::snprintf(footerInfo,
                  sizeof(footerInfo),
                  hasFolders ? "%u/%u頁 (共%u項)" : "%u/%u頁 (共%u本)",
                  static_cast<unsigned>(clampedPage + 1),
                  static_cast<unsigned>(totalPages),
                  static_cast<unsigned>(totalBooks));
    fonts.drawUiText(footerInfo, w / 2, footerY + 24, 24, TFT_BLACK, TFT_WHITE, false, true, true);

    drawButton(canvas,
               fonts,
               {w - btnW - 18, btnY, btnW, btnH},
               "下一頁 →",
               24,
               false,
               nextDisabled,
               UiCommand::None);
    if (!nextDisabled) {
        // Generous bottom-right corner hitbox (edge-to-edge + 12px above divider)
        const int32_t rx = w * 2 / 3 - 20;
        _buttons.push_back({{rx, footerY - 12, w - rx, footerH + 12}, UiCommand::ShelfNextPage, 0});
    }
}

void ReaderUi::renderWifiTransfer(HalPaperS3& hal,
                                  FontManager& fonts,
                                  const WifiTransferStatus& status) {
    clearButtons();

    M5Canvas& canvas = hal.canvas();
    const int32_t w  = hal.width();
    const int32_t h  = hal.height();

    canvas.fillSprite(TFT_WHITE);

    const int32_t headerH = 60;
    canvas.fillRect(0, 0, w, headerH, kLightGrayFill);
    canvas.drawFastHLine(0, headerH, w, TFT_BLACK);

    fonts.drawUiText("Wi-Fi 區網傳書", 18, 18, 24, TFT_BLACK, kLightGrayFill, false, false, true);

    const char* modeBadge = status.isApMode ? "熱點 AP" : "區網 STA";
    fonts.drawUiText(modeBadge, w - 18, 18, 24, TFT_BLACK, kLightGrayFill, true, false, true);

    const bool isLandscape = (w >= h);
    const int32_t bodyTop  = headerH + 16;
    const int32_t footerH  = 84;
    const int32_t bodyH    = h - bodyTop - footerH;

    const std::string wifiQr =
        "WIFI:T:WPA;S:" + status.ssid + ";P:" + status.password + ";;";

    if (isLandscape) {
        const int32_t leftX = 28;
        const int32_t infoW = w / 2 - 44;
        int32_t y           = bodyTop + 6;
        char lineBuf[160];

        std::snprintf(lineBuf, sizeof(lineBuf), "Wi-Fi：%s", status.ssid.c_str());
        fonts.drawUiText(lineBuf, leftX, y, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        y += 34;

        if (status.isApMode) {
            std::snprintf(lineBuf, sizeof(lineBuf), "密碼：%s", status.password.c_str());
            fonts.drawUiText(lineBuf, leftX, y, 24, TFT_BLACK, TFT_WHITE, false, false, true);
            y += 34;
        }

        std::snprintf(lineBuf, sizeof(lineBuf), "網址：%s", status.url.c_str());
        fonts.drawUiText(lineBuf, leftX, y, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        y += 34;

        if (!status.mdnsUrl.empty()) {
            std::snprintf(lineBuf, sizeof(lineBuf), "或：%s", status.mdnsUrl.c_str());
            fonts.drawUiText(lineBuf, leftX, y, 16, TFT_BLACK, TFT_WHITE, false, false, true);
            y += 28;
        }

        y += 10;
        const Rect statBox{leftX, y, infoW, 118};
        canvas.fillRoundRect(statBox.x, statBox.y, statBox.w, statBox.h, 8, kLightGrayFill);
        canvas.drawRoundRect(statBox.x, statBox.y, statBox.w, statBox.h, 8, TFT_BLACK);

        std::snprintf(lineBuf,
                      sizeof(lineBuf),
                      "SD 卡：%s",
                      status.sdMounted ? "已就緒" : "未偵測到記憶卡！");
        fonts.drawUiText(lineBuf, statBox.x + 12, statBox.y + 14, 24, TFT_BLACK, kLightGrayFill, false, false, true);

        std::snprintf(lineBuf,
                      sizeof(lineBuf),
                      "已接收：%lu 檔",
                      static_cast<unsigned long>(status.uploadedCount));
        fonts.drawUiText(lineBuf, statBox.x + 12, statBox.y + 50, 24, TFT_BLACK, kLightGrayFill, false, false, true);

        if (!status.lastUploadedFile.empty()) {
            const std::string lastFile = truncateUtf8Display(status.lastUploadedFile, 24);
            std::snprintf(lineBuf, sizeof(lineBuf), "最近：%s", lastFile.c_str());
        } else if (!status.lastError.empty()) {
            const std::string note = truncateUtf8Display(status.lastError, 24);
            std::snprintf(lineBuf, sizeof(lineBuf), "狀態：%s", note.c_str());
        } else {
            std::snprintf(lineBuf, sizeof(lineBuf), "僅傳電子書 (.epub/.txt <=5MB)");
        }
        fonts.drawUiText(lineBuf, statBox.x + 12, statBox.y + 88, 16, TFT_BLACK, kLightGrayFill, false, false, true);

        const int32_t rightX = w / 2 + 12;
        const int32_t rightW = w - rightX - 24;
        if (status.isApMode) {
            const int32_t qrSize = std::min<int32_t>(188, (rightW - 24) / 2);
            const int32_t qrY    = bodyTop + (bodyH - qrSize - 40) / 2;
            const int32_t qr1X   = rightX + (rightW / 2 - qrSize) / 2;
            const int32_t qr2X   = rightX + rightW / 2 + (rightW / 2 - qrSize) / 2;

            canvas.drawRect(qr1X - 6, qrY - 6, qrSize + 12, qrSize + 12, TFT_BLACK);
            canvas.qrcode(wifiQr.c_str(), qr1X, qrY, qrSize, 4);
            fonts.drawUiText("1. 連 Wi-Fi", qr1X + qrSize / 2, qrY + qrSize + 14, 24, TFT_BLACK, TFT_WHITE, false, true, true);

            canvas.drawRect(qr2X - 6, qrY - 6, qrSize + 12, qrSize + 12, TFT_BLACK);
            canvas.qrcode(status.url.c_str(), qr2X, qrY, qrSize, 3);
            fonts.drawUiText("2. 開傳書頁", qr2X + qrSize / 2, qrY + qrSize + 14, 24, TFT_BLACK, TFT_WHITE, false, true, true);
        } else {
            const int32_t qrSize = std::min<int32_t>(240, bodyH - 64);
            const int32_t qrX    = rightX + (rightW - qrSize) / 2;
            const int32_t qrY    = bodyTop + (bodyH - qrSize - 40) / 2;

            canvas.drawRect(qrX - 8, qrY - 8, qrSize + 16, qrSize + 16, TFT_BLACK);
            canvas.qrcode(status.url.c_str(), qrX, qrY, qrSize, 3);
            fonts.drawUiText("掃碼開啟傳書網頁", qrX + qrSize / 2, qrY + qrSize + 16, 24, TFT_BLACK, TFT_WHITE, false, true, true);
        }
    } else {
        // Portrait 540x960 spacious layout
        const int32_t padX = 24;
        int32_t y          = bodyTop + 10;
        char lineBuf[160];

        std::snprintf(lineBuf, sizeof(lineBuf), "Wi-Fi：%s", status.ssid.c_str());
        fonts.drawUiText(lineBuf, padX, y, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        y += 38;

        if (status.isApMode) {
            std::snprintf(lineBuf, sizeof(lineBuf), "密碼：%s", status.password.c_str());
            fonts.drawUiText(lineBuf, padX, y, 24, TFT_BLACK, TFT_WHITE, false, false, true);
            y += 38;
        }

        std::snprintf(lineBuf, sizeof(lineBuf), "網址：%s", status.url.c_str());
        fonts.drawUiText(lineBuf, padX, y, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        y += 38;

        if (!status.mdnsUrl.empty()) {
            std::snprintf(lineBuf, sizeof(lineBuf), "或：%s", status.mdnsUrl.c_str());
            fonts.drawUiText(lineBuf, padX, y, 24, TFT_BLACK, TFT_WHITE, false, false, true);
            y += 38;
        }

        y += 24;
        if (status.isApMode) {
            const int32_t qrSize = 200;
            const int32_t qr1X   = (w / 2 - qrSize) / 2 + 8;
            const int32_t qr2X   = w / 2 + (w / 2 - qrSize) / 2 - 8;

            canvas.drawRect(qr1X - 6, y - 6, qrSize + 12, qrSize + 12, TFT_BLACK);
            canvas.qrcode(wifiQr.c_str(), qr1X, y, qrSize, 4);
            fonts.drawUiText("1. 掃碼連Wi-Fi", qr1X + qrSize / 2, y + qrSize + 14, 24, TFT_BLACK, TFT_WHITE, false, true, true);

            canvas.drawRect(qr2X - 6, y - 6, qrSize + 12, qrSize + 12, TFT_BLACK);
            canvas.qrcode(status.url.c_str(), qr2X, y, qrSize, 3);
            fonts.drawUiText("2. 開傳書頁", qr2X + qrSize / 2, y + qrSize + 14, 24, TFT_BLACK, TFT_WHITE, false, true, true);
            y += qrSize + 64;
        } else {
            const int32_t qrSize = 250;
            const int32_t qrX    = (w - qrSize) / 2;
            canvas.drawRect(qrX - 8, y - 8, qrSize + 16, qrSize + 16, TFT_BLACK);
            canvas.qrcode(status.url.c_str(), qrX, y, qrSize, 3);
            fonts.drawUiText("手機掃碼開啟傳書網頁", w / 2, y + qrSize + 18, 24, TFT_BLACK, TFT_WHITE, false, true, true);
            y += qrSize + 66;
        }

        const Rect statBox{padX, y + 10, w - padX * 2, 138};
        canvas.fillRoundRect(statBox.x, statBox.y, statBox.w, statBox.h, 8, kLightGrayFill);
        canvas.drawRoundRect(statBox.x, statBox.y, statBox.w, statBox.h, 8, TFT_BLACK);

        std::snprintf(lineBuf,
                      sizeof(lineBuf),
                      "SD 卡：%s",
                      status.sdMounted ? "已就緒 (/books 傳書)" : "未偵測到記憶卡");
        fonts.drawUiText(lineBuf, statBox.x + 16, statBox.y + 16, 24, TFT_BLACK, kLightGrayFill, false, false, true);

        std::snprintf(lineBuf,
                      sizeof(lineBuf),
                      "已接收檔案：%lu 個",
                      static_cast<unsigned long>(status.uploadedCount));
        fonts.drawUiText(lineBuf, statBox.x + 16, statBox.y + 54, 24, TFT_BLACK, kLightGrayFill, false, false, true);

        if (!status.lastUploadedFile.empty()) {
            const std::string lastFile = truncateUtf8Display(status.lastUploadedFile, 22);
            std::snprintf(lineBuf, sizeof(lineBuf), "最近：%s", lastFile.c_str());
        } else if (!status.lastError.empty()) {
            const std::string note = truncateUtf8Display(status.lastError, 24);
            std::snprintf(lineBuf, sizeof(lineBuf), "狀態：%s", note.c_str());
        } else {
            std::snprintf(lineBuf, sizeof(lineBuf), "僅支援 .epub/.txt <=5MB (字型用USB)");
        }
        fonts.drawUiText(lineBuf, statBox.x + 16, statBox.y + 96, 16, TFT_BLACK, kLightGrayFill, false, false, true);
    }

    const int32_t footerY = h - footerH;
    canvas.drawFastHLine(0, footerY, w, TFT_BLACK);

    const int32_t btnW = std::min<int32_t>(w - 40, 380);
    drawButton(canvas,
               fonts,
               {(w - btnW) / 2, footerY + 14, btnW, 56},
               "結束傳書並關閉 Wi-Fi",
               24,
               true,
               false,
               UiCommand::None);
    // Generous full-width bottom footer hitbox so tapping anywhere along the exit bar registers immediately
    _buttons.push_back({{0, footerY - 12, w, footerH + 12}, UiCommand::CloseWifiTransfer, 0});
}

void ReaderUi::renderUsbPrompt(HalPaperS3& hal, FontManager& fonts) {
    clearButtons();

    M5Canvas& canvas = hal.canvas();
    const int32_t w  = hal.width();
    const int32_t h  = hal.height();

    const int32_t modalW = std::min<int32_t>(w - 36, 460);
    const int32_t modalH = 264;
    const int32_t modalX = (w - modalW) / 2;
    const int32_t modalY = (h - modalH) / 2;

    _overlayBounds = {modalX, modalY, modalW, modalH};

    // Crisp drop shadow + high-contrast card
    canvas.fillRoundRect(modalX + 5, modalY + 5, modalW, modalH, 12, TFT_BLACK);
    canvas.fillRoundRect(modalX, modalY, modalW, modalH, 12, TFT_WHITE);
    canvas.drawRoundRect(modalX, modalY, modalW, modalH, 12, TFT_BLACK);
    canvas.drawRoundRect(modalX + 1, modalY + 1, modalW - 2, modalH - 2, 11, TFT_BLACK);

    // Header band
    const int32_t headerH = 54;
    canvas.fillRoundRect(modalX + 2, modalY + 2, modalW - 4, headerH, 10, kLightGrayFill);
    canvas.fillRect(modalX + 2, modalY + headerH - 8, modalW - 4, 10, kLightGrayFill);
    canvas.drawFastHLine(modalX + 2, modalY + headerH, modalW - 4, TFT_BLACK);

    fonts.drawUiText("偵測到 USB 電腦連線",
                     modalX + modalW / 2,
                     modalY + 15,
                     24,
                     TFT_BLACK,
                     kLightGrayFill,
                     false,
                     true,
                     true);

    fonts.drawUiText("是否進入 USB 隨身碟模式？",
                     modalX + modalW / 2,
                     modalY + headerH + 28,
                     24,
                     TFT_BLACK,
                     TFT_WHITE,
                     false,
                     true,
                     true);

    fonts.drawUiText("（3 秒未操作自動選「否」略過）",
                     modalX + modalW / 2,
                     modalY + headerH + 68,
                     16,
                     TFT_BLACK,
                     TFT_WHITE,
                     false,
                     true,
                     true);

    // Two wide, easy-to-tap buttons: No (default selected) on left, Yes on right
    const int32_t padX = 20;
    const int32_t gap  = 16;
    const int32_t btnH = 60;
    const int32_t btnY = modalY + modalH - btnH - 22;
    const int32_t btnW = (modalW - padX * 2 - gap) / 2;

    drawButton(canvas,
               fonts,
               {modalX + padX, btnY, btnW, btnH},
               "否（預設）",
               24,
               true,
               false,
               UiCommand::UsbPromptDecline);

    drawButton(canvas,
               fonts,
               {modalX + padX + btnW + gap, btnY, btnW, btnH},
               "是，進入",
               24,
               false,
               false,
               UiCommand::UsbPromptAccept);
}

void ReaderUi::renderUsbStorage(HalPaperS3& hal,
                                FontManager& fonts,
                                bool hostEjected,
                                uint32_t cardSizeMb) {
    clearButtons();

    M5Canvas& canvas    = hal.canvas();
    const int32_t w     = hal.width();
    const int32_t h     = hal.height();
    const bool portrait = (h > w);

    canvas.fillSprite(TFT_WHITE);

    // Header bar
    const int32_t headerH = 60;
    canvas.fillRect(0, 0, w, headerH, kLightGrayFill);
    canvas.drawFastHLine(0, headerH, w, TFT_BLACK);

    fonts.drawUiText("USB 隨身碟模式", 20, 18, 24, TFT_BLACK, kLightGrayFill, false, false, true);
    fonts.drawUiText(hostEjected ? "已安全退出" : "已連線電腦",
                     w - 20,
                     18,
                     24,
                     TFT_BLACK,
                     kLightGrayFill,
                     true,
                     false,
                     true);

    // Center status card
    const int32_t footerH = 92;
    const int32_t cardW   = std::min<int32_t>(w - 48, portrait ? 480 : 680);
    const int32_t cardH   = portrait ? 380 : 280;
    const int32_t cardX   = (w - cardW) / 2;
    const int32_t cardY   = headerH + (h - headerH - footerH - cardH) / 2;

    canvas.fillRoundRect(cardX, cardY, cardW, cardH, 14, TFT_WHITE);
    canvas.drawRoundRect(cardX, cardY, cardW, cardH, 14, TFT_BLACK);
    canvas.drawRoundRect(cardX + 1, cardY + 1, cardW - 2, cardH - 2, 13, TFT_BLACK);

    // Minimal crisp USB drive vector emblem (100% vector, zero font-glyph dependency)
    const int32_t iconCx = w / 2;
    const int32_t iconTop = cardY + (portrait ? 34 : 22);
    // USB connector plug
    canvas.drawRect(iconCx - 22, iconTop, 44, 24, TFT_BLACK);
    canvas.drawRect(iconCx - 21, iconTop + 1, 42, 22, TFT_BLACK);
    canvas.fillRect(iconCx - 12, iconTop + 8, 8, 8, TFT_BLACK);
    canvas.fillRect(iconCx + 4, iconTop + 8, 8, 8, TFT_BLACK);
    // USB drive body
    canvas.fillRoundRect(iconCx - 34, iconTop + 24, 68, 56, 8, hostEjected ? kLightGrayFill : TFT_BLACK);
    canvas.drawRoundRect(iconCx - 34, iconTop + 24, 68, 56, 8, TFT_BLACK);
    fonts.drawUiText("USB",
                     iconCx,
                     iconTop + 44,
                     16,
                     hostEjected ? TFT_BLACK : TFT_WHITE,
                     hostEjected ? kLightGrayFill : TFT_BLACK,
                     false,
                     true,
                     true);

    int32_t curY = iconTop + 102;
    fonts.drawUiText(hostEjected ? "電腦已安全退出磁碟" : "MicroSD 卡已掛載至電腦",
                     iconCx,
                     curY,
                     24,
                     TFT_BLACK,
                     TFT_WHITE,
                     false,
                     true,
                     true);
    curY += 42;

    char capBuf[96];
    if (cardSizeMb >= 1024) {
        std::snprintf(capBuf,
                      sizeof(capBuf),
                      "容量：約 %.1f GB（/books, /fonts）",
                      static_cast<double>(cardSizeMb) / 1024.0);
    } else if (cardSizeMb > 0) {
        std::snprintf(capBuf,
                      sizeof(capBuf),
                      "容量：約 %lu MB（/books, /fonts）",
                      static_cast<unsigned long>(cardSizeMb));
    } else {
        std::snprintf(capBuf, sizeof(capBuf), "目錄：/books, /fonts, /wifi.cfg");
    }
    fonts.drawUiText(capBuf, iconCx, curY, 16, TFT_BLACK, TFT_WHITE, false, true, true);
    curY += (portrait ? 48 : 34);

    // Subtle divider + tips
    canvas.drawFastHLine(cardX + 28, curY - 12, cardW - 56, kMidGrayBorder);

    if (hostEjected) {
        fonts.drawUiText("可安心點擊下方按鈕返回閱讀器",
                         iconCx,
                         curY + 8,
                         24,
                         TFT_BLACK,
                         TFT_WHITE,
                         false,
                         true,
                         true);
    } else {
        fonts.drawUiText("電腦可直接複製 epub / txt / ttf 檔案",
                         iconCx,
                         curY + 6,
                         16,
                         TFT_BLACK,
                         TFT_WHITE,
                         false,
                         true,
                         true);
        fonts.drawUiText("建議先於電腦「安全移除硬體」後再點退出",
                         iconCx,
                         curY + 38,
                         16,
                         TFT_BLACK,
                         TFT_WHITE,
                         false,
                         true,
                         true);
    }

    // Bottom single Exit button
    const int32_t footerY = h - footerH;
    canvas.drawFastHLine(0, footerY, w, TFT_BLACK);

    const int32_t btnW = std::min<int32_t>(w - 48, 380);
    drawButton(canvas,
               fonts,
               {(w - btnW) / 2, footerY + 18, btnW, 56},
               "Exit  退出隨身碟模式",
               24,
               true,
               false,
               UiCommand::UsbStorageExit);
}

void ReaderUi::renderAbout(HalPaperS3& hal,
                           FontManager& fonts,
                           const AboutInfo& info) {
    clearButtons();

    M5Canvas& canvas    = hal.canvas();
    const int32_t w     = hal.width();
    const int32_t h     = hal.height();
    const bool portrait = (h > w);

    canvas.fillSprite(TFT_WHITE);

    auto formatCapacity = [](uint64_t bytes) -> std::string {
        char buf[32];
        if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
        } else if (bytes >= 1024ULL * 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        } else if (bytes >= 1024ULL) {
            std::snprintf(buf, sizeof(buf), "%llu KB", static_cast<unsigned long long>(bytes / 1024ULL));
        } else {
            std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
        }
        return std::string(buf);
    };

    auto drawUsageBar = [&](int32_t x, int32_t y, int32_t bw, int32_t bh, float ratio) {
        if (ratio < 0.0f) ratio = 0.0f;
        if (ratio > 1.0f) ratio = 1.0f;
        canvas.fillRoundRect(x, y, bw, bh, 4, kLightGrayFill);
        const int32_t fillW = static_cast<int32_t>(static_cast<float>(bw - 4) * ratio);
        if (fillW > 0) {
            canvas.fillRoundRect(x + 2, y + 2, fillW, bh - 4, 2, TFT_BLACK);
        }
        canvas.drawRoundRect(x, y, bw, bh, 4, TFT_BLACK);
    };

    auto drawCardHeader = [&](const Rect& card, const char* title) {
        canvas.fillRoundRect(card.x, card.y, card.w, card.h, 10, TFT_WHITE);
        canvas.drawRoundRect(card.x, card.y, card.w, card.h, 10, TFT_BLACK);
        canvas.fillRoundRect(card.x + 1, card.y + 1, card.w - 2, 38, 9, kLightGrayFill);
        canvas.fillRect(card.x + 1, card.y + 30, card.w - 2, 10, kLightGrayFill);
        canvas.drawFastHLine(card.x + 1, card.y + 39, card.w - 2, TFT_BLACK);
        fonts.drawUiText(title, card.x + 14, card.y + 8, 24, TFT_BLACK, kLightGrayFill, false, false, true);
    };

    // Top Header Bar
    const int32_t headerH = 60;
    canvas.fillRect(0, 0, w, headerH, kLightGrayFill);
    canvas.drawFastHLine(0, headerH, w, TFT_BLACK);

    fonts.drawUiText("關於 Project V-Book", 18, 18, 24, TFT_BLACK, kLightGrayFill, false, false, true);
    drawButton(canvas,
               fonts,
               {w - 114, 11, 96, 38},
               "× 返回",
               24,
               true,
               false,
               UiCommand::CloseAbout);

    // Pre-format shared strings
    char verLine[96];
    std::snprintf(verLine, sizeof(verLine), "Project V-Book  %s", info.appVersion.c_str());

    char buildLine[96];
    std::snprintf(buildLine, sizeof(buildLine), "建置：%s", info.buildDate.c_str());

    char authorLine[96];
    std::snprintf(authorLine, sizeof(authorLine), "作者：%s", info.author.c_str());

    const uint64_t sdTotal = (info.sdTotalBytes > 0) ? info.sdTotalBytes : info.sdCardBytes;
    const uint64_t sdUsed  = (info.sdUsedBytes <= sdTotal) ? info.sdUsedBytes : sdTotal;
    const uint64_t sdFree  = (sdTotal > sdUsed) ? (sdTotal - sdUsed) : 0;
    const float    sdRatio = (sdTotal > 0) ? (static_cast<float>(sdUsed) / static_cast<float>(sdTotal)) : 0.0f;

    const uint32_t psramUsedKb = (info.psramTotalKb > info.psramFreeKb) ? (info.psramTotalKb - info.psramFreeKb) : 0;
    const float    psramRatio  = (info.psramTotalKb > 0)
                                     ? (static_cast<float>(psramUsedKb) / static_cast<float>(info.psramTotalKb))
                                     : 0.0f;

    char sdCapLine[96];
    char sdUsedLine[96];
    char sdBookLine[96];
    if (info.sdMounted) {
        std::snprintf(sdCapLine,
                      sizeof(sdCapLine),
                      "餘 %s / 共 %s",
                      formatCapacity(sdFree).c_str(),
                      formatCapacity(sdTotal).c_str());
        std::snprintf(sdUsedLine,
                      sizeof(sdUsedLine),
                      "已用 %s (%.1f%%)",
                      formatCapacity(sdUsed).c_str(),
                      static_cast<double>(sdRatio * 100.0f));
        std::snprintf(sdBookLine,
                      sizeof(sdBookLine),
                      "書庫：共 %lu 本電子書",
                      static_cast<unsigned long>(info.bookCount));
    } else {
        std::snprintf(sdCapLine, sizeof(sdCapLine), "未偵測到 MicroSD 卡");
        std::snprintf(sdUsedLine, sizeof(sdUsedLine), "請檢查記憶卡插槽 (FAT32)");
        sdBookLine[0] = '\0';
    }

    char mcuLine[96];
    std::snprintf(mcuLine,
                  sizeof(mcuLine),
                  "MCU：%s · %luMHz · %luMB",
                  info.chipModel.c_str(),
                  static_cast<unsigned long>(info.cpuFreqMhz),
                  static_cast<unsigned long>(info.flashSizeMb));

    char psramLine[96];
    std::snprintf(psramLine,
                  sizeof(psramLine),
                  "PSRAM：餘 %.2f / %.2f MB (%.0f%%)",
                  static_cast<double>(info.psramFreeKb) / 1024.0,
                  static_cast<double>(info.psramTotalKb) / 1024.0,
                  static_cast<double>(psramRatio * 100.0f));

    char heapLine[96];
    std::snprintf(heapLine,
                  sizeof(heapLine),
                  "Heap：餘 %lu / %lu KB",
                  static_cast<unsigned long>(info.heapFreeKb),
                  static_cast<unsigned long>(info.heapTotalKb));

    char powerLine[96];
    if (info.batteryState == BatteryState::Charging) {
        std::snprintf(powerLine,
                      sizeof(powerLine),
                      "電源：充電中 ~%ld%% (%.2fV)",
                      static_cast<long>(info.batteryPercent),
                      static_cast<double>(info.batteryMv) / 1000.0);
    } else if (info.batteryState == BatteryState::Full) {
        std::snprintf(powerLine,
                      sizeof(powerLine),
                      "電源：已充飽 100%% (%.2fV)",
                      static_cast<double>(info.batteryMv) / 1000.0);
    } else {
        std::snprintf(powerLine,
                      sizeof(powerLine),
                      "電源：%ld%% (%.2fV · %s)",
                      static_cast<long>(info.batteryPercent),
                      static_cast<double>(info.batteryMv) / 1000.0,
                      info.usbConnected ? "USB" : "電池");
    }

    char displayLine[96];
    std::snprintf(displayLine, sizeof(displayLine), "顯示：%s", info.orientationStr.c_str());

    char fontLine[96];
    const std::string shortFont = truncateUtf8Display(info.activeFont, portrait ? 15 : 13);
    std::snprintf(fontLine, sizeof(fontLine), "字型：%s", shortFont.c_str());

    char uptimeLine[96];
    const uint32_t upHours = info.uptimeSec / 3600u;
    const uint32_t upMins  = (info.uptimeSec % 3600u) / 60u;
    const uint32_t upSecs  = info.uptimeSec % 60u;
    if (upHours > 0) {
        std::snprintf(uptimeLine,
                      sizeof(uptimeLine),
                      "運行：%lu 時 %lu 分 %lu 秒",
                      static_cast<unsigned long>(upHours),
                      static_cast<unsigned long>(upMins),
                      static_cast<unsigned long>(upSecs));
    } else {
        std::snprintf(uptimeLine,
                      sizeof(uptimeLine),
                      "運行：%lu 分 %lu 秒",
                      static_cast<unsigned long>(upMins),
                      static_cast<unsigned long>(upSecs));
    }

    if (portrait) {
        const int32_t padX    = 16;
        const int32_t cardW   = w - padX * 2;
        const int32_t footerH = 76;
        int32_t curY          = headerH + 14;

        // Card 1: Software & Author (all 24px crisp text!)
        const Rect c1{padX, curY, cardW, 200};
        drawCardHeader(c1, "軟體與作者");
        int32_t ty = c1.y + 48;
        fonts.drawUiText(verLine, c1.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 36;
        fonts.drawUiText(buildLine, c1.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 36;
        fonts.drawUiText(authorLine, c1.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 36;
        fonts.drawUiText("裝置：M5Stack PaperS3 (4.7\" E-Ink)",
                         c1.x + 14,
                         ty,
                         24,
                         TFT_BLACK,
                         TFT_WHITE,
                         false,
                         false,
                         true);
        curY += c1.h + 14;

        // Card 2: MicroSD Storage (all 24px)
        const Rect c2{padX, curY, cardW, 196};
        drawCardHeader(c2, "MicroSD 儲存空間");
        ty = c2.y + 48;
        fonts.drawUiText(sdCapLine, c2.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 36;
        if (info.sdMounted) {
            drawUsageBar(c2.x + 14, ty, c2.w - 28, 18, sdRatio);
            ty += 28;
        }
        fonts.drawUiText(sdUsedLine, c2.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        if (sdBookLine[0] != '\0') {
            ty += 36;
            fonts.drawUiText(sdBookLine, c2.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        }
        curY += c2.h + 14;

        // Card 3: Hardware & Memory (all 24px!)
        const int32_t c3H = (h - footerH - 14) - curY;
        const Rect c3{padX, curY, cardW, std::max<int32_t>(330, c3H)};
        drawCardHeader(c3, "硬體與記憶體狀態");
        ty = c3.y + 50;
        fonts.drawUiText(mcuLine, c3.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(psramLine, c3.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 32;
        drawUsageBar(c3.x + 14, ty, c3.w - 28, 18, psramRatio);
        ty += 30;
        fonts.drawUiText(heapLine, c3.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(powerLine, c3.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(displayLine, c3.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(fontLine, c3.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(uptimeLine, c3.x + 14, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);

        // Footer Return button
        const int32_t footerY = h - footerH;
        canvas.drawFastHLine(0, footerY, w, TFT_BLACK);
        const int32_t btnW = std::min<int32_t>(w - 48, 300);
        drawButton(canvas,
                   fonts,
                   {(w - btnW) / 2, footerY + 12, btnW, 52},
                   "返回",
                   24,
                   true,
                   false,
                   UiCommand::CloseAbout);
    } else {
        // Landscape 960x540 two-column layout (all 24px crisp text!)
        const int32_t padX    = 18;
        const int32_t gapX    = 16;
        const int32_t footerH = 58;
        const int32_t colW    = (w - padX * 2 - gapX) / 2;
        const int32_t bodyTop = headerH + 10;
        const int32_t bodyH   = h - bodyTop - footerH - 10;

        // Left Column: Card 1 (Software & Author) + Card 2 (SD Storage)
        const int32_t c1H = 194;
        const Rect c1{padX, bodyTop, colW, c1H};
        drawCardHeader(c1, "軟體與作者");
        int32_t ty = c1.y + 46;
        fonts.drawUiText(verLine, c1.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 35;
        fonts.drawUiText(buildLine, c1.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 35;
        fonts.drawUiText(authorLine, c1.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 35;
        fonts.drawUiText("裝置：M5Stack PaperS3 E-Ink",
                         c1.x + 12,
                         ty,
                         24,
                         TFT_BLACK,
                         TFT_WHITE,
                         false,
                         false,
                         true);

        const int32_t c2Y = bodyTop + c1H + 12;
        const int32_t c2H = bodyH - c1H - 12;
        const Rect c2{padX, c2Y, colW, c2H};
        drawCardHeader(c2, "MicroSD 儲存空間");
        ty = c2.y + 46;
        fonts.drawUiText(sdCapLine, c2.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 34;
        if (info.sdMounted) {
            drawUsageBar(c2.x + 12, ty, c2.w - 24, 16, sdRatio);
            ty += 24;
        }
        fonts.drawUiText(sdUsedLine, c2.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        if (sdBookLine[0] != '\0') {
            ty += 34;
            fonts.drawUiText(sdBookLine, c2.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        }

        // Right Column: Card 3 (Hardware & Memory)
        const Rect c3{padX + colW + gapX, bodyTop, colW, bodyH};
        drawCardHeader(c3, "硬體與記憶體狀態");
        ty = c3.y + 48;
        fonts.drawUiText(mcuLine, c3.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(psramLine, c3.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 32;
        drawUsageBar(c3.x + 12, ty, c3.w - 24, 16, psramRatio);
        ty += 28;
        fonts.drawUiText(heapLine, c3.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(powerLine, c3.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(displayLine, c3.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(fontLine, c3.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);
        ty += 38;
        fonts.drawUiText(uptimeLine, c3.x + 12, ty, 24, TFT_BLACK, TFT_WHITE, false, false, true);

        // Footer Return button
        const int32_t footerY = h - footerH;
        canvas.drawFastHLine(0, footerY, w, TFT_BLACK);
        const int32_t btnW = 260;
        drawButton(canvas,
                   fonts,
                   {(w - btnW) / 2, footerY + 7, btnW, 44},
                   "返回",
                   24,
                   true,
                   false,
                   UiCommand::CloseAbout);
    }
}

size_t ReaderUi::getFontPickerItemsPerPage(int32_t screenWidth, int32_t screenHeight) const {
    const bool portrait   = (screenHeight > screenWidth);
    const int32_t headerH = 60;
    const int32_t subBarH = 54; // 8 top + 36 bar + 10 gap
    const int32_t footerH = 76;
    const int32_t rowH    = portrait ? 88 : 68;
    const int32_t usable  = screenHeight - headerH - subBarH - footerH - 8;
    const int32_t count   = std::max<int32_t>(3, usable / rowH);
    return static_cast<size_t>(std::min<int32_t>(count, 10));
}

void ReaderUi::renderFontPicker(HalPaperS3& hal,
                                FontManager& fonts,
                                size_t pickerPage,
                                const std::string& noticeMsg) {
    clearButtons();

    M5Canvas& canvas    = hal.canvas();
    const int32_t w     = hal.width();
    const int32_t h     = hal.height();
    const bool portrait = (h > w);

    canvas.fillSprite(TFT_WHITE);

    const auto& fontList        = fonts.getAvailableFonts();
    const std::string& currPath = fonts.getCurrentFontPath();

    // Header Bar
    const int32_t headerH = 60;
    canvas.fillRect(0, 0, w, headerH, kLightGrayFill);
    canvas.drawFastHLine(0, headerH, w, TFT_BLACK);

    char headerTitle[64];
    std::snprintf(headerTitle,
                  sizeof(headerTitle),
                  "字型選擇 (共%u套)",
                  static_cast<unsigned>(fontList.size()));
    fonts.drawUiText(headerTitle, 18, 18, 24, TFT_BLACK, kLightGrayFill, false, false, true);

    drawButton(canvas,
               fonts,
               {w - 114 - 8 - 84, 11, 84, 38},
               "重掃",
               24,
               false,
               false,
               UiCommand::FontPickerRescan);
    drawButton(canvas,
               fonts,
               {w - 114, 11, 96, 38},
               "× 返回",
               24,
               true,
               false,
               UiCommand::CloseFontPicker);

    // Subtitle / Status Banner (all 24px crisp text)
    int32_t curY = headerH + 8;
    const Rect subR{18, curY, w - 36, 36};
    if (!noticeMsg.empty()) {
        canvas.fillRoundRect(subR.x, subR.y, subR.w, subR.h, 6, TFT_BLACK);
        const std::string shortMsg = truncateUtf8Display(noticeMsg, portrait ? 18 : 34);
        fonts.drawUiText(shortMsg.c_str(), w / 2, subR.y + 6, 24, TFT_WHITE, TFT_BLACK, false, true, true);
    } else {
        canvas.fillRoundRect(subR.x, subR.y, subR.w, subR.h, 6, kLightGrayFill);
        canvas.drawRoundRect(subR.x, subR.y, subR.w, subR.h, 6, kMidGrayBorder);
        const char* hint = portrait ? "目錄 SD:/fonts（支援 .ttf/.ttc）"
                                    : "請將 TrueType 字型 (.ttf / .ttc) 放入 SD:/fonts 目錄";
        fonts.drawUiText(hint, w / 2, subR.y + 6, 24, TFT_BLACK, kLightGrayFill, false, true, true);
    }
    curY += 36 + 10;

    // Font list pagination
    const size_t totalFonts  = fontList.size();
    const size_t perPage     = getFontPickerItemsPerPage(w, h);
    const size_t totalPages  = std::max<size_t>(1, (totalFonts + perPage - 1) / perPage);
    const size_t clampedPage = std::min<size_t>(pickerPage, totalPages - 1);
    const size_t startIdx    = clampedPage * perPage;
    const size_t endIdx      = std::min<size_t>(totalFonts, startIdx + perPage);

    const int32_t rowH    = portrait ? 88 : 68;
    const int32_t marginX = 18;
    const int32_t rowW    = w - marginX * 2;

    for (size_t idx = startIdx; idx < endIdx; ++idx) {
        const FontOption& opt = fontList[idx];
        const bool isActive   = (opt.path == currPath);
        const bool supported  = opt.supported;
        const Rect r{marginX, curY, rowW, rowH - 8};

        const uint16_t cardBg = isActive ? kLightGrayFill : TFT_WHITE;
        const uint16_t fg     = supported ? TFT_BLACK : kMidGrayBorder;
        const uint16_t border = isActive ? TFT_BLACK : kMidGrayBorder;

        canvas.fillRoundRect(r.x, r.y, r.w, r.h, 8, cardBg);
        canvas.drawRoundRect(r.x, r.y, r.w, r.h, 8, border);
        if (isActive) {
            canvas.drawRoundRect(r.x + 1, r.y + 1, r.w - 2, r.h - 2, 7, TFT_BLACK);
            canvas.fillRect(r.x + 2, r.y + 5, 6, r.h - 10, TFT_BLACK);
        }

        const bool badgeFilled = (supported && !opt.isBuiltIn);
        const uint16_t badgeBg = badgeFilled ? TFT_BLACK : (supported ? TFT_WHITE : kLightGrayFill);
        const uint16_t badgeFg = badgeFilled ? TFT_WHITE : (supported ? TFT_BLACK : kMidGrayBorder);

        const std::string szStr = opt.isBuiltIn ? "" : formatFileSize(opt.fileSizeBytes);

        if (portrait) {
            // Line 1: [Format Badge] + 24px Full UTF-8 Font Name
            const Rect badgeR{r.x + 16, r.y + 10, 62, 28};
            canvas.fillRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, badgeBg);
            canvas.drawRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, supported ? TFT_BLACK : kMidGrayBorder);
            fonts.drawUiText(opt.formatTag.c_str(),
                             badgeR.x + badgeR.w / 2,
                             badgeR.y + 6,
                             16,
                             badgeFg,
                             badgeBg,
                             false,
                             true,
                             true);

            const std::string dispName = truncateUtf8Display(opt.displayName, 16);
            fonts.drawUiText(dispName.c_str(), r.x + 88, r.y + 12, 24, fg, cardBg, false, false, true);

            // Line 2 (24px): Left status | Right size/mode
            const char* leftStatus = isActive ? "● 使用中" : (supported ? "點擊套用" : opt.statusNote.c_str());
            fonts.drawUiText(leftStatus, r.x + 16, r.y + 46, 24, fg, cardBg, false, false, true);

            char rightMeta[64];
            if (opt.isBuiltIn) {
                std::snprintf(rightMeta, sizeof(rightMeta), "內建 24px 點陣");
            } else if (!supported) {
                std::snprintf(rightMeta, sizeof(rightMeta), "%s", szStr.c_str());
            } else {
                const char* modeTag = (opt.fileSizeBytes <= FontManager::kInMemoryFontMaxSize) ? "常駐" : "串流";
                std::snprintf(rightMeta, sizeof(rightMeta), "%s · %s", szStr.c_str(), modeTag);
            }
            fonts.drawUiText(rightMeta, r.x + r.w - 14, r.y + 46, 24, fg, cardBg, true, false, true);
        } else {
            // Landscape single-row card (all 24px)
            const Rect badgeR{r.x + 16, r.y + 15, 64, 30};
            canvas.fillRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, badgeBg);
            canvas.drawRoundRect(badgeR.x, badgeR.y, badgeR.w, badgeR.h, 5, supported ? TFT_BLACK : kMidGrayBorder);
            fonts.drawUiText(opt.formatTag.c_str(),
                             badgeR.x + badgeR.w / 2,
                             badgeR.y + 7,
                             16,
                             badgeFg,
                             badgeBg,
                             false,
                             true,
                             true);

            const std::string dispName = truncateUtf8Display(opt.displayName, 19);
            fonts.drawUiText(dispName.c_str(), r.x + 92, r.y + 18, 24, fg, cardBg, false, false, true);

            char rightMeta[96];
            if (opt.isBuiltIn) {
                std::snprintf(rightMeta,
                              sizeof(rightMeta),
                              "%s內建 24px 點陣",
                              isActive ? "● 使用中 · " : "");
            } else if (!supported) {
                std::snprintf(rightMeta,
                              sizeof(rightMeta),
                              "%s (%s)",
                              opt.statusNote.c_str(),
                              szStr.c_str());
            } else {
                const char* modeTag = (opt.fileSizeBytes <= FontManager::kInMemoryFontMaxSize) ? "常駐" : "串流";
                std::snprintf(rightMeta,
                              sizeof(rightMeta),
                              "%s%s · %s",
                              isActive ? "● 使用中 · " : "",
                              szStr.c_str(),
                              modeTag);
            }
            fonts.drawUiText(rightMeta, r.x + r.w - 14, r.y + 18, 24, fg, cardBg, true, false, true);
        }

        if (supported) {
            _buttons.push_back({r, UiCommand::FontPickerSelectFont, static_cast<int32_t>(idx)});
        }
        curY += rowH;
    }

    // Ergonomic Bottom Pagination Bar (identical to Bookshelf & TOC)
    const int32_t footerH = 76;
    const int32_t footerY = h - footerH;
    canvas.drawFastHLine(0, footerY, w, TFT_BLACK);

    const bool prevDisabled = (clampedPage == 0);
    const bool nextDisabled = (clampedPage + 1 >= totalPages);
    const int32_t btnW      = 146;
    const int32_t btnH      = 52;
    const int32_t btnY      = footerY + 10;

    drawButton(canvas,
               fonts,
               {18, btnY, btnW, btnH},
               "← 上一頁",
               24,
               false,
               prevDisabled,
               UiCommand::None);
    if (!prevDisabled) {
        _buttons.push_back({{0, footerY - 12, w / 3 + 20, footerH + 12}, UiCommand::FontPickerPrevPage, 0});
    }

    char footerInfo[64];
    std::snprintf(footerInfo,
                  sizeof(footerInfo),
                  "%u/%u頁 (共%u套)",
                  static_cast<unsigned>(clampedPage + 1),
                  static_cast<unsigned>(totalPages),
                  static_cast<unsigned>(totalFonts));
    fonts.drawUiText(footerInfo, w / 2, footerY + 24, 24, TFT_BLACK, TFT_WHITE, false, true, true);

    drawButton(canvas,
               fonts,
               {w - btnW - 18, btnY, btnW, btnH},
               "下一頁 →",
               24,
               false,
               nextDisabled,
               UiCommand::None);
    if (!nextDisabled) {
        const int32_t rx = w * 2 / 3 - 20;
        _buttons.push_back({{rx, footerY - 12, w - rx, footerH + 12}, UiCommand::FontPickerNextPage, 0});
    }
}

UiHitResult ReaderUi::hitTest(UiMode mode, int32_t x, int32_t y) const {
    for (const auto& btn : _buttons) {
        if (btn.rect.contains(x, y)) {
            return {btn.command, btn.payload};
        }
    }

    if ((mode == UiMode::OverlayMenu || mode == UiMode::JumpModal) && !_overlayBounds.contains(x, y)) {
        return {UiCommand::CloseOverlay, 0};
    }
    if (mode == UiMode::UsbPrompt && !_overlayBounds.contains(x, y)) {
        return {UiCommand::UsbPromptDecline, 0};
    }

    return {UiCommand::None, 0};
}

} // namespace vbook
