#pragma once

#include "../common/types.h"
#include "../ui/candidate_window.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace hkstroke {

// Abstraction over StrokeEngine so KeyProcessor stays completely decoupled
// and unit-testable without COM, TSF, or binary dictionary files.
class IStrokeQueryProvider {
public:
    virtual ~IStrokeQueryProvider() = default;

    virtual std::vector<Candidate> QueryStrokes(const StrokeCode& code, size_t max_results) = 0;
    virtual std::vector<Candidate> QueryPredictions(const std::wstring& context_suffix, size_t max_results) = 0;
    virtual std::wstring RecordCommit(const std::wstring& committed_text,
                                      const StrokeCode& used_stroke_code,
                                      bool enable_learning) = 0;
    virtual void ClearContext() noexcept = 0;
    virtual const std::wstring& CurrentContext() const noexcept = 0;
};

struct KeyEvent {
    uint32_t vk           = 0;     // VK code (prefer VK_LSHIFT / VK_RSHIFT over VK_SHIFT)
    uint32_t scan_code    = 0;     // Hardware scan code
    bool     is_extended  = false;
    bool     is_up        = false;
    bool     ctrl_down    = false;
    bool     alt_down     = false;
    bool     win_down     = false;
    bool     shift_down   = false;
    char     ascii_char   = 0;     // Translated printable ASCII char (0 if non-printable)
    uint64_t tick_ms      = 0;     // Caller passes GetTickCount64() (or deterministic test clock)
};

struct KeyAction {
    bool               eaten = false;
    bool               mode_toggled = false;
    InputMode          new_mode = InputMode::Chinese;
    std::wstring       commit_text;
    StrokeCode         committed_stroke_code;
    bool               clear_composition = false;
    bool               update_composition = false;
    std::wstring       composition_text;
    bool               candidate_view_changed = false;
    CandidateViewState view_state;
};

class KeyProcessor {
public:
    explicit KeyProcessor(IStrokeQueryProvider* provider = nullptr);

    void SetProvider(IStrokeQueryProvider* provider) noexcept { provider_ = provider; }
    void SetSettings(const AppSettings& settings);
    const AppSettings& Settings() const noexcept { return settings_; }

    InputMode Mode() const noexcept { return mode_; }
    void SetMode(InputMode mode) noexcept;

    CandidateMode GetCandidateMode() const noexcept { return cand_mode_; }
    const StrokeCode& RawStrokes() const noexcept { return raw_strokes_; }
    size_t PageIndex() const noexcept { return page_index_; }
    size_t TotalPages() const noexcept { return total_pages_; }
    int HighlightedIndex() const noexcept { return highlighted_index_; }

    // Called from TSF OnTestKeyDown/OnTestKeyUp (commit_state = false)
    // and OnKeyDown/OnKeyUp (commit_state = true).
    // Note: Shift tap-toggle state is ALWAYS tracked on key-down/up even when eaten == false,
    // and is idempotent across Test+Process calls for the same physical key transition.
    KeyAction ProcessKeyDown(const KeyEvent& ev, bool commit_state = true);
    KeyAction ProcessKeyUp(const KeyEvent& ev);

    // Triggered by mouse clicks or pagination arrows on CandidateWindow.
    KeyAction SelectCandidateInPage(size_t index_in_page);
    KeyAction ChangePage(int delta);

    // Clears active composition/prediction (e.g. on focus loss or external composition termination).
    KeyAction ResetState(bool clear_context = false);

    // Returns snapshot of current candidate window state.
    CandidateViewState BuildViewState() const;

private:
    static bool IsShiftVk(uint32_t vk) noexcept;
    static bool IsLeftShift(const KeyEvent& ev) noexcept;
    static bool IsRightShift(const KeyEvent& ev) noexcept;
    static bool IsModifierVk(uint32_t vk) noexcept;
    static bool VkEquals(uint32_t a, uint32_t b) noexcept;

    char MapStrokeKey(uint32_t vk) const noexcept;
    int  MapSelectionKey(uint32_t vk) const noexcept;
    const PunctuationRule* FindPunctuationRule(char ch) const noexcept;

    void RefreshStrokeCandidates();
    void TriggerPrediction();
    void CommitCandidate(const Candidate& cand, StrokeCode used_code, KeyAction& action);
    void CancelComposition(KeyAction& action);
    void DismissPrediction(KeyAction& action);
    void SetModeToggled(InputMode next_mode, KeyAction& action);
    bool HandleShiftDown(const KeyEvent& ev);
    bool HandleShiftUp(const KeyEvent& ev, KeyAction& action);
    int  EffectivePageSize() const noexcept;
    void RecalcPagination() noexcept;
    static std::wstring BuildStrokeGlyphString(const StrokeCode& code);

    IStrokeQueryProvider* provider_ = nullptr;
    AppSettings           settings_ = AppSettings::MakeDefaults();
    InputMode             mode_ = InputMode::Chinese;
    CandidateMode         cand_mode_ = CandidateMode::Hidden;

    StrokeCode             raw_strokes_;
    std::vector<Candidate> all_candidates_;
    size_t                 page_index_ = 0;
    size_t                 total_pages_ = 0;
    int                    highlighted_index_ = 0;

    // Safe Shift tap-toggle tracking (immune to gaming sprint holds and key auto-repeat).
    bool     shift_is_down_ = false;
    bool     shift_is_left_ = false;
    bool     shift_is_right_ = false;
    bool     shift_solo_ = false;
    uint64_t shift_down_tick_ = 0;

    // Alternating paired punctuation state (e.g. 「」 / 『』).
    std::unordered_map<char, bool> paired_open_state_;
};

} // namespace hkstroke
