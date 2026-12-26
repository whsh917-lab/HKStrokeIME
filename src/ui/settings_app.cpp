#include "../config/config_manager.h"
#include "../common/guids.h"
#include "../common/types.h"
#include "../common/utf_util.h"
#include "ui_theme.h"

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using namespace hkstroke;

constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT kTrayIconId = 1;
constexpr wchar_t kSettingsWndClass[] = L"HKStrokeIME_SettingsWindow";
constexpr wchar_t kSingleInstanceMutex[] = L"Local\\HKStrokeSettings_SingleInstance";

// Menu commands
constexpr UINT IDM_TRAY_OPEN  = 4001;
constexpr UINT IDM_TRAY_RESET = 4002;
constexpr UINT IDM_TRAY_EXIT  = 4003;

// Control IDs
enum CtrlId : int {
    IDC_TAB_MAIN = 100,

    // Bottom bar
    IDC_BTN_SAVE       = 110,
    IDC_BTN_TRAY       = 111,
    IDC_LBL_STATUS     = 112,

    // Tab 0: Appearance & General
    IDC_CMB_LAYOUT     = 201,
    IDC_CMB_THEME      = 202,
    IDC_SLD_FONT       = 203,
    IDC_LBL_FONT_VAL   = 204,
    IDC_SLD_OPACITY    = 205,
    IDC_LBL_OPAC_VAL   = 206,
    IDC_CMB_PAGESIZE   = 207,
    IDC_CHK_ACRYLIC    = 208,
    IDC_CHK_PREDICT    = 209,
    IDC_CHK_LEARN      = 210,
    IDC_CHK_PUNCT      = 211,
    IDC_CHK_TOAST      = 212,
    IDC_CMB_DEFMODE    = 213,
    IDC_BTN_RESET      = 214,

    // Tab 1: Key Remapping
    IDC_KEY_HENG       = 301,
    IDC_KEY_SHU        = 302,
    IDC_KEY_PIE        = 303,
    IDC_KEY_DIAN       = 304,
    IDC_KEY_ZHE        = 305,
    IDC_KEY_WILD       = 306,

    IDC_SEL_BASE       = 320, // 320..328

    IDC_ACT_COMMIT     = 340,
    IDC_ACT_RAW        = 341,
    IDC_ACT_BKSP       = 342,
    IDC_ACT_CANCEL     = 343,
    IDC_ACT_PREV       = 344,
    IDC_ACT_NEXT       = 345,
    IDC_ACT_PREV_ALT   = 346,
    IDC_ACT_NEXT_ALT   = 347,

    IDC_CMB_TOGGLE     = 360,
    IDC_EDT_TAPMS      = 361,

    IDC_LV_PUNCT       = 370,
    IDC_EDT_P_ASCII    = 371,
    IDC_EDT_P_OUT      = 372,
    IDC_EDT_P_CLOSE    = 373,
    IDC_CHK_P_PAIRED   = 374,
    IDC_BTN_P_SAVE     = 375,
    IDC_BTN_P_DEL      = 376,
    IDC_BTN_P_DEFAULT  = 377,

    // Tab 2: Portable & Sync
    IDC_EDT_PORT_DIR   = 401,
    IDC_LBL_PORT_INFO  = 402,
    IDC_BTN_EXPORT     = 403,
    IDC_BTN_IMPORT     = 404,
    IDC_BTN_SET_PORT   = 405,
    IDC_BTN_RESET_PORT = 406,
    IDC_BTN_OPEN_PORT  = 407,
};

struct AppState {
    HINSTANCE hinst = nullptr;
    HWND hwnd = nullptr;
    HWND tab = nullptr;
    HFONT font_normal = nullptr;
    HFONT font_bold = nullptr;
    HFONT font_title = nullptr;
    HICON icon_large = nullptr;
    HICON icon_small = nullptr;
    HBRUSH bg_brush = nullptr;

    std::wstring module_dir;
    ConfigManager config;
    AppSettings draft = AppSettings::MakeDefaults();

    int current_tab = 0;
    int capturing_ctrl_id = 0; // non-zero when waiting for a rebind keypress
    bool exiting = false;
    bool is_dark = false;
    float scale = 1.0f;

    std::vector<HWND> tab_ctrls[3];
    HWND btn_save = nullptr;
    HWND btn_tray = nullptr;
    HWND lbl_status = nullptr;

    // Key controls cache
    HWND cmb_layout = nullptr;
    HWND cmb_theme = nullptr;
    HWND sld_font = nullptr;
    HWND lbl_font_val = nullptr;
    HWND sld_opacity = nullptr;
    HWND lbl_opac_val = nullptr;
    HWND cmb_pagesize = nullptr;
    HWND chk_acrylic = nullptr;
    HWND chk_predict = nullptr;
    HWND chk_learn = nullptr;
    HWND chk_punct = nullptr;
    HWND chk_toast = nullptr;
    HWND cmb_defmode = nullptr;

    HWND cmb_toggle = nullptr;
    HWND edt_tapms = nullptr;
    HWND lv_punct = nullptr;
    HWND edt_p_ascii = nullptr;
    HWND edt_p_out = nullptr;
    HWND edt_p_close = nullptr;
    HWND chk_p_paired = nullptr;

    HWND edt_port_dir = nullptr;
    HWND lbl_port_info = nullptr;
};

AppState* g_app = nullptr;

std::wstring GetExeDirectory() {
    wchar_t path[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L".";
    std::wstring s(path, n);
    size_t pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : s.substr(0, pos);
}

HICON CreateAppIcon(int size) {
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP color_bmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi),
                                         DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!color_bmp || !bits) return nullptr;

    auto* px = static_cast<uint32_t*>(bits);
    float r = size * 0.22f;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            float dx = 0.0f, dy = 0.0f;
            if (x < r) dx = r - x - 0.5f;
            else if (x > size - r - 1) dx = x - (size - r - 0.5f);
            if (y < r) dy = r - y - 0.5f;
            else if (y > size - r - 1) dy = y - (size - r - 0.5f);
            float dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= r + 0.5f) {
                float alpha = std::clamp(r + 0.5f - dist, 0.0f, 1.0f);
                // Win11 Fluent cyan-blue gradient
                float t = static_cast<float>(y) / static_cast<float>(size);
                uint32_t cr = static_cast<uint32_t>(0 + 28 * (1.0f - t));
                uint32_t cg = static_cast<uint32_t>(103 + 75 * (1.0f - t));
                uint32_t cb = static_cast<uint32_t>(192 + 50 * (1.0f - t));
                uint32_t ca = static_cast<uint32_t>(alpha * 255.0f);
                px[y * size + x] = (ca << 24) | (cr << 16) | (cg << 8) | cb;
            } else {
                px[y * size + x] = 0;
            }
        }
    }

    // Draw clean white stroke glyph lines (一 + 丨 + 丿)
    HDC memdc = CreateCompatibleDC(nullptr);
    HGDIOBJ old = SelectObject(memdc, color_bmp);
    SetBkMode(memdc, TRANSPARENT);
    SetTextColor(memdc, RGB(255, 255, 255));
    HFONT f = CreateFontW(-static_cast<int>(size * 0.62f), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
    HGDIOBJ old_f = SelectObject(memdc, f);
    RECT rc{ 0, 0, size, size };
    DrawTextW(memdc, L"\u7B46", 1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE); // 筆
    SelectObject(memdc, old_f);
    DeleteObject(f);
    SelectObject(memdc, old);
    DeleteDC(memdc);

    // Fix alpha channel for text pixels drawn by GDI
    for (int i = 0; i < size * size; ++i) {
        uint32_t c = px[i];
        uint32_t a = (c >> 24) & 0xFF;
        if (a == 0 && (c & 0x00FFFFFF) != 0) {
            px[i] = 0xFF000000 | (c & 0x00FFFFFF);
        }
    }

    HBITMAP mask_bmp = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color_bmp);
    DeleteObject(mask_bmp);
    return icon;
}

void AddTrayIcon(AppState& app) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = app.hwnd;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = app.icon_small ? app.icon_small : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"香港筆畫輸入法 (HKStroke Settings)");
    Shell_NotifyIconW(NIM_ADD, &nid);
}

void RemoveTrayIcon(AppState& app) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = app.hwnd;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

int S(const AppState& app, int dip) {
    return static_cast<int>(std::lround(dip * app.scale));
}

HWND AddCtrl(AppState& app, int tab_idx, const wchar_t* cls, const wchar_t* text,
             DWORD style, DWORD ex_style, int x, int y, int w, int h, int id,
             HFONT font = nullptr) {
    HWND ctrl = CreateWindowExW(
        ex_style, cls, text, WS_CHILD | style,
        S(app, x), S(app, y), S(app, w), S(app, h),
        app.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        app.hinst, nullptr);
    SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : app.font_normal), TRUE);
    if (tab_idx >= 0 && tab_idx < 3) {
        app.tab_ctrls[tab_idx].push_back(ctrl);
    }
    return ctrl;
}

void SetStatus(AppState& app, const std::wstring& msg) {
    if (app.lbl_status) {
        SetWindowTextW(app.lbl_status, msg.c_str());
    }
}

void RefreshPortableInfo(AppState& app) {
    const std::wstring dir = app.config.PortableDir();
    SetWindowTextW(app.edt_port_dir, dir.c_str());

    auto file_info = [](const std::wstring& path, const wchar_t* label) -> std::wstring {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
            return std::wstring(label) + L": 尚未建立";
        }
        ULARGE_INTEGER sz{};
        sz.LowPart = data.nFileSizeLow;
        sz.HighPart = data.nFileSizeHigh;
        wchar_t buf[128]{};
        swprintf(buf, 128, L"%s: 已就緒 (%llu bytes)", label, static_cast<unsigned long long>(sz.QuadPart));
        return buf;
    };

    std::wstring info = file_info(app.config.SettingsPath(), L"settings.json") + L"\r\n" +
                        file_info(app.config.UserDictPath(), L"user_dict.json");
    SetWindowTextW(app.lbl_port_info, info.c_str());
}

void RefreshPunctList(AppState& app) {
    if (!app.lv_punct) return;
    ListView_DeleteAllItems(app.lv_punct);
    const auto& rules = app.draft.keys.punctuation_rules;
    for (size_t i = 0; i < rules.size(); ++i) {
        const auto& r = rules[i];
        std::wstring key_s(1, static_cast<wchar_t>(r.ascii_key));
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = key_s.data();
        ListView_InsertItem(app.lv_punct, &item);

        std::wstring out_s = r.output;
        ListView_SetItemText(app.lv_punct, static_cast<int>(i), 1, out_s.data());

        std::wstring close_s = r.closing_output;
        ListView_SetItemText(app.lv_punct, static_cast<int>(i), 2, close_s.data());

        std::wstring pair_s = r.is_paired ? L"是" : L"否";
        ListView_SetItemText(app.lv_punct, static_cast<int>(i), 3, pair_s.data());
    }
}

void SyncUiFromDraft(AppState& app) {
    const AppSettings& s = app.draft;

    // Tab 0
    SendMessageW(app.cmb_layout, CB_SETCURSEL, s.layout == UiLayout::Vertical ? 1 : 0, 0);
    int theme_idx = (s.theme == UiTheme::System) ? 0 : (s.theme == UiTheme::Dark ? 1 : 2);
    SendMessageW(app.cmb_theme, CB_SETCURSEL, theme_idx, 0);

    int font_int = std::clamp(static_cast<int>(std::lround(s.font_size_pt)), 10, 36);
    SendMessageW(app.sld_font, TBM_SETPOS, TRUE, font_int);
    SetWindowTextW(app.lbl_font_val, (std::to_wstring(font_int) + L" pt").c_str());

    int opac_int = std::clamp<int>(s.opacity_percent, 50, 100);
    SendMessageW(app.sld_opacity, TBM_SETPOS, TRUE, opac_int);
    SetWindowTextW(app.lbl_opac_val, (std::to_wstring(opac_int) + L"%").c_str());

    SendMessageW(app.cmb_pagesize, CB_SETCURSEL, std::clamp(s.page_size, 5, 9) - 5, 0);
    SendMessageW(app.chk_acrylic, BM_SETCHECK, s.use_acrylic ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app.chk_predict, BM_SETCHECK, s.enable_prediction ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app.chk_learn, BM_SETCHECK, s.enable_user_learn ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app.chk_punct, BM_SETCHECK, s.full_width_punct ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app.chk_toast, BM_SETCHECK, s.show_mode_toast ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(app.cmb_defmode, CB_SETCURSEL, s.default_mode == InputMode::English ? 1 : 0, 0);

    // Tab 1: key labels
    auto set_key_btn = [&](int id, uint32_t vk) {
        HWND b = GetDlgItem(app.hwnd, id);
        if (b) SetWindowTextW(b, ui::FormatVkShortLabel(vk).c_str());
    };
    const KeyBindings& k = s.keys;
    set_key_btn(IDC_KEY_HENG, k.key_heng);
    set_key_btn(IDC_KEY_SHU,  k.key_shu);
    set_key_btn(IDC_KEY_PIE,  k.key_pie);
    set_key_btn(IDC_KEY_DIAN, k.key_dian);
    set_key_btn(IDC_KEY_ZHE,  k.key_zhe);
    set_key_btn(IDC_KEY_WILD, k.key_wildcard);

    for (int i = 0; i < 9; ++i) {
        uint32_t vk = (static_cast<size_t>(i) < k.selection_keys.size())
                          ? k.selection_keys[static_cast<size_t>(i)]
                          : static_cast<uint32_t>('1' + i);
        set_key_btn(IDC_SEL_BASE + i, vk);
    }

    set_key_btn(IDC_ACT_COMMIT,   k.key_commit_first);
    set_key_btn(IDC_ACT_RAW,      k.key_commit_raw);
    set_key_btn(IDC_ACT_BKSP,     k.key_backspace);
    set_key_btn(IDC_ACT_CANCEL,   k.key_cancel);
    set_key_btn(IDC_ACT_PREV,     k.key_prev_page);
    set_key_btn(IDC_ACT_NEXT,     k.key_next_page);
    set_key_btn(IDC_ACT_PREV_ALT, k.key_prev_page_alt);
    set_key_btn(IDC_ACT_NEXT_ALT, k.key_next_page_alt);

    SendMessageW(app.cmb_toggle, CB_SETCURSEL, static_cast<int>(k.toggle_key), 0);
    SetWindowTextW(app.edt_tapms, std::to_wstring(k.shift_tap_max_ms).c_str());

    RefreshPunctList(app);
    RefreshPortableInfo(app);
}

void PullDraftFromControls(AppState& app) {
    AppSettings& s = app.draft;
    int layout_sel = static_cast<int>(SendMessageW(app.cmb_layout, CB_GETCURSEL, 0, 0));
    s.layout = (layout_sel == 1) ? UiLayout::Vertical : UiLayout::Horizontal;

    int theme_sel = static_cast<int>(SendMessageW(app.cmb_theme, CB_GETCURSEL, 0, 0));
    s.theme = (theme_sel == 1) ? UiTheme::Dark : (theme_sel == 2 ? UiTheme::Light : UiTheme::System);

    s.font_size_pt = static_cast<float>(SendMessageW(app.sld_font, TBM_GETPOS, 0, 0));
    s.opacity_percent = static_cast<uint8_t>(std::clamp<int>(
        static_cast<int>(SendMessageW(app.sld_opacity, TBM_GETPOS, 0, 0)), 50, 100));

    int ps_sel = static_cast<int>(SendMessageW(app.cmb_pagesize, CB_GETCURSEL, 0, 0));
    s.page_size = std::clamp(ps_sel + 5, 5, 9);

    s.use_acrylic = (SendMessageW(app.chk_acrylic, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.enable_prediction = (SendMessageW(app.chk_predict, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.enable_user_learn = (SendMessageW(app.chk_learn, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.full_width_punct = (SendMessageW(app.chk_punct, BM_GETCHECK, 0, 0) == BST_CHECKED);
    s.show_mode_toast = (SendMessageW(app.chk_toast, BM_GETCHECK, 0, 0) == BST_CHECKED);

    int def_sel = static_cast<int>(SendMessageW(app.cmb_defmode, CB_GETCURSEL, 0, 0));
    s.default_mode = (def_sel == 1) ? InputMode::English : InputMode::Chinese;

    int tk_sel = static_cast<int>(SendMessageW(app.cmb_toggle, CB_GETCURSEL, 0, 0));
    if (tk_sel >= 0 && tk_sel <= 4) s.keys.toggle_key = static_cast<ToggleKey>(tk_sel);

    wchar_t ms_buf[32]{};
    GetWindowTextW(app.edt_tapms, ms_buf, 32);
    int ms = _wtoi(ms_buf);
    if (ms >= 100 && ms <= 2000) {
        s.keys.shift_tap_max_ms = static_cast<uint32_t>(ms);
    }
}

void SwitchTab(AppState& app, int tab_idx) {
    app.capturing_ctrl_id = 0;
    app.current_tab = std::clamp(tab_idx, 0, 2);
    TabCtrl_SetCurSel(app.tab, app.current_tab);
    SetWindowPos(app.tab, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    for (int t = 0; t < 3; ++t) {
        int cmd = (t == app.current_tab) ? SW_SHOW : SW_HIDE;
        for (HWND h : app.tab_ctrls[t]) {
            ShowWindow(h, cmd);
            if (cmd == SW_SHOW) {
                SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
    }
    if (app.current_tab == 2) {
        RefreshPortableInfo(app);
    }
}

bool PickFolderDialog(HWND owner, const wchar_t* title, std::wstring& out_path) {
    out_path.clear();
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) return false;

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (title) dlg->SetTitle(title);

    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR raw = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw) {
                out_path = raw;
                CoTaskMemFree(raw);
                ok = !out_path.empty();
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

void ApplyReboundKey(AppState& app, int ctrl_id, uint32_t vk) {
    KeyBindings& k = app.draft.keys;
    switch (ctrl_id) {
        case IDC_KEY_HENG: k.key_heng = vk; break;
        case IDC_KEY_SHU:  k.key_shu = vk; break;
        case IDC_KEY_PIE:  k.key_pie = vk; break;
        case IDC_KEY_DIAN: k.key_dian = vk; break;
        case IDC_KEY_ZHE:  k.key_zhe = vk; break;
        case IDC_KEY_WILD: k.key_wildcard = vk; break;
        case IDC_ACT_COMMIT:   k.key_commit_first = vk; break;
        case IDC_ACT_RAW:      k.key_commit_raw = vk; break;
        case IDC_ACT_BKSP:     k.key_backspace = vk; break;
        case IDC_ACT_CANCEL:   k.key_cancel = vk; break;
        case IDC_ACT_PREV:     k.key_prev_page = vk; break;
        case IDC_ACT_NEXT:     k.key_next_page = vk; break;
        case IDC_ACT_PREV_ALT: k.key_prev_page_alt = vk; break;
        case IDC_ACT_NEXT_ALT: k.key_next_page_alt = vk; break;
        default:
            if (ctrl_id >= IDC_SEL_BASE && ctrl_id < IDC_SEL_BASE + 9) {
                size_t idx = static_cast<size_t>(ctrl_id - IDC_SEL_BASE);
                if (k.selection_keys.size() <= idx) {
                    k.selection_keys.resize(idx + 1, static_cast<uint32_t>('1' + idx));
                }
                k.selection_keys[idx] = vk;
            }
            break;
    }
    app.capturing_ctrl_id = 0;
    SyncUiFromDraft(app);
    SetStatus(app, L"已更新按鍵：" + ui::FormatVkShortLabel(vk) + L"（按「儲存並套用」生效）");
}

void BuildControls(AppState& app) {
    // Tab header
    app.tab = CreateWindowExW(
        0, WC_TABCONTROLW, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TCS_TABS,
        S(app, 18), S(app, 14), S(app, 684), S(app, 514),
        app.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_TAB_MAIN)),
        app.hinst, nullptr);
    SendMessageW(app.tab, WM_SETFONT, reinterpret_cast<WPARAM>(app.font_normal), TRUE);

    auto add_tab = [&](int idx, const wchar_t* label) {
        TCITEMW ti{};
        ti.mask = TCIF_TEXT;
        ti.pszText = const_cast<wchar_t*>(label);
        TabCtrl_InsertItem(app.tab, idx, &ti);
    };
    add_tab(0, L"  外觀與一般  ");
    add_tab(1, L"  自訂按鍵  ");
    add_tab(2, L"  便攜與同步  ");

    // Bottom bar
    app.lbl_status = AddCtrl(app, -1, L"STATIC", L"準備就緒 — 修改後請按「儲存並套用」",
                             WS_VISIBLE | SS_LEFT | SS_CENTERIMAGE, 0,
                             20, 540, 410, 30, IDC_LBL_STATUS);
    app.btn_tray = AddCtrl(app, -1, L"BUTTON", L"縮至系統列",
                           WS_VISIBLE | BS_PUSHBUTTON, 0,
                           440, 538, 114, 34, IDC_BTN_TRAY);
    app.btn_save = AddCtrl(app, -1, L"BUTTON", L"儲存並套用",
                           WS_VISIBLE | BS_DEFPUSHBUTTON, 0,
                           564, 538, 136, 34, IDC_BTN_SAVE, app.font_bold);

    // -----------------------------------------------------------------------
    // Tab 0: Appearance & General
    // -----------------------------------------------------------------------
    AddCtrl(app, 0, L"STATIC", L"候選窗外觀與行為設定", SS_LEFT, 0, 44, 66, 400, 26, 0, app.font_title);
    AddCtrl(app, 0, L"STATIC", L"Windows 11 原生毛玻璃（Acrylic）圓角浮動視窗，零搶焦點設計。", SS_LEFT, 0, 44, 94, 560, 20, 0);

    AddCtrl(app, 0, L"STATIC", L"候選字排列：", SS_LEFT | SS_CENTERIMAGE, 0, 44, 132, 130, 26, 0);
    app.cmb_layout = AddCtrl(app, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 180, 132, 200, 120, IDC_CMB_LAYOUT);
    SendMessageW(app.cmb_layout, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"橫向排列 (Horizontal)"));
    SendMessageW(app.cmb_layout, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"直向排列 (Vertical)"));

    AddCtrl(app, 0, L"STATIC", L"色彩主題：", SS_LEFT | SS_CENTERIMAGE, 0, 44, 170, 130, 26, 0);
    app.cmb_theme = AddCtrl(app, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 180, 170, 200, 120, IDC_CMB_THEME);
    SendMessageW(app.cmb_theme, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"跟隨系統 (System)"));
    SendMessageW(app.cmb_theme, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"深色模式 (Dark)"));
    SendMessageW(app.cmb_theme, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"淺色模式 (Light)"));

    AddCtrl(app, 0, L"STATIC", L"字體大小：", SS_LEFT | SS_CENTERIMAGE, 0, 44, 210, 130, 26, 0);
    app.sld_font = AddCtrl(app, 0, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS, 0, 180, 208, 250, 30, IDC_SLD_FONT);
    SendMessageW(app.sld_font, TBM_SETRANGE, TRUE, MAKELONG(10, 36));
    SendMessageW(app.sld_font, TBM_SETTICFREQ, 2, 0);
    app.lbl_font_val = AddCtrl(app, 0, L"STATIC", L"16 pt", SS_LEFT | SS_CENTERIMAGE, 0, 440, 210, 70, 26, IDC_LBL_FONT_VAL, app.font_bold);

    AddCtrl(app, 0, L"STATIC", L"透明度：", SS_LEFT | SS_CENTERIMAGE, 0, 44, 248, 130, 26, 0);
    app.sld_opacity = AddCtrl(app, 0, TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS, 0, 180, 246, 250, 30, IDC_SLD_OPACITY);
    SendMessageW(app.sld_opacity, TBM_SETRANGE, TRUE, MAKELONG(50, 100));
    SendMessageW(app.sld_opacity, TBM_SETTICFREQ, 10, 0);
    app.lbl_opac_val = AddCtrl(app, 0, L"STATIC", L"88%", SS_LEFT | SS_CENTERIMAGE, 0, 440, 248, 70, 26, IDC_LBL_OPAC_VAL, app.font_bold);

    AddCtrl(app, 0, L"STATIC", L"每頁候選字數：", SS_LEFT | SS_CENTERIMAGE, 0, 44, 286, 130, 26, 0);
    app.cmb_pagesize = AddCtrl(app, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 180, 286, 90, 150, IDC_CMB_PAGESIZE);
    for (int i = 5; i <= 9; ++i) {
        std::wstring s = std::to_wstring(i) + L" 字";
        SendMessageW(app.cmb_pagesize, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s.c_str()));
    }

    AddCtrl(app, 0, L"STATIC", L"預設輸入模式：", SS_LEFT | SS_CENTERIMAGE, 0, 310, 286, 120, 26, 0);
    app.cmb_defmode = AddCtrl(app, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 434, 286, 160, 120, IDC_CMB_DEFMODE);
    SendMessageW(app.cmb_defmode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"中文 (香港筆畫)"));
    SendMessageW(app.cmb_defmode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"英文 (English)"));

    app.chk_acrylic = AddCtrl(app, 0, L"BUTTON", L"啟用 Windows 11 亞克力毛玻璃效果 (Acrylic)", BS_AUTOCHECKBOX, 0, 44, 330, 440, 24, IDC_CHK_ACRYLIC);
    app.chk_predict = AddCtrl(app, 0, L"BUTTON", L"啟用自動聯想字詞（iPhone 式即時預測）", BS_AUTOCHECKBOX, 0, 44, 360, 440, 24, IDC_CHK_PREDICT);
    app.chk_learn   = AddCtrl(app, 0, L"BUTTON", L"本地記憶常用字詞頻率（user_dict.json）", BS_AUTOCHECKBOX, 0, 44, 390, 440, 24, IDC_CHK_LEARN);
    app.chk_punct   = AddCtrl(app, 0, L"BUTTON", L"中文模式自動轉換全形標點符號", BS_AUTOCHECKBOX, 0, 44, 420, 440, 24, IDC_CHK_PUNCT);
    app.chk_toast   = AddCtrl(app, 0, L"BUTTON", L"切換中/英時顯示浮動提示膠囊 (中 / 英)", BS_AUTOCHECKBOX, 0, 44, 450, 440, 24, IDC_CHK_TOAST);

    // 1-Click Reset button
    AddCtrl(app, 0, L"BUTTON", L"一鍵重設預設設定", BS_PUSHBUTTON, 0, 496, 444, 174, 36, IDC_BTN_RESET, app.font_bold);

    // -----------------------------------------------------------------------
    // Tab 1: Custom Key Remapping
    // -----------------------------------------------------------------------
    AddCtrl(app, 1, L"STATIC", L"五筆畫與通配鍵（點擊按鈕後按新鍵重設，Esc 取消）", SS_LEFT, 0, 40, 62, 560, 22, 0, app.font_bold);

    const wchar_t* stroke_labels[6] = {
        L"橫 一", L"豎 丨", L"撇 丿", L"點 丶", L"折 フ", L"通配 ＊"
    };
    const int stroke_ids[6] = {
        IDC_KEY_HENG, IDC_KEY_SHU, IDC_KEY_PIE, IDC_KEY_DIAN, IDC_KEY_ZHE, IDC_KEY_WILD
    };
    for (int i = 0; i < 6; ++i) {
        int col = i % 3;
        int row = i / 3;
        int x = 40 + col * 208;
        int y = 90 + row * 36;
        AddCtrl(app, 1, L"STATIC", stroke_labels[i], SS_LEFT | SS_CENTERIMAGE, 0, x, y, 74, 28, 0);
        AddCtrl(app, 1, L"BUTTON", L"U", BS_PUSHBUTTON, 0, x + 78, y, 108, 28, stroke_ids[i], app.font_bold);
    }

    AddCtrl(app, 1, L"STATIC", L"選字按鍵（1–9）", SS_LEFT, 0, 40, 170, 220, 22, 0, app.font_bold);
    for (int i = 0; i < 9; ++i) {
        int x = 40 + i * 70;
        std::wstring idx_lbl = std::to_wstring(i + 1) + L":";
        AddCtrl(app, 1, L"STATIC", idx_lbl.c_str(), SS_RIGHT | SS_CENTERIMAGE, 0, x, 196, 18, 26, 0);
        AddCtrl(app, 1, L"BUTTON", std::to_wstring(i + 1).c_str(), BS_PUSHBUTTON, 0, x + 21, 195, 42, 28, IDC_SEL_BASE + i);
    }

    AddCtrl(app, 1, L"STATIC", L"功能鍵與語言切換", SS_LEFT, 0, 40, 234, 240, 22, 0, app.font_bold);
    struct ActDef { const wchar_t* label; int id; int col; int row; };
    const ActDef acts[8] = {
        { L"首選上屏", IDC_ACT_COMMIT,   0, 0 },
        { L"直接上屏", IDC_ACT_RAW,      1, 0 },
        { L"退格刪除", IDC_ACT_BKSP,     2, 0 },
        { L"取消輸入", IDC_ACT_CANCEL,   3, 0 },
        { L"上一頁",   IDC_ACT_PREV,     0, 1 },
        { L"下一頁",   IDC_ACT_NEXT,     1, 1 },
        { L"上頁備鍵", IDC_ACT_PREV_ALT, 2, 1 },
        { L"下頁備鍵", IDC_ACT_NEXT_ALT, 3, 1 },
    };
    for (const auto& a : acts) {
        int x = 40 + a.col * 160;
        int y = 260 + a.row * 33;
        AddCtrl(app, 1, L"STATIC", a.label, SS_LEFT | SS_CENTERIMAGE, 0, x, y, 64, 26, 0);
        AddCtrl(app, 1, L"BUTTON", L"-", BS_PUSHBUTTON, 0, x + 66, y, 80, 26, a.id);
    }

    AddCtrl(app, 1, L"STATIC", L"中/英切換鍵：", SS_LEFT | SS_CENTERIMAGE, 0, 40, 332, 98, 26, 0);
    app.cmb_toggle = AddCtrl(app, 1, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 0, 140, 332, 210, 150, IDC_CMB_TOGGLE);
    SendMessageW(app.cmb_toggle, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"任一 Shift 短按 (預設)"));
    SendMessageW(app.cmb_toggle, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"左 Shift 短按"));
    SendMessageW(app.cmb_toggle, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"右 Shift 短按"));
    SendMessageW(app.cmb_toggle, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Ctrl + Space"));
    SendMessageW(app.cmb_toggle, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"CapsLock"));

    AddCtrl(app, 1, L"STATIC", L"Shift 短按上限 (ms)：", SS_LEFT | SS_CENTERIMAGE, 0, 376, 332, 140, 26, 0);
    app.edt_tapms = AddCtrl(app, 1, L"EDIT", L"400", WS_BORDER | ES_NUMBER | ES_CENTER, 0, 520, 332, 70, 26, IDC_EDT_TAPMS);

    // Punctuation Editor
    AddCtrl(app, 1, L"STATIC", L"標點符號對照表", SS_LEFT, 0, 40, 366, 200, 20, 0, app.font_bold);
    app.lv_punct = AddCtrl(app, 1, WC_LISTVIEWW, L"",
                           WS_BORDER | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                           0, 40, 388, 410, 126, IDC_LV_PUNCT);
    ListView_SetExtendedListViewStyle(app.lv_punct, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    auto add_col = [&](int idx, const wchar_t* title, int w) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = const_cast<wchar_t*>(title);
        col.cx = S(app, w);
        ListView_InsertColumn(app.lv_punct, idx, &col);
    };
    add_col(0, L"鍵", 58);
    add_col(1, L"輸出", 118);
    add_col(2, L"配對結尾", 118);
    add_col(3, L"配對", 92);

    AddCtrl(app, 1, L"STATIC", L"鍵:", SS_LEFT | SS_CENTERIMAGE, 0, 464, 388, 24, 24, 0);
    app.edt_p_ascii = AddCtrl(app, 1, L"EDIT", L"", WS_BORDER | ES_CENTER, 0, 492, 388, 36, 24, IDC_EDT_P_ASCII);
    SendMessageW(app.edt_p_ascii, EM_SETLIMITTEXT, 1, 0);

    app.chk_p_paired = AddCtrl(app, 1, L"BUTTON", L"交替配對", BS_AUTOCHECKBOX, 0, 540, 388, 110, 24, IDC_CHK_P_PAIRED);

    AddCtrl(app, 1, L"STATIC", L"開頭:", SS_LEFT | SS_CENTERIMAGE, 0, 464, 419, 42, 24, 0);
    app.edt_p_out = AddCtrl(app, 1, L"EDIT", L"", WS_BORDER, 0, 510, 419, 52, 24, IDC_EDT_P_OUT);
    AddCtrl(app, 1, L"STATIC", L"結尾:", SS_LEFT | SS_CENTERIMAGE, 0, 570, 419, 42, 24, 0);
    app.edt_p_close = AddCtrl(app, 1, L"EDIT", L"", WS_BORDER, 0, 616, 419, 52, 24, IDC_EDT_P_CLOSE);

    AddCtrl(app, 1, L"BUTTON", L"新增/更新", BS_PUSHBUTTON, 0, 464, 453, 98, 28, IDC_BTN_P_SAVE);
    AddCtrl(app, 1, L"BUTTON", L"刪除選取", BS_PUSHBUTTON, 0, 570, 453, 98, 28, IDC_BTN_P_DEL);
    AddCtrl(app, 1, L"BUTTON", L"還原預設標點", BS_PUSHBUTTON, 0, 464, 486, 204, 28, IDC_BTN_P_DEFAULT);

    // -----------------------------------------------------------------------
    // Tab 2: Portable USB / Google Drive
    // -----------------------------------------------------------------------
    AddCtrl(app, 2, L"STATIC", L"便攜資料與雲端同步（USB / Google Drive / OneDrive）", SS_LEFT, 0, 44, 68, 560, 26, 0, app.font_title);
    AddCtrl(app, 2, L"STATIC", L"所有設定 (settings.json) 與個人學習詞庫 (user_dict.json) 均存放於單一資料夾內，方便備份與跨電腦同步。", SS_LEFT, 0, 44, 98, 600, 36, 0);

    AddCtrl(app, 2, L"STATIC", L"目前作用中的資料夾：", SS_LEFT, 0, 44, 148, 240, 22, 0, app.font_bold);
    app.edt_port_dir = AddCtrl(app, 2, L"EDIT", L"", WS_BORDER | ES_READONLY | ES_AUTOHSCROLL, 0, 44, 174, 520, 28, IDC_EDT_PORT_DIR);
    AddCtrl(app, 2, L"BUTTON", L"開啟資料夾", BS_PUSHBUTTON, 0, 574, 173, 102, 30, IDC_BTN_OPEN_PORT);

    app.lbl_port_info = AddCtrl(app, 2, L"STATIC", L"", SS_LEFT, 0, 44, 212, 600, 46, IDC_LBL_PORT_INFO);

    AddCtrl(app, 2, L"STATIC", L"備份與轉移", SS_LEFT, 0, 44, 276, 200, 22, 0, app.font_bold);
    AddCtrl(app, 2, L"BUTTON", L"匯出設定與詞庫到資料夾…", BS_PUSHBUTTON, 0, 44, 304, 260, 38, IDC_BTN_EXPORT);
    AddCtrl(app, 2, L"BUTTON", L"從資料夾匯入設定與詞庫…", BS_PUSHBUTTON, 0, 320, 304, 260, 38, IDC_BTN_IMPORT);

    AddCtrl(app, 2, L"STATIC", L"即時同步資料夾（寫入 portable_path.txt 重新導向）", SS_LEFT, 0, 44, 368, 480, 22, 0, app.font_bold);
    AddCtrl(app, 2, L"BUTTON", L"指定同步資料夾 (Google Drive / USB)…", BS_PUSHBUTTON, 0, 44, 396, 330, 38, IDC_BTN_SET_PORT);
    AddCtrl(app, 2, L"BUTTON", L"還原預設本機資料夾", BS_PUSHBUTTON, 0, 390, 396, 190, 38, IDC_BTN_RESET_PORT);

    AddCtrl(app, 2, L"STATIC", L"提示：若將同步資料夾指向 Google Drive 或 OneDrive，兩部電腦的個人詞頻與自訂按鍵可自動保持一致。", SS_LEFT, 0, 44, 452, 610, 36, 0);

    SwitchTab(app, 0);
}

bool CaptureWindowToPng(HWND hwnd, const std::wstring& output_png_path) {
    RECT rc{};
    GetWindowRect(hwnd, &rc);
    int w = std::max<int>(1, rc.right - rc.left);
    int h = std::max<int>(1, rc.bottom - rc.top);

    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP hbmp = CreateCompatibleBitmap(screen_dc, w, h);
    HGDIOBJ old = SelectObject(mem_dc, hbmp);

    // PW_RENDERFULLCONTENT = 2 ensures DWM/modern controls render cleanly.
    BOOL printed = PrintWindow(hwnd, mem_dc, 2);
    if (!printed) {
        BitBlt(mem_dc, 0, 0, w, h, screen_dc, rc.left, rc.top, SRCCOPY);
    }

    IWICImagingFactory* wic = nullptr;
    IWICBitmap* wic_bmp = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    bool ok = false;

    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr)) hr = wic->CreateBitmapFromHBITMAP(hbmp, nullptr, WICBitmapIgnoreAlpha, &wic_bmp);
    if (SUCCEEDED(hr)) hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(output_png_path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    if (SUCCEEDED(hr)) hr = enc->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h));
    if (SUCCEEDED(hr)) {
        WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
        hr = frame->SetPixelFormat(&pf);
    }
    if (SUCCEEDED(hr)) hr = frame->WriteSource(wic_bmp, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = enc->Commit();
    ok = SUCCEEDED(hr);

    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    if (wic_bmp) wic_bmp->Release();
    if (wic) wic->Release();

    SelectObject(mem_dc, old);
    DeleteObject(hbmp);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);
    return ok;
}

void HandleCommand(AppState& app, WPARAM wparam, LPARAM /*lparam*/) {
    int id = LOWORD(wparam);
    int code = HIWORD(wparam);

    if (id == IDC_BTN_SAVE && code == BN_CLICKED) {
        PullDraftFromControls(app);
        app.config.Settings() = app.draft;
        if (app.config.Save()) {
            ConfigManager::SignalReloadEvent();
            RefreshPortableInfo(app);
            SetStatus(app, L"已儲存並通知所有應用程式即時更新！");
        } else {
            SetStatus(app, L"儲存失敗，請檢查資料夾寫入權限。");
        }
        return;
    }

    if (id == IDC_BTN_TRAY && code == BN_CLICKED) {
        ShowWindow(app.hwnd, SW_HIDE);
        return;
    }

    if (id == IDC_BTN_RESET && code == BN_CLICKED) {
        int ans = MessageBoxW(app.hwnd,
                              L"確定要將所有外觀、按鍵與標點設定重設為原廠預設值嗎？\n（不會刪除您的個人學習詞庫 user_dict.json）",
                              L"重設預設設定", MB_YESNO | MB_ICONQUESTION);
        if (ans == IDYES) {
            if (app.config.ResetToDefaults(true)) {
                app.draft = app.config.Settings();
                SyncUiFromDraft(app);
                SetStatus(app, L"已一鍵重設為預設設定並即時套用！");
            } else {
                SetStatus(app, L"重設失敗，請檢查寫入權限。");
            }
        }
        return;
    }

    // Key rebind buttons
    bool is_key_btn =
        (id >= IDC_KEY_HENG && id <= IDC_KEY_WILD) ||
        (id >= IDC_SEL_BASE && id < IDC_SEL_BASE + 9) ||
        (id >= IDC_ACT_COMMIT && id <= IDC_ACT_NEXT_ALT);
    if (is_key_btn && code == BN_CLICKED) {
        if (app.capturing_ctrl_id != 0) {
            SyncUiFromDraft(app);
        }
        app.capturing_ctrl_id = id;
        HWND b = GetDlgItem(app.hwnd, id);
        if (b) SetWindowTextW(b, L"按鍵中…");
        SetStatus(app, L"請按下要指定的新按鍵（按 Esc 取消）…");
        SetFocus(app.hwnd);
        return;
    }

    // Punctuation editor buttons
    if (id == IDC_BTN_P_SAVE && code == BN_CLICKED) {
        wchar_t ak[8]{}, out_buf[32]{}, close_buf[32]{};
        GetWindowTextW(app.edt_p_ascii, ak, 8);
        GetWindowTextW(app.edt_p_out, out_buf, 32);
        GetWindowTextW(app.edt_p_close, close_buf, 32);
        bool paired = (SendMessageW(app.chk_p_paired, BM_GETCHECK, 0, 0) == BST_CHECKED);
        if (ak[0] == 0 || ak[0] > 127 || out_buf[0] == 0) {
            SetStatus(app, L"請輸入單一英文標點鍵及中文輸出符號。");
            return;
        }
        char ch = static_cast<char>(ak[0]);
        auto& rules = app.draft.keys.punctuation_rules;
        bool updated = false;
        for (auto& r : rules) {
            if (r.ascii_key == ch) {
                r.output = out_buf;
                r.closing_output = paired ? close_buf : L"";
                r.is_paired = paired;
                updated = true;
                break;
            }
        }
        if (!updated) {
            rules.push_back({ ch, out_buf, paired ? close_buf : L"", paired });
        }
        RefreshPunctList(app);
        SetStatus(app, updated ? L"已更新標點規則（按「儲存並套用」生效）" : L"已新增標點規則（按「儲存並套用」生效）");
        return;
    }

    if (id == IDC_BTN_P_DEL && code == BN_CLICKED) {
        int sel = ListView_GetNextItem(app.lv_punct, -1, LVNI_SELECTED);
        if (sel >= 0 && static_cast<size_t>(sel) < app.draft.keys.punctuation_rules.size()) {
            app.draft.keys.punctuation_rules.erase(app.draft.keys.punctuation_rules.begin() + sel);
            RefreshPunctList(app);
            SetStatus(app, L"已刪除標點規則（按「儲存並套用」生效）");
        }
        return;
    }

    if (id == IDC_BTN_P_DEFAULT && code == BN_CLICKED) {
        app.draft.keys.punctuation_rules = DefaultHkPunctuationRules();
        RefreshPunctList(app);
        SetStatus(app, L"已還原預設香港標點符號表（按「儲存並套用」生效）");
        return;
    }

    // Portable & Sync buttons
    if (id == IDC_BTN_EXPORT && code == BN_CLICKED) {
        std::wstring dest;
        if (PickFolderDialog(app.hwnd, L"選擇匯出資料夾（例如 USB 或 Google Drive）", dest)) {
            PullDraftFromControls(app);
            app.config.Settings() = app.draft;
            app.config.Save();
            if (app.config.ExportPortableBundle(dest)) {
                SetStatus(app, L"已匯出設定與詞庫至：" + dest);
            } else {
                SetStatus(app, L"匯出失敗，請檢查目標資料夾權限。");
            }
        }
        return;
    }

    if (id == IDC_BTN_IMPORT && code == BN_CLICKED) {
        std::wstring src;
        if (PickFolderDialog(app.hwnd, L"選擇包含 settings.json 的匯入資料夾", src)) {
            if (app.config.ImportPortableBundle(src, true)) {
                app.draft = app.config.Settings();
                SyncUiFromDraft(app);
                SetStatus(app, L"已匯入設定與詞庫並即時套用！");
            } else {
                SetStatus(app, L"匯入失敗：找不到有效的 settings.json。");
            }
        }
        return;
    }

    if (id == IDC_BTN_SET_PORT && code == BN_CLICKED) {
        std::wstring target;
        if (PickFolderDialog(app.hwnd, L"選擇同步資料夾 (Google Drive / OneDrive / USB)", target)) {
            if (ConfigManager::WritePortableRedirect(app.module_dir, target)) {
                app.config.ExportPortableBundle(target);
                app.config.SetPortableDir(target);
                app.config.Load();
                app.draft = app.config.Settings();
                SyncUiFromDraft(app);
                ConfigManager::SignalReloadEvent();
                SetStatus(app, L"已切換便攜資料夾至：" + target);
            } else {
                SetStatus(app, L"無法寫入 portable_path.txt，請檢查權限。");
            }
        }
        return;
    }

    if (id == IDC_BTN_RESET_PORT && code == BN_CLICKED) {
        if (ConfigManager::WritePortableRedirect(app.module_dir, L"")) {
            app.config.SetPortableDir(ConfigManager::ResolvePortableDir(app.module_dir));
            app.config.Load();
            app.draft = app.config.Settings();
            SyncUiFromDraft(app);
            ConfigManager::SignalReloadEvent();
            SetStatus(app, L"已還原預設本機資料夾。");
        } else {
            SetStatus(app, L"無法移除 portable_path.txt。");
        }
        return;
    }

    if (id == IDC_BTN_OPEN_PORT && code == BN_CLICKED) {
        ShellExecuteW(app.hwnd, L"open", app.config.PortableDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }

    // Tray menu commands
    if (id == IDM_TRAY_OPEN) {
        ShowWindow(app.hwnd, SW_SHOW);
        SetForegroundWindow(app.hwnd);
    } else if (id == IDM_TRAY_RESET) {
        if (app.config.ResetToDefaults(true)) {
            app.draft = app.config.Settings();
            SyncUiFromDraft(app);
            SetStatus(app, L"已重設預設設定！");
        }
    } else if (id == IDM_TRAY_EXIT) {
        app.exiting = true;
        DestroyWindow(app.hwnd);
    }
}

void ShowTrayMenu(AppState& app) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN,  L"開啟設定 (Settings)");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_RESET, L"一鍵重設預設設定");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT,  L"結束");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(app.hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, app.hwnd, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    AppState* app = g_app;
    if (!app) return DefWindowProcW(hwnd, msg, wparam, lparam);

    switch (msg) {
        case WM_COMMAND:
            HandleCommand(*app, wparam, lparam);
            return 0;

        case WM_HSCROLL: {
            HWND src = reinterpret_cast<HWND>(lparam);
            if (src == app->sld_font) {
                int v = static_cast<int>(SendMessageW(app->sld_font, TBM_GETPOS, 0, 0));
                SetWindowTextW(app->lbl_font_val, (std::to_wstring(v) + L" pt").c_str());
            } else if (src == app->sld_opacity) {
                int v = static_cast<int>(SendMessageW(app->sld_opacity, TBM_GETPOS, 0, 0));
                SetWindowTextW(app->lbl_opac_val, (std::to_wstring(v) + L"%").c_str());
            }
            return 0;
        }

        case WM_NOTIFY: {
            NMHDR* nm = reinterpret_cast<NMHDR*>(lparam);
            if (nm && nm->idFrom == IDC_TAB_MAIN && nm->code == TCN_SELCHANGE) {
                SwitchTab(*app, TabCtrl_GetCurSel(app->tab));
            } else if (nm && nm->idFrom == IDC_LV_PUNCT && nm->code == LVN_ITEMCHANGED) {
                auto* lvn = reinterpret_cast<NMLISTVIEW*>(lparam);
                if ((lvn->uNewState & LVIS_SELECTED) && lvn->iItem >= 0 &&
                    static_cast<size_t>(lvn->iItem) < app->draft.keys.punctuation_rules.size()) {
                    const auto& r = app->draft.keys.punctuation_rules[static_cast<size_t>(lvn->iItem)];
                    wchar_t ak[2] = { static_cast<wchar_t>(r.ascii_key), 0 };
                    SetWindowTextW(app->edt_p_ascii, ak);
                    SetWindowTextW(app->edt_p_out, r.output.c_str());
                    SetWindowTextW(app->edt_p_close, r.closing_output.c_str());
                    SendMessageW(app->chk_p_paired, BM_SETCHECK, r.is_paired ? BST_CHECKED : BST_UNCHECKED, 0);
                }
            }
            return 0;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (app->capturing_ctrl_id != 0) {
                uint32_t vk = static_cast<uint32_t>(wparam);
                if (vk == VK_ESCAPE) {
                    app->capturing_ctrl_id = 0;
                    SyncUiFromDraft(*app);
                    SetStatus(*app, L"已取消按鍵重設。");
                } else {
                    ApplyReboundKey(*app, app->capturing_ctrl_id, vk);
                }
                return 0;
            }
            break;

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC hdc = reinterpret_cast<HDC>(wparam);
            HWND ctrl = reinterpret_cast<HWND>(lparam);
            if (ctrl == app->lbl_status || ctrl == app->btn_save || ctrl == app->btn_tray) {
                SetBkMode(hdc, TRANSPARENT);
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
            }
            SetBkMode(hdc, TRANSPARENT);
            SetBkColor(hdc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(app->bg_brush ? app->bg_brush : GetStockObject(WHITE_BRUSH));
        }

        case WM_TRAYICON:
            if (LOWORD(lparam) == WM_LBUTTONUP || LOWORD(lparam) == WM_LBUTTONDBLCLK) {
                ShowWindow(hwnd, SW_SHOW);
                SetForegroundWindow(hwnd);
            } else if (LOWORD(lparam) == WM_RBUTTONUP || LOWORD(lparam) == WM_CONTEXTMENU) {
                ShowTrayMenu(*app);
            }
            return 0;

        case WM_CLOSE:
            if (!app->exiting) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            RemoveTrayIcon(*app);
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hinstance, HINSTANCE, PWSTR cmd_line, int) {
    // Parse optional CLI flags (--minimized / --tray / --screenshot <path> --tab <n>)
    bool start_minimized = false;
    bool screenshot_mode = false;
    std::wstring screenshot_path;
    int screenshot_tab = 0;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmd_line ? cmd_line : L"", &argc);
    if (argv) {
        for (int i = 0; i < argc; ++i) {
            std::wstring a = argv[i];
            if (a == L"--minimized" || a == L"--tray") {
                start_minimized = true;
            } else if (a == L"--screenshot" && i + 1 < argc) {
                screenshot_mode = true;
                screenshot_path = argv[++i];
            } else if (a == L"--tab" && i + 1 < argc) {
                screenshot_tab = std::clamp(_wtoi(argv[++i]), 0, 2);
            }
        }
        LocalFree(argv);
    }

    HANDLE mutex = nullptr;
    if (!screenshot_mode) {
        mutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
        if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(kSettingsWndClass, nullptr);
            if (existing) {
                ShowWindow(existing, SW_SHOW);
                SetForegroundWindow(existing);
            }
            CloseHandle(mutex);
            return 0;
        }
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);

    AppState app;
    g_app = &app;
    app.hinst = hinstance;
    app.module_dir = GetExeDirectory();
    app.config.SetPortableDir(ConfigManager::ResolvePortableDir(app.module_dir));
    app.config.Load();
    app.draft = app.config.Settings();
    app.is_dark = ui::ResolveIsDark(app.draft.theme);
    app.scale = ui::QueryWindowScale(nullptr);

    app.font_normal = CreateFontW(-S(app, 14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
    app.font_bold   = CreateFontW(-S(app, 14), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
    app.font_title  = CreateFontW(-S(app, 18), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");

    app.icon_large = CreateAppIcon(32);
    app.icon_small = CreateAppIcon(16);
    app.bg_brush   = CreateSolidBrush(RGB(249, 249, 249));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hinstance;
    wc.hIcon = app.icon_large;
    wc.hIconSm = app.icon_small;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = kSettingsWndClass;
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT wr{ 0, 0, S(app, 720), S(app, 588) };
    AdjustWindowRect(&wr, style, FALSE);

    int win_w = wr.right - wr.left;
    int win_h = wr.bottom - wr.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - win_w) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - win_h) / 2;

    app.hwnd = CreateWindowExW(
        0, kSettingsWndClass, L"香港筆畫輸入法 — 設定 (HKStrokeIME)",
        style, sx, sy, win_w, win_h,
        nullptr, nullptr, hinstance, nullptr);

    if (app.hwnd) {
        BOOL dark_title = ui::IsSystemDarkMode() ? TRUE : FALSE;
        DwmSetWindowAttribute(app.hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_title, sizeof(dark_title));
        int corner = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(app.hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

        BuildControls(app);
        SyncUiFromDraft(app);

        if (screenshot_mode) {
            SwitchTab(app, screenshot_tab);
            ShowWindow(app.hwnd, SW_SHOWNOACTIVATE);
            RedrawWindow(app.hwnd, nullptr, nullptr,
                         RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN);
            MSG m{};
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            Sleep(180);
            RedrawWindow(app.hwnd, nullptr, nullptr,
                         RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
            bool ok = CaptureWindowToPng(app.hwnd, screenshot_path);
            app.exiting = true;
            DestroyWindow(app.hwnd);
            if (app.font_normal) DeleteObject(app.font_normal);
            if (app.font_bold) DeleteObject(app.font_bold);
            if (app.font_title) DeleteObject(app.font_title);
            if (app.icon_large) DestroyIcon(app.icon_large);
            if (app.icon_small) DestroyIcon(app.icon_small);
            CoUninitialize();
            return ok ? 0 : 1;
        }

        AddTrayIcon(app);
        if (!start_minimized) {
            ShowWindow(app.hwnd, SW_SHOW);
            UpdateWindow(app.hwnd);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0)) {
            if (!IsDialogMessageW(app.hwnd, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }

    if (app.font_normal) DeleteObject(app.font_normal);
    if (app.font_bold) DeleteObject(app.font_bold);
    if (app.font_title) DeleteObject(app.font_title);
    if (app.icon_large) DestroyIcon(app.icon_large);
    if (app.icon_small) DestroyIcon(app.icon_small);
    if (app.bg_brush) DeleteObject(app.bg_brush);
    if (mutex) CloseHandle(mutex);
    CoUninitialize();
    return 0;
}
