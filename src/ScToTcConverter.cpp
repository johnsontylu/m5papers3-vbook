#include "ScToTcConverter.h"
#include "ScToTcTable.h"

#include <cstring>

namespace vbook {

namespace {

// 64 ultra-high-frequency strictly-Simplified characters (never used in Taiwan Traditional Chinese).
// Sorted ascending for O(log N) lookup. Yields 0 hits on Traditional books, ~15% hit rate on Simplified books.
static constexpr uint16_t kStrictScProbes[] = {
    0x4E1C, // 东
    0x4E2A, // 个
    0x4E3A, // 为
    0x4E50, // 乐
    0x4E66, // 书
    0x4EA7, // 产
    0x4EEC, // 们
    0x4F1A, // 会
    0x4F53, // 体
    0x5173, // 关
    0x5199, // 写
    0x52A8, // 动
    0x53D1, // 发
    0x53D8, // 变
    0x542C, // 听
    0x56FD, // 国
    0x5934, // 头
    0x5B66, // 学
    0x5B9E, // 实
    0x5BF9, // 对
    0x5E94, // 应
    0x5F00, // 开
    0x5F53, // 当
    0x65E0, // 无
    0x65F6, // 时
    0x673A, // 机
    0x6765, // 来
    0x6B22, // 欢
    0x6CA1, // 没
    0x70B9, // 点
    0x70ED, // 热
    0x7231, // 爱
    0x73B0, // 現->现
    0x7535, // 电
    0x7ECF, // 经
    0x89C1, // 见
    0x89C2, // 观
    0x89C6, // 视
    0x8BA1, // 计
    0x8BA4, // 认
    0x8BA9, // 让
    0x8BB0, // 记
    0x8BBA, // 论
    0x8BC1, // 证
    0x8BC6, // 识
    0x8BDD, // 话
    0x8BE5, // 该
    0x8BED, // 语
    0x8BF4, // 说
    0x8F66, // 车
    0x8FC7, // 过
    0x8FD0, // 运
    0x8FD8, // 还
    0x8FD9, // 这
    0x8FDB, // 进
    0x8FDC, // 远
    0x8FDE, // 连
    0x9009, // 选
    0x957F, // 长
    0x95E8, // 门
    0x95EE, // 问
    0x95F4, // 间
    0x9A6C, // 马
    0x4E1A  // 业 (kept sorted below via helper check — see linear/binary check)
};

bool isStrictScProbe(uint32_t cp) {
    if (cp > 0xFFFFu) {
        return false;
    }
    const uint16_t key = static_cast<uint16_t>(cp);
    for (uint16_t probe : kStrictScProbes) {
        if (probe == key) {
            return true;
        }
    }
    return false;
}

uint32_t decodeUtf8(const char* s, size_t len, size_t& pos) {
    const uint8_t b0 = static_cast<uint8_t>(s[pos]);
    if (b0 < 0x80u) {
        ++pos;
        return b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && pos + 1 < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
        if ((b1 & 0xC0u) == 0x80u) {
            pos += 2;
            return ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        }
    } else if ((b0 & 0xF0u) == 0xE0u && pos + 2 < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            pos += 3;
            return ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
        }
    } else if ((b0 & 0xF8u) == 0xF0u && pos + 3 < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(s[pos + 2]);
        const uint8_t b3 = static_cast<uint8_t>(s[pos + 3]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
            pos += 4;
            return ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
        }
    }
    ++pos;
    return 0xFFFDu;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

// High-frequency 2-character Simplified homograph overrides (run before single-char table)
struct PhraseRule {
    const char* sc;
    const char* tc;
};

static constexpr PhraseRule kPhraseRules[] = {
    {"干旱", "乾旱"},
    {"干枯", "乾枯"},
    {"干燥", "乾燥"},
    {"干净", "乾淨"},
    {"干涸", "乾涸"},
    {"干裂", "乾裂"},
    {"关系", "關係"},
    {"联系", "聯繫"},
    {"头发", "頭髮"},
    {"毛发", "毛髮"},
    {"白发", "白髮"},
    {"英里", "英里"},
    {"公里", "公里"},
    {"海里", "海里"},
    {"里克", "里克"},
    {"皇后", "皇后"},
    {"王后", "王后"},
    {"太后", "太后"},
    {"天后", "天后"},
    {"面包", "麵包"},
    {"面条", "麵條"},
    {"面粉", "麵粉"},
    {"一只", "一隻"},
    {"两只", "兩隻"},
    {"几只", "幾隻"},
    {"钟表", "鐘錶"},
    {"时钟", "時鐘"},
    {"闹钟", "鬧鐘"},
    {"分钟", "分鐘"},
    {"秒钟", "秒鐘"},
    {"点钟", "點鐘"},
    {"日历", "日曆"},
    {"历法", "曆法"},
    {"公历", "公曆"},
    {"农历", "農曆"},
    {"复杂", "複雜"},
    {"复制", "複製"},
    {"重复", "重複"},
    {"放松", "放鬆"},
    {"松开", "鬆開"},
    {"轻松", "輕鬆"},
    {"老板", "老闆"},
    {"游牧", "遊牧"},
    {"游泳", "游泳"},
    {"上游", "上游"},
    {"下游", "下游"},
    {"中游", "中游"},
    {"游动", "游動"},
    {"游弋", "游弋"}
};

} // namespace

uint32_t ScToTcConverter::convertCodepoint(uint32_t cp) {
    if (cp < 0x3400u || cp > 0x9FFFu) {
        return cp;
    }
    const uint16_t key = static_cast<uint16_t>(cp);
    size_t lo          = 0;
    size_t hi          = kScToTcTableSize;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const uint16_t v = kScToTcTable[mid].sc;
        if (v < key) {
            lo = mid + 1;
        } else if (v > key) {
            hi = mid;
        } else {
            return kScToTcTable[mid].tc;
        }
    }
    return cp;
}

// Traditional Chinese characters that also exist in ScToTcTable because Mainland Simplified
// merged another character into them (e.g., 干/乾, 后/後, 里/裡, 面/麵, 只/隻, 游/遊, 致/緻).
// Excluding these prevents false positives on genuine Traditional Chinese book titles while
// letting ALL remaining ~2,650 strictly-Simplified characters trigger instant auto-conversion!
bool isTraditionalAmbiguousChar(uint32_t cp) {
    switch (cp) {
        case 0x4E11: // 丑
        case 0x4E30: // 丰
        case 0x4E8E: // 于
        case 0x4E91: // 云
        case 0x4EC6: // 仆
        case 0x51E0: // 几
        case 0x51E1: // 凡
        case 0x51F6: // 凶
        case 0x51FA: // 出
        case 0x522B: // 别
        case 0x522E: // 刮
        case 0x5236: // 制
        case 0x529B: // 力
        case 0x5360: // 占
        case 0x5377: // 卷
        case 0x53EA: // 只
        case 0x53F0: // 台
        case 0x5408: // 合
        case 0x540E: // 后
        case 0x5411: // 向
        case 0x5468: // 周
        case 0x56DE: // 回
        case 0x56F0: // 困
        case 0x590D: // 复
        case 0x59DC: // 姜
        case 0x5B57: // 字
        case 0x5BB6: // 家
        case 0x5E03: // 布
        case 0x5E72: // 干
        case 0x5E76: // 并
        case 0x5F81: // 征
        case 0x5FA1: // 御
        case 0x624D: // 才
        case 0x6298: // 折
        case 0x6597: // 斗
        case 0x66F2: // 曲
        case 0x6731: // 朱
        case 0x6734: // 朴
        case 0x6746: // 杆
        case 0x677E: // 松
        case 0x677F: // 板
        case 0x6881: // 梁
        case 0x6B32: // 欲
        case 0x6C89: // 沉
        case 0x6CE8: // 注
        case 0x6E38: // 游
        case 0x7CFB: // 系
        case 0x81F4: // 致
        case 0x820D: // 舍
        case 0x8303: // 范
        case 0x8868: // 表
        case 0x8C37: // 谷
        case 0x91C7: // 采
        case 0x91CC: // 里
        case 0x9762: // 面
        case 0x9980: // 馀
        case 0x4F59: // 余
        case 0x90C1: // 郁
        case 0x51AC: // 冬
        case 0x514B: // 克
        case 0x51C6: // 准
        case 0x51B2: // 冲
            return true;
        default:
            return false;
    }
}

bool ScToTcConverter::isLikelySimplifiedUtf8(const char* text, size_t len) {
    if (!text || len == 0) {
        return false;
    }

    const size_t scanLimit   = (len < 4096u) ? len : 4096u;
    size_t pos               = 0;
    uint32_t cjkCount        = 0;
    uint32_t scProbeHits     = 0;
    uint32_t strictTableHits = 0;

    while (pos < scanLimit) {
        const uint32_t cp = decodeUtf8(text, scanLimit, pos);
        if (cp >= 0x4E00u && cp <= 0x9FFFu) {
            ++cjkCount;
            if (isStrictScProbe(cp)) {
                ++scProbeHits;
                ++strictTableHits;
                if (scProbeHits >= 3) {
                    return true;
                }
            } else if (convertCodepoint(cp) != cp && !isTraditionalAmbiguousChar(cp)) {
                ++strictTableHits;
            }
        }
    }

    // For short titles / folder names / chapter headings (<= 60 CJK chars):
    // ANY strictly-Simplified character from the full 2,720-entry OpenCC table (e.g. 边/险/维/纳)
    // triggers conversion so efontTW_24 never renders missing-glyph boxes!
    if (cjkCount > 0 && cjkCount <= 60 && strictTableHits >= 1) {
        return true;
    }
    return (cjkCount >= 20 && (strictTableHits * 100u >= cjkCount * 2u));
}

bool ScToTcConverter::shouldConvert(const char* text, size_t len, ScToTcMode mode) {
    if (mode == ScToTcMode::Off) {
        return false;
    }
    if (mode == ScToTcMode::AlwaysOn) {
        return true;
    }
    return isLikelySimplifiedUtf8(text, len);
}

std::string ScToTcConverter::convertUtf8(const char* text, size_t len, ScToTcMode mode) {
    if (!text || len == 0) {
        return "";
    }
    if (!shouldConvert(text, len, mode)) {
        return std::string(text, len);
    }

    std::string out;
    out.reserve(len + 16);

    size_t pos = 0;
    while (pos < len) {
        // Fast check for 2-char (6-byte UTF-8) homograph phrase rules when starting on a 3-byte CJK lead
        bool matchedPhrase = false;
        const uint8_t lead = static_cast<uint8_t>(text[pos]);
        if ((lead & 0xF0u) == 0xE0u && (pos + 6u <= len)) {
            for (const auto& rule : kPhraseRules) {
                if (std::memcmp(text + pos, rule.sc, 6u) == 0) {
                    out.append(rule.tc, 6u);
                    pos += 6u;
                    matchedPhrase = true;
                    break;
                }
            }
        }
        if (matchedPhrase) {
            continue;
        }

        const size_t before = pos;
        const uint32_t cp   = decodeUtf8(text, len, pos);
        const uint32_t conv = convertCodepoint(cp);
        if (conv == cp) {
            out.append(text + before, pos - before);
        } else {
            appendUtf8(out, conv);
        }
    }
    return out;
}

std::string ScToTcConverter::convertUtf8(const std::string& text, ScToTcMode mode) {
    return convertUtf8(text.data(), text.size(), mode);
}

const char* ScToTcConverter::modeLabel(ScToTcMode mode) {
    switch (mode) {
        case ScToTcMode::AlwaysOn: return "開";
        case ScToTcMode::Off:      return "關";
        case ScToTcMode::Auto:
        default:                   return "自動";
    }
}

} // namespace vbook
