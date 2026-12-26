#pragma once

#include "../common/types.h"

#include <windows.h>
#include <dwmapi.h>
#include <d2d1.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif

namespace hkstroke::ui {

inline bool IsSystemDarkMode() {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 1;
    DWORD type = 0;
    DWORD size = sizeof(val);
    LONG rc = RegQueryValueExW(hkey, L"AppsUseLightTheme", nullptr, &type,
                               reinterpret_cast<LPBYTE>(&val), &size);
    RegCloseKey(hkey);
    if (rc != ERROR_SUCCESS || type != REG_DWORD) {
        return false;
    }
    return val == 0;
}

inline bool ResolveIsDark(UiTheme theme) {
    switch (theme) {
        case UiTheme::Dark:   return true;
        case UiTheme::Light:  return false;
        case UiTheme::System:
        default:              return IsSystemDarkMode();
    }
}

struct Palette {
    D2D1_COLOR_F panel_bg;
    D2D1_COLOR_F panel_border;
    D2D1_COLOR_F panel_top_sheen;
    D2D1_COLOR_F header_divider;
    D2D1_COLOR_F header_stroke_text;
    D2D1_COLOR_F header_muted_text;
    D2D1_COLOR_F badge_bg;
    D2D1_COLOR_F badge_border;
    D2D1_COLOR_F badge_text;
    D2D1_COLOR_F item_selected_bg;
    D2D1_COLOR_F item_selected_border;
    D2D1_COLOR_F item_hover_bg;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F key_label_bg;
    D2D1_COLOR_F key_label_text;
    D2D1_COLOR_F key_label_selected_bg;
    D2D1_COLOR_F key_label_selected_text;
    D2D1_COLOR_F candidate_text;
    D2D1_COLOR_F candidate_selected_text;
    D2D1_COLOR_F nav_text;
    D2D1_COLOR_F nav_disabled_text;
    D2D1_COLOR_F nav_hover_bg;
};

inline Palette MakePalette(bool is_dark, uint8_t opacity_percent, bool use_acrylic) {
    float op = std::clamp(static_cast<float>(opacity_percent) / 100.0f, 0.50f, 1.0f);
    // When live DWM acrylic is active behind the window, keep tint slightly lighter so blur shines through.
    float bg_alpha = use_acrylic ? (op * (is_dark ? 0.80f : 0.84f)) : op;

    Palette p{};
    if (is_dark) {
        p.panel_bg                = D2D1::ColorF(0.11f, 0.12f, 0.15f, bg_alpha);
        p.panel_border            = D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.15f);
        p.panel_top_sheen         = D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.08f);
        p.header_divider          = D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.09f);
        p.header_stroke_text      = D2D1::ColorF(0.92f, 0.95f, 1.00f, 0.96f);
        p.header_muted_text       = D2D1::ColorF(0.68f, 0.73f, 0.82f, 0.90f);
        p.badge_bg                = D2D1::ColorF(0.30f, 0.76f, 1.00f, 0.16f);
        p.badge_border            = D2D1::ColorF(0.30f, 0.76f, 1.00f, 0.36f);
        p.badge_text              = D2D1::ColorF(0.55f, 0.86f, 1.00f, 1.00f);
        p.accent                  = D2D1::ColorF(0.30f, 0.76f, 1.00f, 1.00f);
        p.item_selected_bg        = D2D1::ColorF(0.30f, 0.76f, 1.00f, 0.20f);
        p.item_selected_border    = D2D1::ColorF(0.30f, 0.76f, 1.00f, 0.48f);
        p.item_hover_bg           = D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.08f);
        p.key_label_bg            = D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.08f);
        p.key_label_text          = D2D1::ColorF(0.70f, 0.75f, 0.83f, 0.92f);
        p.key_label_selected_bg   = D2D1::ColorF(0.30f, 0.76f, 1.00f, 0.32f);
        p.key_label_selected_text = D2D1::ColorF(0.95f, 0.99f, 1.00f, 1.00f);
        p.candidate_text          = D2D1::ColorF(0.95f, 0.96f, 0.98f, 0.96f);
        p.candidate_selected_text = D2D1::ColorF(1.00f, 1.00f, 1.00f, 1.00f);
        p.nav_text                = D2D1::ColorF(0.82f, 0.87f, 0.95f, 0.90f);
        p.nav_disabled_text       = D2D1::ColorF(0.55f, 0.59f, 0.67f, 0.45f);
        p.nav_hover_bg            = D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.12f);
    } else {
        p.panel_bg                = D2D1::ColorF(0.975f, 0.980f, 0.992f, bg_alpha);
        p.panel_border            = D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.12f);
        p.panel_top_sheen         = D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.55f);
        p.header_divider          = D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.08f);
        p.header_stroke_text      = D2D1::ColorF(0.11f, 0.13f, 0.18f, 0.95f);
        p.header_muted_text       = D2D1::ColorF(0.36f, 0.40f, 0.48f, 0.92f);
        p.badge_bg                = D2D1::ColorF(0.00f, 0.40f, 0.75f, 0.11f);
        p.badge_border            = D2D1::ColorF(0.00f, 0.40f, 0.75f, 0.28f);
        p.badge_text              = D2D1::ColorF(0.00f, 0.35f, 0.67f, 1.00f);
        p.accent                  = D2D1::ColorF(0.00f, 0.40f, 0.75f, 1.00f);
        p.item_selected_bg        = D2D1::ColorF(0.00f, 0.40f, 0.75f, 0.12f);
        p.item_selected_border    = D2D1::ColorF(0.00f, 0.40f, 0.75f, 0.34f);
        p.item_hover_bg           = D2D1::ColorF(0.00f, 0.00f, 0.00f, 0.05f);
        p.key_label_bg            = D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.06f);
        p.key_label_text          = D2D1::ColorF(0.36f, 0.40f, 0.48f, 0.95f);
        p.key_label_selected_bg   = D2D1::ColorF(0.00f, 0.40f, 0.75f, 0.18f);
        p.key_label_selected_text = D2D1::ColorF(0.00f, 0.31f, 0.62f, 1.00f);
        p.candidate_text          = D2D1::ColorF(0.11f, 0.13f, 0.18f, 0.96f);
        p.candidate_selected_text = D2D1::ColorF(0.03f, 0.10f, 0.22f, 1.00f);
        p.nav_text                = D2D1::ColorF(0.22f, 0.26f, 0.34f, 0.90f);
        p.nav_disabled_text       = D2D1::ColorF(0.42f, 0.46f, 0.54f, 0.38f);
        p.nav_hover_bg            = D2D1::ColorF(0.00f, 0.00f, 0.00f, 0.07f);
    }
    return p;
}

inline std::wstring BuildStrokeGlyphString(const StrokeCode& raw) {
    std::wstring out;
    out.reserve(raw.size() * 2);
    for (size_t i = 0; i < raw.size(); ++i) {
        if (i > 0) out.push_back(L' ');
        out.push_back(StrokeToGlyph(raw[i]));
    }
    return out;
}

inline std::wstring FormatVkShortLabel(uint32_t vk) {
    if (vk >= '0' && vk <= '9') return std::wstring(1, static_cast<wchar_t>(vk));
    if (vk >= 'A' && vk <= 'Z') return std::wstring(1, static_cast<wchar_t>(vk));
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return L"N" + std::to_wstring(vk - VK_NUMPAD0);
    }
    switch (vk) {
        case VK_SPACE:      return L"Space";
        case VK_RETURN:     return L"Enter";
        case VK_BACK:       return L"Bksp";
        case VK_ESCAPE:     return L"Esc";
        case VK_TAB:        return L"Tab";
        case VK_PRIOR:      return L"PgUp";
        case VK_NEXT:       return L"PgDn";
        case VK_HOME:       return L"Home";
        case VK_END:        return L"End";
        case VK_LEFT:       return L"←";
        case VK_RIGHT:      return L"→";
        case VK_UP:         return L"↑";
        case VK_DOWN:       return L"↓";
        case VK_OEM_MINUS:  return L"-";
        case VK_OEM_PLUS:   return L"=";
        case VK_OEM_COMMA:  return L",";
        case VK_OEM_PERIOD: return L".";
        case VK_OEM_1:      return L";";
        case VK_OEM_2:      return L"/";
        case VK_OEM_3:      return L"`";
        case VK_OEM_4:      return L"[";
        case VK_OEM_5:      return L"\\";
        case VK_OEM_6:      return L"]";
        case VK_OEM_7:      return L"'";
        default: {
            UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
            if (scan != 0) {
                wchar_t buf[32]{};
                if (GetKeyNameTextW(static_cast<LONG>(scan << 16), buf, 32) > 0) {
                    return buf;
                }
            }
            wchar_t hex[16]{};
            swprintf(hex, 16, L"0x%02X", vk);
            return hex;
        }
    }
}

inline void ApplyWin11WindowAttributes(HWND hwnd, bool is_dark, bool use_acrylic, bool extend_frame) {
    if (!hwnd) return;

    BOOL dark_val = is_dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_val, sizeof(dark_val));

    // Rounded corners (Win11 native)
    int corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    // Acrylic transient backdrop (Win11 22H2+ native)
    int backdrop = use_acrylic ? 3 /* DWMSBT_TRANSIENTWINDOW */ : 1 /* DWMSBT_NONE */;
    DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));

    if (extend_frame) {
        MARGINS margins = { -1, -1, -1, -1 };
        DwmExtendFrameIntoClientArea(hwnd, &margins);
    }
}

inline float QueryWindowScale(HWND hwnd) {
    if (hwnd) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        static GetDpiForWindowFn fn = reinterpret_cast<GetDpiForWindowFn>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        if (fn) {
            UINT dpi = fn(hwnd);
            if (dpi >= 72 && dpi <= 480) {
                return static_cast<float>(dpi) / 96.0f;
            }
        }
    }
    HDC hdc = GetDC(nullptr);
    int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(nullptr, hdc);
    return std::clamp(static_cast<float>(dpi) / 96.0f, 1.0f, 3.0f);
}

} // namespace hkstroke::ui
