#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hkstroke {

// Canonical 5-stroke + wildcard codes (iPhone-style full stroke only; NO 3+3 rule).
enum class Stroke : uint8_t {
    Heng     = 1, // 橫 一 (default: U)
    Shu      = 2, // 豎 丨 (default: I)
    Pie      = 3, // 撇 丿 (default: O)
    Dian     = 4, // 點 丶 (default: J)
    Zhe      = 5, // 折 フ (default: K)
    Wildcard = 6, // 通配 ＊ (default: L)
};

inline constexpr char StrokeToDigit(Stroke s) noexcept {
    switch (s) {
        case Stroke::Heng:     return '1';
        case Stroke::Shu:      return '2';
        case Stroke::Pie:      return '3';
        case Stroke::Dian:     return '4';
        case Stroke::Zhe:      return '5';
        case Stroke::Wildcard: return '*';
        default:               return '?';
    }
}

inline constexpr wchar_t StrokeToGlyph(char code) noexcept {
    switch (code) {
        case '1': return L'\u4E00'; // 一
        case '2': return L'\u4E28'; // 丨
        case '3': return L'\u4E3F'; // 丿
        case '4': return L'\u4E36'; // 丶
        case '5': return L'\u30D5'; // フ
        case '*': return L'\uFF0A'; // ＊
        default:  return L'?';
    }
}

// Single stroke sequence represented with '1'-'5' and '*' (never truncated to 3+3).
using StrokeCode = std::string;

enum class CandidateMode : uint8_t {
    Hidden     = 0,
    Composing  = 1, // Active full-stroke lookup
    Prediction = 2, // Instant iPhone-style next-word / phrase prediction (聯想字)
};

enum class InputMode : uint8_t {
    Chinese = 0,
    English = 1,
};

enum class UiTheme : uint8_t {
    System = 0,
    Dark   = 1,
    Light  = 2,
};

enum class UiLayout : uint8_t {
    Horizontal = 0,
    Vertical   = 1,
};

enum class ToggleKey : uint8_t {
    Shift      = 0, // Either Left or Right Shift tap
    LeftShift  = 1,
    RightShift = 2,
    CtrlSpace  = 3,
    CapsLock   = 4,
};

struct Candidate {
    std::wstring text;       // UTF-16 character or multi-char phrase (NO 出碼 hints attached)
    uint32_t     score = 0;  // Higher is better (HK freq + user learning boost)
    bool         is_exact = false;
    bool         is_prediction = false;
    bool         is_user_boosted = false;
};

struct PunctuationRule {
    char         ascii_key = 0;   // e.g. ',', '.', '?', '!', ':', ';', '(', ')', ...
    std::wstring output;          // e.g. L"，", L"。", L"？", L"！", ...
    std::wstring closing_output;  // Optional pair closing (e.g. L"」", L"』") for alternating quotes
    bool         is_paired = false;
};

struct KeyBindings {
    // 3-over-3 mobile-style default grid: U/I/O over J/K/L.
    uint32_t key_heng     = 'U'; // 橫 一 ('1')
    uint32_t key_shu      = 'I'; // 豎 丨 ('2')
    uint32_t key_pie      = 'O'; // 撇 丿 ('3')
    uint32_t key_dian     = 'J'; // 點 丶 ('4')
    uint32_t key_zhe      = 'K'; // 折 フ ('5')
    uint32_t key_wildcard = 'L'; // 通配 ＊ ('*')

    // Traditional 1-9 candidate selection keys (up to 9 entries).
    std::vector<uint32_t> selection_keys = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };

    // Action keys (Windows VK codes).
    uint32_t key_commit_first = 0x20; // VK_SPACE
    uint32_t key_commit_raw   = 0x0D; // VK_RETURN
    uint32_t key_backspace    = 0x08; // VK_BACK
    uint32_t key_cancel       = 0x1B; // VK_ESCAPE
    uint32_t key_prev_page    = 0xBD; // VK_OEM_MINUS ('-')
    uint32_t key_next_page    = 0xBB; // VK_OEM_PLUS ('=')
    uint32_t key_prev_page_alt = 0x21; // VK_PRIOR (PageUp)
    uint32_t key_next_page_alt = 0x22; // VK_NEXT (PageDown)

    // Language toggle settings (tap duration prevents gaming sprint Shift hold from toggling).
    ToggleKey toggle_key         = ToggleKey::Shift;
    uint32_t  shift_tap_max_ms   = 400;

    // Configurable Chinese punctuation rules when in Chinese mode and not composing.
    std::vector<PunctuationRule> punctuation_rules;
};

struct AppSettings {
    int         schema_version     = 1;
    UiTheme     theme              = UiTheme::System;
    UiLayout    layout             = UiLayout::Horizontal;
    float       font_size_pt       = 16.0f;
    uint8_t     opacity_percent    = 88;    // 50..100
    bool        use_acrylic        = true;
    int         page_size          = 9;     // 5..9
    bool        enable_prediction  = true;  // iPhone-style automatic next-word prediction
    bool        enable_user_learn  = true;  // Adaptive local frequency learning
    bool        full_width_punct   = true;  // Use HK Chinese punctuation in Chinese mode
    bool        show_mode_toast    = true;  // Brief non-activating 中/英 pill on Shift toggle
    InputMode   default_mode       = InputMode::Chinese;
    KeyBindings keys;

    static AppSettings MakeDefaults();
};

inline std::vector<PunctuationRule> DefaultHkPunctuationRules() {
    return {
        { ',',  L"\uFF0C", L"", false },        // ，
        { '.',  L"\u3002", L"", false },        // 。
        { '?',  L"\uFF1F", L"", false },        // ？
        { '!',  L"\uFF01", L"", false },        // ！
        { ':',  L"\uFF1A", L"", false },        // ：
        { ';',  L"\uFF1B", L"", false },        // ；
        { '(',  L"\uFF08", L"", false },        // （
        { ')',  L"\uFF09", L"", false },        // ）
        { '[',  L"\u300C", L"", false },        // 「
        { ']',  L"\u300D", L"", false },        // 」
        { '{',  L"\u300E", L"", false },        // 『
        { '}',  L"\u300F", L"", false },        // 』
        { '\\', L"\u3001", L"", false },        // 、
        { '<',  L"\u300A", L"", false },        // 《
        { '>',  L"\u300B", L"", false },        // 》
        { '\'', L"\u300C", L"\u300D", true },   // 「」
        { '"',  L"\u300E", L"\u300F", true },   // 『』
        { '~',  L"\uFF5E", L"", false },        // ～
        { '^',  L"\u2026\u2026", L"", false },  // ……
    };
}

inline AppSettings AppSettings::MakeDefaults() {
    AppSettings s;
    s.keys.punctuation_rules = DefaultHkPunctuationRules();
    return s;
}

} // namespace hkstroke
