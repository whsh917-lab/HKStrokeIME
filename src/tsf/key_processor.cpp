#include "key_processor.h"

#include "../common/utf_util.h"

#include <algorithm>
#include <cctype>

namespace hkstroke {

namespace {

constexpr uint32_t kVkShift    = 0x10;
constexpr uint32_t kVkControl  = 0x11;
constexpr uint32_t kVkMenu     = 0x12; // Alt
constexpr uint32_t kVkCapital  = 0x14; // CapsLock
constexpr uint32_t kVkLeft     = 0x25;
constexpr uint32_t kVkUp       = 0x26;
constexpr uint32_t kVkRight    = 0x27;
constexpr uint32_t kVkDown     = 0x28;
constexpr uint32_t kVkLWin     = 0x5B;
constexpr uint32_t kVkRWin     = 0x5C;
constexpr uint32_t kVkLShift   = 0xA0;
constexpr uint32_t kVkRShift   = 0xA1;
constexpr uint32_t kVkLControl = 0xA2;
constexpr uint32_t kVkRControl = 0xA3;
constexpr uint32_t kVkLMenu    = 0xA4;
constexpr uint32_t kVkRMenu    = 0xA5;

constexpr uint32_t kScanLShift = 0x2A;
constexpr uint32_t kScanRShift = 0x36;

constexpr size_t kMaxStrokeResults     = 90;
constexpr size_t kMaxPredictionResults = 27;

uint32_t NormalizeVk(uint32_t vk) noexcept {
    if (vk >= 'a' && vk <= 'z') {
        return vk - ('a' - 'A');
    }
    return vk;
}

} // namespace

KeyProcessor::KeyProcessor(IStrokeQueryProvider* provider)
    : provider_(provider),
      settings_(AppSettings::MakeDefaults()),
      mode_(settings_.default_mode) {}

void KeyProcessor::SetSettings(const AppSettings& settings) {
    settings_ = settings;
    if (settings_.page_size < 1) {
        settings_.page_size = 1;
    } else if (settings_.page_size > 9) {
        settings_.page_size = 9;
    }
    RecalcPagination();
}

void KeyProcessor::SetMode(InputMode mode) noexcept {
    mode_ = mode;
}

bool KeyProcessor::IsShiftVk(uint32_t vk) noexcept {
    return vk == kVkShift || vk == kVkLShift || vk == kVkRShift;
}

bool KeyProcessor::IsLeftShift(const KeyEvent& ev) noexcept {
    if (ev.vk == kVkLShift) return true;
    if (ev.vk == kVkRShift) return false;
    if (ev.vk == kVkShift) {
        return ev.scan_code == kScanLShift || (!ev.is_extended && ev.scan_code != kScanRShift);
    }
    return false;
}

bool KeyProcessor::IsRightShift(const KeyEvent& ev) noexcept {
    if (ev.vk == kVkRShift) return true;
    if (ev.vk == kVkLShift) return false;
    if (ev.vk == kVkShift) {
        return ev.scan_code == kScanRShift || ev.is_extended;
    }
    return false;
}

bool KeyProcessor::IsModifierVk(uint32_t vk) noexcept {
    return vk == kVkShift || vk == kVkLShift || vk == kVkRShift ||
           vk == kVkControl || vk == kVkLControl || vk == kVkRControl ||
           vk == kVkMenu || vk == kVkLMenu || vk == kVkRMenu ||
           vk == kVkLWin || vk == kVkRWin;
}

bool KeyProcessor::VkEquals(uint32_t a, uint32_t b) noexcept {
    return NormalizeVk(a) == NormalizeVk(b);
}

char KeyProcessor::MapStrokeKey(uint32_t vk) const noexcept {
    const auto& k = settings_.keys;
    if (VkEquals(vk, k.key_heng))     return StrokeToDigit(Stroke::Heng);
    if (VkEquals(vk, k.key_shu))      return StrokeToDigit(Stroke::Shu);
    if (VkEquals(vk, k.key_pie))      return StrokeToDigit(Stroke::Pie);
    if (VkEquals(vk, k.key_dian))     return StrokeToDigit(Stroke::Dian);
    if (VkEquals(vk, k.key_zhe))      return StrokeToDigit(Stroke::Zhe);
    if (VkEquals(vk, k.key_wildcard)) return StrokeToDigit(Stroke::Wildcard);
    return 0;
}

int KeyProcessor::MapSelectionKey(uint32_t vk) const noexcept {
    const size_t limit = std::min<size_t>(settings_.keys.selection_keys.size(),
                                          static_cast<size_t>(EffectivePageSize()));
    for (size_t i = 0; i < limit; ++i) {
        if (VkEquals(vk, settings_.keys.selection_keys[i])) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

const PunctuationRule* KeyProcessor::FindPunctuationRule(char ch) const noexcept {
    if (ch == 0 || !settings_.full_width_punct) return nullptr;
    for (const auto& rule : settings_.keys.punctuation_rules) {
        if (rule.ascii_key == ch && !rule.output.empty()) {
            return &rule;
        }
    }
    return nullptr;
}

int KeyProcessor::EffectivePageSize() const noexcept {
    return std::clamp(settings_.page_size, 1, 9);
}

void KeyProcessor::RecalcPagination() noexcept {
    const size_t ps = static_cast<size_t>(EffectivePageSize());
    if (all_candidates_.empty()) {
        page_index_ = 0;
        total_pages_ = 0;
        highlighted_index_ = 0;
        return;
    }
    total_pages_ = (all_candidates_.size() + ps - 1) / ps;
    if (page_index_ >= total_pages_) {
        page_index_ = total_pages_ - 1;
    }
    const size_t start = page_index_ * ps;
    const size_t count = std::min(ps, all_candidates_.size() - start);
    if (highlighted_index_ < 0 || static_cast<size_t>(highlighted_index_) >= count) {
        highlighted_index_ = 0;
    }
}

std::wstring KeyProcessor::BuildStrokeGlyphString(const StrokeCode& code) {
    std::wstring glyphs;
    glyphs.reserve(code.size());
    for (char c : code) {
        glyphs.push_back(StrokeToGlyph(c));
    }
    return glyphs;
}

CandidateViewState KeyProcessor::BuildViewState() const {
    CandidateViewState st;
    st.mode = cand_mode_;
    st.raw_strokes = raw_strokes_;
    st.page_index = page_index_;
    st.total_pages = total_pages_;
    st.highlighted_index = highlighted_index_;
    st.selection_keys = settings_.keys.selection_keys;
    st.has_more_pages = (page_index_ + 1 < total_pages_);

    if (cand_mode_ != CandidateMode::Hidden && !all_candidates_.empty()) {
        const size_t ps = static_cast<size_t>(EffectivePageSize());
        const size_t start = page_index_ * ps;
        if (start < all_candidates_.size()) {
            const size_t end = std::min(start + ps, all_candidates_.size());
            st.candidates.assign(all_candidates_.begin() + static_cast<ptrdiff_t>(start),
                                 all_candidates_.begin() + static_cast<ptrdiff_t>(end));
        }
    }
    return st;
}

void KeyProcessor::RefreshStrokeCandidates() {
    cand_mode_ = CandidateMode::Composing;
    if (provider_ && !raw_strokes_.empty()) {
        all_candidates_ = provider_->QueryStrokes(raw_strokes_, kMaxStrokeResults);
    } else {
        all_candidates_.clear();
    }
    page_index_ = 0;
    highlighted_index_ = 0;
    RecalcPagination();
}

void KeyProcessor::TriggerPrediction() {
    if (!settings_.enable_prediction || !provider_) {
        cand_mode_ = CandidateMode::Hidden;
        all_candidates_.clear();
        RecalcPagination();
        return;
    }
    const std::wstring& ctx = provider_->CurrentContext();
    if (ctx.empty()) {
        cand_mode_ = CandidateMode::Hidden;
        all_candidates_.clear();
        RecalcPagination();
        return;
    }
    std::vector<Candidate> preds = provider_->QueryPredictions(ctx, kMaxPredictionResults);
    if (preds.empty()) {
        cand_mode_ = CandidateMode::Hidden;
        all_candidates_.clear();
        RecalcPagination();
        return;
    }
    cand_mode_ = CandidateMode::Prediction;
    all_candidates_ = std::move(preds);
    page_index_ = 0;
    highlighted_index_ = 0;
    RecalcPagination();
}

void KeyProcessor::CommitCandidate(const Candidate& cand,
                                   StrokeCode used_code,
                                   KeyAction& action) {
    action.commit_text = cand.text;
    action.committed_stroke_code = used_code;
    action.clear_composition = !raw_strokes_.empty();
    raw_strokes_.clear();

    if (provider_) {
        provider_->RecordCommit(cand.text, used_code, settings_.enable_user_learn);
    }

    // Immediate iPhone-style next-word prediction (also chains after prediction commits!).
    TriggerPrediction();
    action.candidate_view_changed = true;
    action.view_state = BuildViewState();
}

void KeyProcessor::CancelComposition(KeyAction& action) {
    action.clear_composition = !raw_strokes_.empty();
    raw_strokes_.clear();
    all_candidates_.clear();
    cand_mode_ = CandidateMode::Hidden;
    RecalcPagination();
    action.candidate_view_changed = true;
    action.view_state = BuildViewState();
}

void KeyProcessor::DismissPrediction(KeyAction& action) {
    if (cand_mode_ == CandidateMode::Prediction) {
        all_candidates_.clear();
        cand_mode_ = CandidateMode::Hidden;
        RecalcPagination();
        action.candidate_view_changed = true;
        action.view_state = BuildViewState();
    }
}

void KeyProcessor::SetModeToggled(InputMode next_mode, KeyAction& action) {
    mode_ = next_mode;
    action.mode_toggled = true;
    action.new_mode = next_mode;
    if (cand_mode_ == CandidateMode::Composing) {
        CancelComposition(action);
    } else if (cand_mode_ == CandidateMode::Prediction) {
        DismissPrediction(action);
    }
    if (provider_) {
        provider_->ClearContext();
    }
}

bool KeyProcessor::HandleShiftDown(const KeyEvent& ev) {
    // Ignore auto-repeat WM_KEYDOWN while Shift is already held (crucial for gaming sprint!).
    if (!shift_is_down_) {
        shift_is_down_ = true;
        shift_is_left_ = IsLeftShift(ev);
        shift_is_right_ = IsRightShift(ev);
        shift_solo_ = (!ev.ctrl_down && !ev.alt_down && !ev.win_down);
        shift_down_tick_ = ev.tick_ms;
    } else {
        // Simultaneous second Shift key or another modifier disqualifies solo tap.
        const bool is_left = IsLeftShift(ev);
        const bool is_right = IsRightShift(ev);
        if ((is_left && shift_is_right_) || (is_right && shift_is_left_) ||
            ev.ctrl_down || ev.alt_down || ev.win_down) {
            shift_solo_ = false;
        }
    }
    return false; // NEVER eat Shift!
}

bool KeyProcessor::HandleShiftUp(const KeyEvent& ev, KeyAction& action) {
    if (!shift_is_down_) {
        return false;
    }

    const uint64_t elapsed = (ev.tick_ms >= shift_down_tick_)
                                 ? (ev.tick_ms - shift_down_tick_)
                                 : UINT64_MAX;
    const bool solo = shift_solo_;
    const bool was_left = shift_is_left_;
    const bool was_right = shift_is_right_;

    // Reset tracking state immediately so repeated TestKeyUp/KeyUp calls are idempotent.
    shift_is_down_ = false;
    shift_is_left_ = false;
    shift_is_right_ = false;
    shift_solo_ = false;
    shift_down_tick_ = 0;

    const ToggleKey tk = settings_.keys.toggle_key;
    bool matches_toggle = false;
    if (tk == ToggleKey::Shift) {
        matches_toggle = true;
    } else if (tk == ToggleKey::LeftShift) {
        matches_toggle = was_left || IsLeftShift(ev);
    } else if (tk == ToggleKey::RightShift) {
        matches_toggle = was_right || IsRightShift(ev);
    }

    if (matches_toggle && solo && elapsed <= settings_.keys.shift_tap_max_ms) {
        InputMode next = (mode_ == InputMode::Chinese) ? InputMode::English : InputMode::Chinese;
        SetModeToggled(next, action);
    }
    return false; // NEVER eat Shift!
}

KeyAction KeyProcessor::ProcessKeyDown(const KeyEvent& ev, bool commit_state) {
    KeyAction action;

    // 1. Shift tracking — ALWAYS pass through (*pfEaten = FALSE).
    if (IsShiftVk(ev.vk)) {
        HandleShiftDown(ev);
        action.eaten = false;
        return action;
    }

    // Any non-Shift key pressed while Shift is held cancels solo Shift tap detection.
    if (shift_is_down_) {
        shift_solo_ = false;
    }

    // 2. Ctrl+Space toggle (when configured).
    if (settings_.keys.toggle_key == ToggleKey::CtrlSpace &&
        ev.ctrl_down && !ev.alt_down && !ev.win_down &&
        VkEquals(ev.vk, 0x20)) {
        action.eaten = true;
        if (commit_state) {
            InputMode next = (mode_ == InputMode::Chinese) ? InputMode::English : InputMode::Chinese;
            SetModeToggled(next, action);
        }
        return action;
    }

    // 3. CapsLock toggle (when configured).
    if (settings_.keys.toggle_key == ToggleKey::CapsLock &&
        !ev.ctrl_down && !ev.alt_down && !ev.win_down &&
        VkEquals(ev.vk, kVkCapital)) {
        action.eaten = true;
        if (commit_state) {
            InputMode next = (mode_ == InputMode::Chinese) ? InputMode::English : InputMode::Chinese;
            SetModeToggled(next, action);
        }
        return action;
    }

    // 4. Never eat Ctrl / Alt / Win shortcuts.
    if (ev.ctrl_down || ev.alt_down || ev.win_down) {
        action.eaten = false;
        return action;
    }

    // 5. Never eat standalone modifier presses.
    if (IsModifierVk(ev.vk)) {
        action.eaten = false;
        return action;
    }

    // 6. English mode passes everything through untouched.
    if (mode_ == InputMode::English) {
        action.eaten = false;
        return action;
    }

    const auto& k = settings_.keys;

    // 7. Active full-stroke composition state.
    if (cand_mode_ == CandidateMode::Composing) {
        // Stroke key (U/I/O/J/K/L or custom remapped). NO 3+3 truncation!
        char stroke_digit = MapStrokeKey(ev.vk);
        if (stroke_digit != 0 && !ev.shift_down) {
            action.eaten = true;
            if (commit_state) {
                raw_strokes_.push_back(stroke_digit);
                RefreshStrokeCandidates();
                action.update_composition = true;
                action.composition_text = BuildStrokeGlyphString(raw_strokes_);
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }

        // Selection keys (default 1-9, customizable).
        int sel = MapSelectionKey(ev.vk);
        if (sel >= 0 && !ev.shift_down) {
            action.eaten = true;
            if (commit_state) {
                const size_t ps = static_cast<size_t>(EffectivePageSize());
                const size_t global_idx = page_index_ * ps + static_cast<size_t>(sel);
                if (global_idx < all_candidates_.size()) {
                    CommitCandidate(all_candidates_[global_idx], raw_strokes_, action);
                }
            }
            return action;
        }

        // Space commits highlighted (default 1st) candidate.
        if (VkEquals(ev.vk, k.key_commit_first)) {
            action.eaten = true;
            if (commit_state) {
                const size_t ps = static_cast<size_t>(EffectivePageSize());
                const size_t global_idx = page_index_ * ps + static_cast<size_t>(highlighted_index_);
                if (!all_candidates_.empty() && global_idx < all_candidates_.size()) {
                    CommitCandidate(all_candidates_[global_idx], raw_strokes_, action);
                } else {
                    CancelComposition(action);
                }
            }
            return action;
        }

        // Enter commits raw stroke string (or cancels if empty).
        if (VkEquals(ev.vk, k.key_commit_raw)) {
            action.eaten = true;
            if (commit_state) {
                std::wstring raw_wide = Utf8ToWide(raw_strokes_);
                StrokeCode used = raw_strokes_;
                action.commit_text = raw_wide;
                action.committed_stroke_code = used;
                action.clear_composition = true;
                raw_strokes_.clear();
                all_candidates_.clear();
                cand_mode_ = CandidateMode::Hidden;
                RecalcPagination();
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
                if (provider_) {
                    provider_->ClearContext();
                }
            }
            return action;
        }

        // Backspace deletes last stroke (or cancels when empty).
        if (VkEquals(ev.vk, k.key_backspace)) {
            action.eaten = true;
            if (commit_state) {
                if (!raw_strokes_.empty()) {
                    raw_strokes_.pop_back();
                }
                if (raw_strokes_.empty()) {
                    CancelComposition(action);
                } else {
                    RefreshStrokeCandidates();
                    action.update_composition = true;
                    action.composition_text = BuildStrokeGlyphString(raw_strokes_);
                    action.candidate_view_changed = true;
                    action.view_state = BuildViewState();
                }
            }
            return action;
        }

        // Escape cancels composition.
        if (VkEquals(ev.vk, k.key_cancel)) {
            action.eaten = true;
            if (commit_state) {
                CancelComposition(action);
            }
            return action;
        }

        // Pagination keys (- / PageUp, = / PageDown or custom).
        if (VkEquals(ev.vk, k.key_prev_page) || VkEquals(ev.vk, k.key_prev_page_alt)) {
            action.eaten = true;
            if (commit_state && page_index_ > 0) {
                --page_index_;
                highlighted_index_ = 0;
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }
        if (VkEquals(ev.vk, k.key_next_page) || VkEquals(ev.vk, k.key_next_page_alt)) {
            action.eaten = true;
            if (commit_state && page_index_ + 1 < total_pages_) {
                ++page_index_;
                highlighted_index_ = 0;
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }

        // Arrow navigation within candidate page.
        if (ev.vk == kVkLeft || ev.vk == kVkUp) {
            action.eaten = true;
            if (commit_state && !all_candidates_.empty()) {
                if (highlighted_index_ > 0) {
                    --highlighted_index_;
                } else if (page_index_ > 0) {
                    --page_index_;
                    const size_t ps = static_cast<size_t>(EffectivePageSize());
                    highlighted_index_ = static_cast<int>(ps) - 1;
                }
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }
        if (ev.vk == kVkRight || ev.vk == kVkDown) {
            action.eaten = true;
            if (commit_state && !all_candidates_.empty()) {
                const size_t ps = static_cast<size_t>(EffectivePageSize());
                const size_t start = page_index_ * ps;
                const size_t count = std::min(ps, all_candidates_.size() - start);
                if (static_cast<size_t>(highlighted_index_) + 1 < count) {
                    ++highlighted_index_;
                } else if (page_index_ + 1 < total_pages_) {
                    ++page_index_;
                    highlighted_index_ = 0;
                }
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }

        // Mid-composition punctuation: auto-commit highlighted (#1) candidate + append mapped HK punctuation.
        // Do NOT gate on !ev.shift_down because '?', '!', ':', '(', ')', '"', etc. require Shift!
        if (const PunctuationRule* rule = FindPunctuationRule(ev.ascii_char)) {
            action.eaten = true;
            if (commit_state) {
                std::wstring out_text;
                StrokeCode used = raw_strokes_;
                const size_t ps = static_cast<size_t>(EffectivePageSize());
                const size_t global_idx = page_index_ * ps + static_cast<size_t>(highlighted_index_);
                if (!all_candidates_.empty() && global_idx < all_candidates_.size()) {
                    out_text = all_candidates_[global_idx].text;
                    if (provider_) {
                        provider_->RecordCommit(out_text, used, settings_.enable_user_learn);
                    }
                }
                if (rule->is_paired && !rule->closing_output.empty()) {
                    bool& is_open = paired_open_state_[rule->ascii_key];
                    out_text += is_open ? rule->closing_output : rule->output;
                    is_open = !is_open;
                } else {
                    out_text += rule->output;
                }
                action.commit_text = std::move(out_text);
                action.committed_stroke_code = std::move(used);
                action.clear_composition = true;
                raw_strokes_.clear();
                all_candidates_.clear();
                cand_mode_ = CandidateMode::Hidden;
                RecalcPagination();
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
                if (provider_) {
                    provider_->ClearContext();
                }
            }
            return action;
        }

        // Swallow unmapped keys while composing so text does not interleave awkwardly.
        action.eaten = true;
        return action;
    }

    // 8. Next-word / phrase prediction state (聯想字).
    if (cand_mode_ == CandidateMode::Prediction) {
        // Number selection commits prediction & immediately chains the next prediction!
        int sel = MapSelectionKey(ev.vk);
        if (sel >= 0 && !ev.shift_down) {
            const size_t ps = static_cast<size_t>(EffectivePageSize());
            const size_t global_idx = page_index_ * ps + static_cast<size_t>(sel);
            if (global_idx < all_candidates_.size()) {
                action.eaten = true;
                if (commit_state) {
                    CommitCandidate(all_candidates_[global_idx], "", action);
                }
                return action;
            }
            // Out-of-range digit dismisses prediction and passes through.
            if (commit_state) {
                DismissPrediction(action);
            }
            action.eaten = false;
            return action;
        }

        // Stroke key transitions straight from prediction into new full-stroke composition.
        char stroke_digit = MapStrokeKey(ev.vk);
        if (stroke_digit != 0 && !ev.shift_down) {
            action.eaten = true;
            if (commit_state) {
                raw_strokes_.clear();
                raw_strokes_.push_back(stroke_digit);
                RefreshStrokeCandidates();
                action.update_composition = true;
                action.composition_text = BuildStrokeGlyphString(raw_strokes_);
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }

        // Pagination inside prediction mode (if multiple pages exist).
        if (total_pages_ > 1 &&
            (VkEquals(ev.vk, k.key_prev_page) || VkEquals(ev.vk, k.key_prev_page_alt))) {
            action.eaten = true;
            if (commit_state && page_index_ > 0) {
                --page_index_;
                highlighted_index_ = 0;
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }
        if (total_pages_ > 1 &&
            (VkEquals(ev.vk, k.key_next_page) || VkEquals(ev.vk, k.key_next_page_alt))) {
            action.eaten = true;
            if (commit_state && page_index_ + 1 < total_pages_) {
                ++page_index_;
                highlighted_index_ = 0;
                action.candidate_view_changed = true;
                action.view_state = BuildViewState();
            }
            return action;
        }

        // Esc hides prediction (eaten).
        if (VkEquals(ev.vk, k.key_cancel)) {
            action.eaten = true;
            if (commit_state) {
                DismissPrediction(action);
            }
            return action;
        }

        // Backspace hides prediction AND passes through so a single Backspace deletes the committed char!
        if (VkEquals(ev.vk, k.key_backspace)) {
            if (commit_state) {
                DismissPrediction(action);
            }
            action.eaten = false;
            return action;
        }

        // Punctuation: dismiss prediction and output mapped HK Chinese punctuation.
        if (const PunctuationRule* rule = FindPunctuationRule(ev.ascii_char)) {
            action.eaten = true;
            if (commit_state) {
                DismissPrediction(action);
                if (rule->is_paired && !rule->closing_output.empty()) {
                    bool& is_open = paired_open_state_[rule->ascii_key];
                    action.commit_text = is_open ? rule->closing_output : rule->output;
                    is_open = !is_open;
                } else {
                    action.commit_text = rule->output;
                }
                if (provider_) {
                    provider_->ClearContext();
                }
            }
            return action;
        }

        // Any other key (including Space / Enter / letters) dismisses prediction and passes through.
        if (commit_state) {
            DismissPrediction(action);
        }
        action.eaten = false;
        return action;
    }

    // 9. Idle Chinese mode: stroke keys start composition; punctuation maps to HK Chinese punct.
    char stroke_digit = MapStrokeKey(ev.vk);
    if (stroke_digit != 0 && !ev.shift_down) {
        action.eaten = true;
        if (commit_state) {
            raw_strokes_.clear();
            raw_strokes_.push_back(stroke_digit);
            RefreshStrokeCandidates();
            action.update_composition = true;
            action.composition_text = BuildStrokeGlyphString(raw_strokes_);
            action.candidate_view_changed = true;
            action.view_state = BuildViewState();
        }
        return action;
    }

    if (const PunctuationRule* rule = FindPunctuationRule(ev.ascii_char)) {
        action.eaten = true;
        if (commit_state) {
            if (rule->is_paired && !rule->closing_output.empty()) {
                bool& is_open = paired_open_state_[rule->ascii_key];
                action.commit_text = is_open ? rule->closing_output : rule->output;
                is_open = !is_open;
            } else {
                action.commit_text = rule->output;
            }
            if (provider_) {
                provider_->ClearContext();
            }
        }
        return action;
    }

    action.eaten = false;
    return action;
}

KeyAction KeyProcessor::ProcessKeyUp(const KeyEvent& ev) {
    KeyAction action;
    if (IsShiftVk(ev.vk)) {
        HandleShiftUp(ev, action);
    }
    action.eaten = false;
    return action;
}

KeyAction KeyProcessor::SelectCandidateInPage(size_t index_in_page) {
    KeyAction action;
    if (cand_mode_ == CandidateMode::Hidden || all_candidates_.empty()) {
        return action;
    }
    const size_t ps = static_cast<size_t>(EffectivePageSize());
    const size_t global_idx = page_index_ * ps + index_in_page;
    if (global_idx >= all_candidates_.size()) {
        return action;
    }
    const StrokeCode used = (cand_mode_ == CandidateMode::Composing) ? raw_strokes_ : StrokeCode{};
    CommitCandidate(all_candidates_[global_idx], used, action);
    action.eaten = true;
    return action;
}

KeyAction KeyProcessor::ChangePage(int delta) {
    KeyAction action;
    if (cand_mode_ == CandidateMode::Hidden || total_pages_ <= 1) {
        return action;
    }
    int next = static_cast<int>(page_index_) + delta;
    if (next < 0) next = 0;
    if (static_cast<size_t>(next) >= total_pages_) next = static_cast<int>(total_pages_) - 1;
    if (static_cast<size_t>(next) != page_index_) {
        page_index_ = static_cast<size_t>(next);
        highlighted_index_ = 0;
        action.candidate_view_changed = true;
        action.view_state = BuildViewState();
    }
    action.eaten = true;
    return action;
}

KeyAction KeyProcessor::ResetState(bool clear_context) {
    KeyAction action;
    shift_is_down_ = false;
    shift_is_left_ = false;
    shift_is_right_ = false;
    shift_solo_ = false;
    shift_down_tick_ = 0;

    if (cand_mode_ != CandidateMode::Hidden || !raw_strokes_.empty()) {
        CancelComposition(action);
    }
    if (clear_context && provider_) {
        provider_->ClearContext();
    }
    return action;
}

} // namespace hkstroke
