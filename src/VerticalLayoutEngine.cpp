#include "VerticalLayoutEngine.h"
#include <algorithm>

namespace vbook {

uint32_t VerticalLayoutConfig::computeHash() const {
    // FNV-1a 32-bit hash across all layout geometry fields
    uint32_t h = 2166136261u;
    auto mix = [&h](uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            h ^= (v & 0xFFu);
            h *= 16777619u;
            v >>= 8;
        }
    };
    mix(static_cast<uint32_t>(screenWidth));
    mix(static_cast<uint32_t>(screenHeight));
    mix(static_cast<uint32_t>(marginTop));
    mix(static_cast<uint32_t>(marginBottom));
    mix(static_cast<uint32_t>(marginLeft));
    mix(static_cast<uint32_t>(marginRight));
    mix(static_cast<uint32_t>(fontSize));
    mix(static_cast<uint32_t>(charSpacing));
    mix(static_cast<uint32_t>(lineSpacing));
    mix(static_cast<uint32_t>(paragraphIndentChars));
    mix(static_cast<uint32_t>((enablePunctCentering ? 1u : 0u) |
                              (enableKinsoku ? 2u : 0u) |
                              ((scToTcMode & 0x0Fu) << 4) |
                              ((static_cast<uint32_t>(textDirection) & 0x03u) << 8) |
                              (1u << 12))); // V3.7 XHTML strip + SC->TC cache epoch
    return h;
}

VerticalLayoutEngine::VerticalLayoutEngine() = default;

void VerticalLayoutEngine::setConfig(const VerticalLayoutConfig& config) {
    _cfg = config;
}

uint32_t VerticalLayoutEngine::nextUtf8Codepoint(const char* text, size_t len, size_t& pos) {
    if (!text || pos >= len) {
        return 0;
    }

    const uint8_t b0 = static_cast<uint8_t>(text[pos]);
    if (b0 < 0x80) {
        ++pos;
        return b0;
    }

    if ((b0 & 0xE0) == 0xC0 && pos + 1 < len) {
        const uint8_t b1 = static_cast<uint8_t>(text[pos + 1]);
        if ((b1 & 0xC0) == 0x80) {
            pos += 2;
            return ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        }
    } else if ((b0 & 0xF0) == 0xE0 && pos + 2 < len) {
        const uint8_t b1 = static_cast<uint8_t>(text[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(text[pos + 2]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            pos += 3;
            return ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
        }
    } else if ((b0 & 0xF8) == 0xF0 && pos + 3 < len) {
        const uint8_t b1 = static_cast<uint8_t>(text[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(text[pos + 2]);
        const uint8_t b3 = static_cast<uint8_t>(text[pos + 3]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            pos += 4;
            return ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
        }
    }

    // Invalid UTF-8 byte: advance by 1 and emit replacement char
    ++pos;
    return 0xFFFD;
}

uint32_t VerticalLayoutEngine::substituteVerticalCodepoint(uint32_t cp) {
    switch (cp) {
        // Parentheses: （ ） ( ) -> ︵ ︶
        case 0xFF08: case 0x0028: return 0xFE35;
        case 0xFF09: case 0x0029: return 0xFE36;

        // Corner brackets (Taiwan primary quotes) & Simplified curly double quotes: 「 」 “ ” -> ﹁ ﹂
        case 0x300C: case 0x201C: return 0xFE41;
        case 0x300D: case 0x201D: return 0xFE42;

        // White corner brackets (Taiwan nested quotes) & Simplified curly single quotes: 『 』 ‘ ’ -> ﹃ ﹄
        case 0x300E: case 0x2018: return 0xFE43;
        case 0x300F: case 0x2019: return 0xFE44;

        // Ratio colon used in some Simplified EPUBs -> Fullwidth colon
        case 0x2236: return 0xFF1A;

        // Black lenticular brackets: 【 】 -> ︻ ︼
        case 0x3010: return 0xFE3B;
        case 0x3011: return 0xFE3C;

        // Double angle brackets (Book titles): 《 》 -> ︽ ︾
        case 0x300A: return 0xFE3D;
        case 0x300B: return 0xFE3E;

        // Single angle brackets: 〈 〉 -> ︿ ﹀
        case 0x3008: return 0xFE3F;
        case 0x3009: return 0xFE40;

        // Tortoise shell brackets: 〔 〕 -> ︹ ︺
        case 0x3014: return 0xFE39;
        case 0x3015: return 0xFE3A;

        // Curly braces: ｛ ｝ -> ︷ ︸
        case 0xFF5B: case 0x007B: return 0xFE37;
        case 0xFF5D: case 0x007D: return 0xFE38;

        // Em-dash / Box horizontal / En-dash: — ─ – -> ︱
        case 0x2014: case 0x2500: case 0x2013: case 0x2015: return 0xFE31;

        // Horizontal ellipsis: … -> ⋮ (also rendered via crisp vertical 3-dot glyph)
        case 0x2026: return 0x22EE;

        // Wave dash / Full-width tilde: ～ -> ︱-style / keep or map if needed
        default: return cp;
    }
}

bool VerticalLayoutEngine::isVerticalDash(uint32_t cp) {
    return cp == 0x2014 || cp == 0x2500 || cp == 0x2013 || cp == 0x2015 || cp == 0xFE31;
}

bool VerticalLayoutEngine::isVerticalEllipsis(uint32_t cp) {
    return cp == 0x2026 || cp == 0x22EE || cp == 0xFE19;
}

bool VerticalLayoutEngine::isCenterPunctuation(uint32_t cp) {
    switch (cp) {
        case 0x3002: // 。
        case 0xFF0C: // ，
        case 0x3001: // 、
        case 0xFF1B: // ；
        case 0xFF1A: // ：
        case 0xFF01: // ！
        case 0xFF1F: // ？
        case 0xFF0E: // ．
        case 0x00B7: // ·
        case 0x2027: // ‧
            return true;
        default:
            return false;
    }
}

bool VerticalLayoutEngine::isNoStartOfLine(uint32_t cp) {
    switch (cp) {
        // Closing punctuation & mid-sentence marks prohibited at column head (避頭點)
        case 0xFF0C: // ，
        case 0x3002: // 。
        case 0x3001: // 、
        case 0x300D: // 」
        case 0x201D: // ”
        case 0xFE42: // ﹂
        case 0xFF09: // ）
        case 0xFE36: // ︶
        case 0x300F: // 』
        case 0x2019: // ’
        case 0xFE44: // ﹄
        case 0x3011: // 】
        case 0xFE3C: // ︼
        case 0x300B: // 》
        case 0xFE3E: // ︾
        case 0x3009: // 〉
        case 0xFE40: // ﹀
        case 0x3015: // 〕
        case 0xFE3A: // ︺
        case 0xFF5D: // ｝
        case 0xFE38: // ︸
        case 0xFF01: // ！
        case 0xFF1F: // ？
        case 0xFF1B: // ；
        case 0xFF1A: // ：
        case 0x002C: // ,
        case 0x002E: // .
        case 0x0021: // !
        case 0x003F: // ?
        case 0x003B: // ;
        case 0x003A: // :
        case 0x0029: // )
        case 0x005D: // ]
        case 0x007D: // }
            return true;
        default:
            return false;
    }
}

bool VerticalLayoutEngine::isNoEndOfLine(uint32_t cp) {
    switch (cp) {
        // Opening brackets/quotes prohibited at column tail (避尾點)
        case 0x300C: // 「
        case 0x201C: // “
        case 0xFE41: // ﹁
        case 0xFF08: // （
        case 0xFE35: // ︵
        case 0x300E: // 『
        case 0x2018: // ‘
        case 0xFE43: // ﹃
        case 0x3010: // 【
        case 0xFE3B: // ︻
        case 0x300A: // 《
        case 0xFE3D: // ︽
        case 0x3008: // 〈
        case 0xFE3F: // ︿
        case 0x3014: // 〔
        case 0xFE39: // ︹
        case 0xFF5B: // ｛
        case 0xFE37: // ︷
        case 0x0028: // (
        case 0x005B: // [
        case 0x007B: // {
            return true;
        default:
            return false;
    }
}

PageLayoutResult VerticalLayoutEngine::layoutPage(const char* utf8Text,
                                                  size_t textLen,
                                                  size_t startOffset,
                                                  FontManager* fontMgr,
                                                  bool dryRun,
                                                  AbortFn abortFn,
                                                  void* abortCtx) const {
    if (_cfg.textDirection == TextDirection::Horizontal) {
        return layoutPageHorizontal(utf8Text, textLen, startOffset, fontMgr, dryRun, abortFn, abortCtx);
    }

    PageLayoutResult result{};
    result.startOffset = startOffset;
    result.nextOffset  = startOffset;

    if (!utf8Text || startOffset >= textLen) {
        result.reachedEnd = true;
        result.nextOffset = textLen;
        return result;
    }

    const int32_t cellSize    = std::max<int32_t>(16, static_cast<int32_t>(_cfg.fontSize));
    const int32_t charAdvance = cellSize + _cfg.charSpacing;
    const int32_t lineAdvance = cellSize + _cfg.lineSpacing;

    const int32_t startX = _cfg.screenWidth - _cfg.marginRight - cellSize;
    const int32_t minX   = _cfg.marginLeft;
    const int32_t startY = _cfg.marginTop;
    const int32_t maxY   = _cfg.screenHeight - _cfg.marginBottom;

    const int32_t usableHeight = maxY - startY;
    const int32_t maxCharsPerCol = std::max<int32_t>(
        1, (usableHeight + _cfg.charSpacing) / std::max<int32_t>(1, charAdvance));

    // Allow hanging punctuation slightly into bottom margin while keeping status bar clear
    const int32_t maxHangBottomY = _cfg.screenHeight - 28;

    struct PendingCell {
        uint32_t       origCp;
        uint32_t       displayCp;
        size_t         byteOffset;
        int32_t        cellX;
        int32_t        cellY;
        GlyphAlignMode alignMode;
    };

    std::vector<PendingCell> colCells;
    colCells.reserve(static_cast<size_t>(maxCharsPerCol + 2));

    auto flushColumn = [&]() {
        if (!dryRun && fontMgr) {
            for (const auto& cell : colCells) {
                fontMgr->drawGlyphInCell(
                    cell.displayCp,
                    cell.cellX,
                    cell.cellY,
                    static_cast<uint16_t>(cellSize),
                    TFT_BLACK,
                    TFT_WHITE,
                    cell.alignMode);
                if (abortFn && abortFn(abortCtx)) {
                    result.aborted = true;
                    break;
                }
            }
        }
        result.charsRendered += static_cast<uint32_t>(colCells.size());
        colCells.clear();
    };

    int32_t curX = startX;
    size_t  pos  = startOffset;

    // Determine whether we are starting at the beginning of a paragraph
    bool atParagraphStart = (startOffset == 0) || (utf8Text[startOffset - 1] == '\n');

    while (pos < textLen && curX >= minX) {
        colCells.clear();
        int32_t row = 0;
        bool colHasHanging = false;
        bool columnStarted = false;

        // Skip leading carriage returns / blank lines at top of page? Preserve intentional blank lines
        // Apply 2-em Taiwan paragraph indent if at paragraph start and first char isn't already whitespace
        if (atParagraphStart && _cfg.paragraphIndentChars > 0) {
            size_t peekPos = pos;
            const uint32_t peekCp = nextUtf8Codepoint(utf8Text, textLen, peekPos);
            if (peekCp != '\n' && peekCp != '\r' && peekCp != ' ' && peekCp != 0x3000) {
                row = std::min<int32_t>(_cfg.paragraphIndentChars, maxCharsPerCol - 1);
            }
        }

        while (pos < textLen) {
            const size_t charStart = pos;
            const uint32_t cp = nextUtf8Codepoint(utf8Text, textLen, pos);

            // Ignore Windows CR and UTF-8 BOM
            if (cp == '\r' || cp == 0xFEFF) {
                continue;
            }

            // Explicit paragraph break
            if (cp == '\n') {
                atParagraphStart = true;
                columnStarted = true;
                break;
            }

            // Trim redundant ASCII spaces at column top (unless paragraph indent)
            if (row == 0 && colCells.empty() && (cp == ' ' || cp == '\t')) {
                continue;
            }

            atParagraphStart = false;

            // --- Kinsoku Shori Rule 1: No-End-of-Line (避尾點) ---
            // Opening quotes/brackets must not sit isolated at the last row of a column.
            if (_cfg.enableKinsoku && row == (maxCharsPerCol - 1) && isNoEndOfLine(cp) && !colCells.empty()) {
                pos = charStart; // Push this opening mark to the top of the next column
                break;
            }

            // --- Column Full Check + Kinsoku Shori Rule 2: No-Start-of-Line (避頭點) ---
            if (row >= maxCharsPerCol) {
                if (_cfg.enableKinsoku && isNoStartOfLine(cp)) {
                    // Option A: Hang/squeeze single closing punctuation slightly past bottom baseline
                    const int32_t hangY = colCells.empty()
                                              ? (startY + maxCharsPerCol * charAdvance)
                                              : (colCells.back().cellY + cellSize + 1);
                    if (!colHasHanging && (hangY + cellSize <= maxHangBottomY)) {
                        const uint32_t dispCp = substituteVerticalCodepoint(cp);
                        GlyphAlignMode mode   = GlyphAlignMode::Normal;
                        if (isVerticalDash(cp)) {
                            mode = GlyphAlignMode::VerticalDash;
                        } else if (isVerticalEllipsis(cp)) {
                            mode = GlyphAlignMode::VerticalEllipsis;
                        } else if (_cfg.enablePunctCentering && isCenterPunctuation(dispCp)) {
                            mode = GlyphAlignMode::CenterPunct;
                        }
                        colCells.push_back({cp, dispCp, charStart, curX, hangY, mode});
                        colHasHanging = true;
                        columnStarted = true;
                        // Column is now strictly complete after hanging mark
                        break;
                    }

                    // Option B: Push-down — pull previous normal character down to next column/page
                    // so the closing punctuation follows it instead of starting the next column alone.
                    if (colCells.size() >= 2 && !isNoStartOfLine(colCells.back().origCp)) {
                        pos = colCells.back().byteOffset;
                        colCells.pop_back();
                        break;
                    }
                }

                // Normal column wrap: rewind current char to start of next column
                pos = charStart;
                break;
            }

            // Place glyph into current column slot
            const uint32_t dispCp = substituteVerticalCodepoint(cp);
            GlyphAlignMode mode   = GlyphAlignMode::Normal;
            if (isVerticalDash(cp)) {
                mode = GlyphAlignMode::VerticalDash;
            } else if (isVerticalEllipsis(cp)) {
                mode = GlyphAlignMode::VerticalEllipsis;
            } else if (_cfg.enablePunctCentering && isCenterPunctuation(dispCp)) {
                mode = GlyphAlignMode::CenterPunct;
            }

            const int32_t cellY = startY + row * charAdvance;
            colCells.push_back({cp, dispCp, charStart, curX, cellY, mode});
            columnStarted = true;
            ++row;
        }

        flushColumn();
        if (result.aborted) {
            break;
        }
        if (columnStarted || pos < textLen) {
            ++result.columnsUsed;
        }
        curX -= lineAdvance;
    }

    // Guarantee forward progress even in degenerate layouts
    if (pos == startOffset && pos < textLen) {
        nextUtf8Codepoint(utf8Text, textLen, pos);
    }

    result.nextOffset = pos;
    result.reachedEnd = (pos >= textLen);
    return result;
}


// Horizontal layout: lines run left-to-right, top-to-bottom. This is the exact
// transpose of the vertical algorithm above, with three deliberate differences:
//  - no vertical glyph substitution (brackets/quotes keep their horizontal forms)
//  - no punctuation centering (marks sit on the normal baseline cell)
//  - kinsoku hang goes into the right margin instead of the bottom margin
// Glyph cells stay monospace in v1 (ASCII included); no word-wrap yet.
PageLayoutResult VerticalLayoutEngine::layoutPageHorizontal(const char* utf8Text,
                                                            size_t textLen,
                                                            size_t startOffset,
                                                            FontManager* fontMgr,
                                                            bool dryRun,
                                                            AbortFn abortFn,
                                                            void* abortCtx) const {
    PageLayoutResult result{};
    result.startOffset = startOffset;
    result.nextOffset  = startOffset;

    if (!utf8Text || startOffset >= textLen) {
        result.reachedEnd = true;
        result.nextOffset = textLen;
        return result;
    }

    const int32_t cellSize    = std::max<int32_t>(16, static_cast<int32_t>(_cfg.fontSize));
    const int32_t charAdvance = cellSize + _cfg.charSpacing;
    const int32_t lineAdvance = cellSize + _cfg.lineSpacing;

    const int32_t startX = _cfg.marginLeft;
    const int32_t startY = _cfg.marginTop;
    const int32_t maxY   = _cfg.screenHeight - _cfg.marginBottom;

    const int32_t usableWidth    = _cfg.screenWidth - _cfg.marginLeft - _cfg.marginRight;
    const int32_t maxCharsPerLine = std::max<int32_t>(
        1, (usableWidth + _cfg.charSpacing) / std::max<int32_t>(1, charAdvance));

    // Allow hanging punctuation into the right margin. Closing marks are far
    // narrower than a full cell, so 3/4 cell of ink room is enough; the glyph
    // blit clips at the framebuffer edge regardless.
    const int32_t maxHangRightX = _cfg.screenWidth - 2;

    struct PendingCell {
        uint32_t origCp;
        size_t   byteOffset;
        int32_t  cellX;
        int32_t  cellY;
    };

    std::vector<PendingCell> lineCells;
    lineCells.reserve(static_cast<size_t>(maxCharsPerLine + 2));

    auto flushLine = [&]() {
        if (!dryRun && fontMgr) {
            for (const auto& cell : lineCells) {
                fontMgr->drawGlyphInCell(cell.origCp,
                                         cell.cellX,
                                         cell.cellY,
                                         static_cast<uint16_t>(cellSize),
                                         TFT_BLACK,
                                         TFT_WHITE,
                                         GlyphAlignMode::Normal);
                if (abortFn && abortFn(abortCtx)) {
                    result.aborted = true;
                    break;
                }
            }
        }
        result.charsRendered += static_cast<uint32_t>(lineCells.size());
        lineCells.clear();
    };

    int32_t curY = startY;
    size_t  pos  = startOffset;

    bool atParagraphStart = (startOffset == 0) || (utf8Text[startOffset - 1] == '\n');

    while (pos < textLen && (curY + cellSize) <= maxY) {
        lineCells.clear();
        int32_t col = 0;
        bool lineHasHanging = false;
        bool lineStarted = false;

        if (atParagraphStart && _cfg.paragraphIndentChars > 0) {
            size_t peekPos = pos;
            const uint32_t peekCp = nextUtf8Codepoint(utf8Text, textLen, peekPos);
            if (peekCp != '\n' && peekCp != '\r' && peekCp != ' ' && peekCp != 0x3000) {
                col = std::min<int32_t>(_cfg.paragraphIndentChars, maxCharsPerLine - 1);
            }
        }

        while (pos < textLen) {
            const size_t charStart = pos;
            const uint32_t cp = nextUtf8Codepoint(utf8Text, textLen, pos);

            if (cp == '\r' || cp == 0xFEFF) {
                continue;
            }

            if (cp == '\n') {
                atParagraphStart = true;
                lineStarted = true;
                break;
            }

            if (col == 0 && lineCells.empty() && (cp == ' ' || cp == '\t')) {
                continue;
            }

            atParagraphStart = false;

            // Kinsoku Rule 1: opening quotes/brackets must not end a line
            if (_cfg.enableKinsoku && col == (maxCharsPerLine - 1) && isNoEndOfLine(cp) && !lineCells.empty()) {
                pos = charStart;
                break;
            }

            // Line full + Kinsoku Rule 2: closing punctuation must not start a line
            if (col >= maxCharsPerLine) {
                if (_cfg.enableKinsoku && isNoStartOfLine(cp)) {
                    const int32_t hangX = lineCells.empty()
                                              ? (startX + maxCharsPerLine * charAdvance)
                                              : (lineCells.back().cellX + cellSize + 1);
                    if (!lineHasHanging && (hangX + (cellSize * 3) / 4 <= maxHangRightX)) {
                        lineCells.push_back({cp, charStart, hangX, curY});
                        lineHasHanging = true;
                        lineStarted = true;
                        break;
                    }
                    if (lineCells.size() >= 2 && !isNoStartOfLine(lineCells.back().origCp)) {
                        pos = lineCells.back().byteOffset;
                        lineCells.pop_back();
                        break;
                    }
                }
                pos = charStart;
                break;
            }

            const int32_t cellX = startX + col * charAdvance;
            lineCells.push_back({cp, charStart, cellX, curY});
            lineStarted = true;
            ++col;
        }

        flushLine();
        if (result.aborted) {
            break;
        }
        if (lineStarted || pos < textLen) {
            ++result.columnsUsed; // Reused as lines-used count in horizontal mode
        }
        curY += lineAdvance;
    }

    if (pos == startOffset && pos < textLen) {
        nextUtf8Codepoint(utf8Text, textLen, pos);
    }

    result.nextOffset = pos;
    result.reachedEnd = (pos >= textLen);
    return result;
}

std::vector<uint32_t> VerticalLayoutEngine::paginateAll(const char* utf8Text, size_t textLen) const {
    std::vector<uint32_t> offsets;
    if (!utf8Text || textLen == 0) {
        offsets.push_back(0);
        return offsets;
    }

    size_t cursor = 0;
    uint32_t pageCounter = 0;
    while (cursor < textLen) {
        offsets.push_back(static_cast<uint32_t>(cursor));
        const PageLayoutResult page = layoutPage(utf8Text, textLen, cursor, nullptr, true);
        if (page.nextOffset <= cursor) {
            break;
        }
        cursor = page.nextOffset;
        if ((++pageCounter & 0x0Fu) == 0) {
            yield(); // Feed ESP32-S3 watchdog during long chapter pagination
        }
    }

    if (offsets.empty()) {
        offsets.push_back(0);
    }
    return offsets;
}

} // namespace vbook
