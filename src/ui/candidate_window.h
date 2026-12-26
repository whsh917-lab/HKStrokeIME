#pragma once

#include "../common/types.h"
#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace hkstroke {

struct CandidateViewState {
    CandidateMode          mode = CandidateMode::Hidden;
    StrokeCode             raw_strokes;        // '1'-'5' and '*' (displayed as 一丨丿丶フ＊)
    std::vector<Candidate> candidates;         // Current page slice (up to page_size)
    size_t                 page_index = 0;
    size_t                 total_pages = 0;
    int                    highlighted_index = 0;
    std::vector<uint32_t>  selection_keys;     // Labels for 1..N (customizable)
    bool                   has_more_pages = false;
};

// Native Windows 11 translucent Fluent-style candidate window.
// Zero focus stealing (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST).
class CandidateWindow {
public:
    using SelectCallback = std::function<void(size_t index_in_page)>;
    using PageCallback   = std::function<void(int delta)>;

    CandidateWindow();
    ~CandidateWindow();

    CandidateWindow(const CandidateWindow&) = delete;
    CandidateWindow& operator=(const CandidateWindow&) = delete;

    bool Create(HINSTANCE hinstance);
    void Destroy();
    bool IsCreated() const noexcept;

    void ApplySettings(const AppSettings& settings);
    void UpdateState(const CandidateViewState& state);
    void ShowAtCaret(const RECT& caret_rect);
    void Hide();
    bool IsVisible() const noexcept;

    void SetCallbacks(SelectCallback on_select, PageCallback on_page);
    HWND GetHwnd() const noexcept;

    // Headless software-backed render to PNG (used by test_ui_harness / QA verification).
    bool RenderToPng(const CandidateViewState& state,
                     const AppSettings& settings,
                     const std::wstring& output_png_path);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Brief non-activating floating 中 / 英 indicator pill shown on Shift toggle.
class ModeToast {
public:
    ModeToast();
    ~ModeToast();

    ModeToast(const ModeToast&) = delete;
    ModeToast& operator=(const ModeToast&) = delete;

    bool Create(HINSTANCE hinstance);
    void Destroy();
    void ApplySettings(const AppSettings& settings);
    void ShowMode(InputMode mode, const RECT& anchor_rect);
    void Hide();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace hkstroke
