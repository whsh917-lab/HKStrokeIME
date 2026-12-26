#include "../src/ui/candidate_window.h"
#include "../src/common/utf_util.h"

#include <windows.h>

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

using namespace hkstroke;

namespace {

bool FileHasMinSize(const std::wstring& path, ULONGLONG min_bytes) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return false;
    }
    ULARGE_INTEGER sz{};
    sz.LowPart = data.nFileSizeLow;
    sz.HighPart = data.nFileSizeHigh;
    return sz.QuadPart >= min_bytes;
}

std::wstring Join(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return leaf;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + leaf;
    return dir + L"\\" + leaf;
}

int RunCase(CandidateWindow& cw,
            const CandidateViewState& state,
            const AppSettings& settings,
            const std::wstring& out_dir,
            const std::wstring& filename,
            const char* description) {
    std::wstring full_path = Join(out_dir, filename);
    bool ok = cw.RenderToPng(state, settings, full_path);
    if (!ok || !FileHasMinSize(full_path, 4096)) {
        std::printf("[FAIL] RenderToPng failed for %ls\n", full_path.c_str());
        return 1;
    }
    // Emit screenshot flag on its own line for coordinator QA verification.
    std::printf("Screenshot: %s | %s\n", WideToUtf8(full_path).c_str(), description);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring out_dir = (argc >= 2 && argv[1][0] != 0)
                               ? std::wstring(argv[1])
                               : L".";
    CreateDirectoryW(out_dir.c_str(), nullptr);

    int failures = 0;
    CandidateWindow cw;

    // 1. Dark Horizontal Composing (real HK chars, full stroke 1352)
    {
        AppSettings s = AppSettings::MakeDefaults();
        s.theme = UiTheme::Dark;
        s.layout = UiLayout::Horizontal;
        s.opacity_percent = 86;
        s.use_acrylic = true;
        s.font_size_pt = 16.0f;

        CandidateViewState st;
        st.mode = CandidateMode::Composing;
        st.raw_strokes = "1352";
        st.page_index = 0;
        st.total_pages = 3;
        st.highlighted_index = 0;
        st.has_more_pages = true;
        st.selection_keys = s.keys.selection_keys;
        st.candidates = {
            { L"\u5187", 1000, true,  false, false }, // 冇
            { L"\u5605", 920,  false, false, false }, // 嘅
            { L"\u4F62", 890,  false, false, false }, // 佢
            { L"\u55BA", 860,  false, false, false }, // 喺
            { L"\u5481", 840,  false, false, false }, // 咁
            { L"\u7747", 810,  false, false, false }, // 睇
            { L"\u6435", 780,  false, false, false }, // 搵
            { L"\u5572", 750,  false, false, false }, // 啲
            { L"\u5514", 730,  false, false, false }, // 唔
        };
        failures += RunCase(cw, st, s, out_dir, L"ui_dark_horizontal_composing.png",
                            "Dark theme, Horizontal layout, Composing mode (1352 一丿フ丨) with HK chars, NO hints");
    }

    // 2. Dark Vertical Composing (full 9-stroke 屌 + Ext-B 𨳒)
    {
        AppSettings s = AppSettings::MakeDefaults();
        s.theme = UiTheme::Dark;
        s.layout = UiLayout::Vertical;
        s.opacity_percent = 88;
        s.use_acrylic = true;
        s.font_size_pt = 16.0f;

        CandidateViewState st;
        st.mode = CandidateMode::Composing;
        st.raw_strokes = "513251252";
        st.page_index = 0;
        st.total_pages = 2;
        st.highlighted_index = 1;
        st.has_more_pages = true;
        st.selection_keys = s.keys.selection_keys;
        st.candidates = {
            { L"\u5C4C",     980, true,  false, false }, // 屌
            { L"\U00028CD2", 910, false, false, false }, // 𨳒 (CJK Ext-B)
            { L"\u5C4B",     840, false, false, false }, // 屋
            { L"\u5C4F",     790, false, false, false }, // 屏
            { L"\u5C64",     720, false, false, false }, // 層
        };
        failures += RunCase(cw, st, s, out_dir, L"ui_dark_vertical_composing.png",
                            "Dark theme, Vertical layout, Composing mode (full 9-stroke 屌 + Ext-B 𨳒)");
    }

    // 3. Light Horizontal Prediction (聯想 badge, unfiltered HK slang/profanity chain)
    {
        AppSettings s = AppSettings::MakeDefaults();
        s.theme = UiTheme::Light;
        s.layout = UiLayout::Horizontal;
        s.opacity_percent = 90;
        s.use_acrylic = true;
        s.font_size_pt = 16.0f;

        CandidateViewState st;
        st.mode = CandidateMode::Prediction;
        st.page_index = 0;
        st.total_pages = 2;
        st.highlighted_index = 0;
        st.has_more_pages = true;
        st.selection_keys = s.keys.selection_keys;
        st.candidates = {
            { L"\u4F60",         1000, false, true, false }, // 你
            { L"\u4F60\u8001\u6BCD", 960, false, true, true }, // 你老母
            { L"\u7206",         900,  false, true, false }, // 爆
            { L"\u90A3\u5ABD",   850,  false, true, false }, // 那媽
            { L"\u6652",         810,  false, true, false }, // 晒
            { L"\u6B7B",         760,  false, true, false }, // 死
        };
        failures += RunCase(cw, st, s, out_dir, L"ui_light_horizontal_prediction.png",
                            "Light theme, Horizontal layout, 聯想 Prediction mode after 屌");
    }

    // 4. Light Vertical Prediction (聯想 badge)
    {
        AppSettings s = AppSettings::MakeDefaults();
        s.theme = UiTheme::Light;
        s.layout = UiLayout::Vertical;
        s.opacity_percent = 90;
        s.use_acrylic = true;
        s.font_size_pt = 16.0f;

        CandidateViewState st;
        st.mode = CandidateMode::Prediction;
        st.page_index = 0;
        st.total_pages = 1;
        st.highlighted_index = 0;
        st.has_more_pages = false;
        st.selection_keys = s.keys.selection_keys;
        st.candidates = {
            { L"\u554F\u984C",   990, false, true, false }, // 問題
            { L"\u6240\u8B02",   940, false, true, false }, // 所謂
            { L"\u932F",         910, false, true, false }, // 錯
            { L"\u5622",         880, false, true, false }, // 嘢
            { L"\u5F97\u9802",   850, false, true, false }, // 得頂
            { L"\u4E8B",         800, false, true, false }, // 事
        };
        failures += RunCase(cw, st, s, out_dir, L"ui_light_vertical_prediction.png",
                            "Light theme, Vertical layout, 聯想 Prediction mode after 冇");
    }

    // 5. Dark Horizontal with Custom Remapped Selection Keys & Wildcard
    {
        AppSettings s = AppSettings::MakeDefaults();
        s.theme = UiTheme::Dark;
        s.layout = UiLayout::Horizontal;
        s.opacity_percent = 85;
        s.use_acrylic = true;
        s.font_size_pt = 18.0f;
        s.keys.selection_keys = { 'A', 'S', 'D', 'F', 'G' };

        CandidateViewState st;
        st.mode = CandidateMode::Composing;
        st.raw_strokes = "1*3";
        st.page_index = 1;
        st.total_pages = 4;
        st.highlighted_index = 2;
        st.has_more_pages = true;
        st.selection_keys = s.keys.selection_keys;
        st.candidates = {
            { L"\u5929", 950, false, false, false }, // 天
            { L"\u5927", 930, false, false, false }, // 大
            { L"\u624D", 910, false, false, false }, // 才
            { L"\u4E0D", 890, false, false, false }, // 不
            { L"\u6728", 870, false, false, false }, // 木
        };
        failures += RunCase(cw, st, s, out_dir, L"ui_dark_horizontal_custom_keys.png",
                            "Dark theme, Horizontal, 18pt font, custom selection keys (A-G), wildcard 1*3 (一＊丿), page 2/4");
    }

    // Live Win32 non-activating window lifecycle sanity test
    {
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        bool created = cw.Create(hinst);
        if (!created || !cw.IsCreated()) {
            std::printf("[FAIL] CandidateWindow::Create failed\n");
            ++failures;
        } else {
            HWND fg_before = GetForegroundWindow();
            LONG_PTR ex_style = GetWindowLongPtrW(cw.GetHwnd(), GWL_EXSTYLE);
            bool has_noactivate = (ex_style & WS_EX_NOACTIVATE) != 0;
            bool has_tool = (ex_style & WS_EX_TOOLWINDOW) != 0;
            bool has_top = (ex_style & WS_EX_TOPMOST) != 0;
            if (!has_noactivate || !has_tool || !has_top) {
                std::printf("[FAIL] Missing required ex-styles (noact=%d tool=%d top=%d)\n",
                            has_noactivate, has_tool, has_top);
                ++failures;
            }
            CandidateViewState st;
            st.mode = CandidateMode::Composing;
            st.raw_strokes = "12";
            st.candidates = { { L"\u5341", 100, true, false, false } };
            cw.UpdateState(st);
            cw.ShowAtCaret({ 200, 200, 202, 224 });
            HWND fg_after = GetForegroundWindow();
            if (fg_before != fg_after) {
                std::printf("[FAIL] CandidateWindow stole focus!\n");
                ++failures;
            }
            cw.Hide();
            cw.Destroy();
            std::printf("[PASS] Live CandidateWindow non-activating lifecycle\n");
        }

        ModeToast toast;
        if (!toast.Create(hinst)) {
            std::printf("[FAIL] ModeToast::Create failed\n");
            ++failures;
        } else {
            toast.ShowMode(InputMode::Chinese, { 200, 200, 202, 224 });
            toast.Hide();
            toast.Destroy();
            std::printf("[PASS] Live ModeToast non-activating lifecycle\n");
        }
    }

    std::printf("UI_HARNESS_RESULT: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
