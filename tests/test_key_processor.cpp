#include "../src/tsf/key_processor.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace hkstroke;

namespace {

int g_tests_run = 0;
int g_tests_failed = 0;

void Check(bool cond, const char* expr, int line) {
    ++g_tests_run;
    if (!cond) {
        ++g_tests_failed;
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

class MockStrokeProvider final : public IStrokeQueryProvider {
public:
    std::map<StrokeCode, std::vector<Candidate>> stroke_map;
    std::map<std::wstring, std::vector<Candidate>> pred_map;
    std::wstring context;
    StrokeCode last_committed_code;
    std::wstring last_committed_text;
    int commit_count = 0;

    std::vector<Candidate> QueryStrokes(const StrokeCode& code, size_t max_results) override {
        auto it = stroke_map.find(code);
        if (it == stroke_map.end()) return {};
        auto res = it->second;
        if (res.size() > max_results) res.resize(max_results);
        return res;
    }

    std::vector<Candidate> QueryPredictions(const std::wstring& ctx, size_t max_results) override {
        if (ctx.empty()) return {};
        // Try longest suffix first (up to 3 chars).
        for (size_t len = std::min<size_t>(3, ctx.size()); len >= 1; --len) {
            std::wstring suffix = ctx.substr(ctx.size() - len);
            auto it = pred_map.find(suffix);
            if (it != pred_map.end()) {
                auto res = it->second;
                if (res.size() > max_results) res.resize(max_results);
                return res;
            }
        }
        return {};
    }

    std::wstring RecordCommit(const std::wstring& committed_text,
                              const StrokeCode& used_stroke_code,
                              bool /*enable_learning*/) override {
        ++commit_count;
        last_committed_text = committed_text;
        last_committed_code = used_stroke_code;
        context += committed_text;
        if (context.size() > 6) {
            context = context.substr(context.size() - 6);
        }
        return context;
    }

    void ClearContext() noexcept override {
        context.clear();
    }

    const std::wstring& CurrentContext() const noexcept override {
        return context;
    }
};

KeyEvent MakeKey(uint32_t vk, uint64_t tick = 0, char ascii = 0) {
    KeyEvent ev;
    ev.vk = vk;
    ev.tick_ms = tick;
    ev.ascii_char = ascii;
    return ev;
}

std::vector<Candidate> MakeCands(std::initializer_list<const wchar_t*> items) {
    std::vector<Candidate> out;
    uint32_t score = 1000;
    for (const wchar_t* s : items) {
        Candidate c;
        c.text = s;
        c.score = score--;
        out.push_back(std::move(c));
    }
    return out;
}

void TestDefaultGridAndFullStrokeNoTruncation() {
    MockStrokeProvider mock;
    // 12-stroke code: verify ZERO 3+3 truncation!
    const StrokeCode long_code = "123451234512";
    mock.stroke_map["1"] = MakeCands({L"一", L"二", L"三", L"四", L"五", L"六", L"七", L"八", L"九", L"十", L"大"});
    mock.stroke_map["12"] = MakeCands({L"十", L"干"});
    mock.stroke_map["123"] = MakeCands({L"大", L"丈"});
    mock.stroke_map["12345"] = MakeCands({L"春"});
    mock.stroke_map["12345*"] = MakeCands({L"天"});
    mock.stroke_map[long_code] = MakeCands({L"港"});

    KeyProcessor kp(&mock);
    CHECK(kp.Mode() == InputMode::Chinese);

    // Test dry-run (OnTestKeyDown) does not mutate state.
    KeyAction t = kp.ProcessKeyDown(MakeKey('U', 100), /*commit_state=*/false);
    CHECK(t.eaten);
    CHECK(kp.RawStrokes().empty());

    // Press U (1), I (2), O (3), J (4), K (5)
    KeyAction a1 = kp.ProcessKeyDown(MakeKey('U', 110));
    CHECK(a1.eaten && a1.update_composition && a1.composition_text == L"\u4E00");
    CHECK(kp.RawStrokes() == "1");
    CHECK(a1.view_state.candidates.size() == 9);
    CHECK(a1.view_state.total_pages == 2);

    kp.ProcessKeyDown(MakeKey('I', 120));
    kp.ProcessKeyDown(MakeKey('O', 130));
    kp.ProcessKeyDown(MakeKey('J', 140));
    KeyAction a5 = kp.ProcessKeyDown(MakeKey('K', 150));
    CHECK(kp.RawStrokes() == "12345");
    CHECK(a5.composition_text == L"\u4E00\u4E28\u4E3F\u4E36\u30D5");
    CHECK(a5.view_state.candidates.size() == 1 && a5.view_state.candidates[0].text == L"春");

    // Wildcard L ('*')
    KeyAction aw = kp.ProcessKeyDown(MakeKey('L', 160));
    CHECK(kp.RawStrokes() == "12345*");
    CHECK(aw.composition_text.back() == L'\uFF0A');
    CHECK(aw.view_state.candidates[0].text == L"天");

    // Backspace removes wildcard -> back to 12345
    KeyAction ab = kp.ProcessKeyDown(MakeKey(0x08, 170));
    CHECK(ab.eaten && kp.RawStrokes() == "12345");

    // Continue to 12 full strokes — must NOT truncate to 3+3!
    const uint32_t rest[] = {'U', 'I', 'O', 'J', 'K', 'U', 'I'};
    for (size_t i = 0; i < 7; ++i) {
        kp.ProcessKeyDown(MakeKey(rest[i], 200 + i * 10));
    }
    CHECK(kp.RawStrokes() == long_code);
    CHECK(kp.RawStrokes().size() == 12);
    auto vs = kp.BuildViewState();
    CHECK(vs.candidates.size() == 1 && vs.candidates[0].text == L"港");
    // Space commits 1st candidate.
    KeyAction ac = kp.ProcessKeyDown(MakeKey(0x20, 300));
    CHECK(ac.eaten && ac.commit_text == L"港" && ac.clear_composition);
    CHECK(mock.last_committed_code == long_code);
}

void TestSelectionPaginationEnterEsc() {
    MockStrokeProvider mock;
    mock.stroke_map["1"] = MakeCands({
        L"一", L"二", L"三", L"四", L"五", L"六", L"七", L"八", L"九",
        L"十", L"百", L"千"
    });
    KeyProcessor kp(&mock);
    kp.ProcessKeyDown(MakeKey('U', 10));
    CHECK(kp.PageIndex() == 0 && kp.TotalPages() == 2);

    // Next page with '=' (VK_OEM_PLUS = 0xBB)
    KeyAction next1 = kp.ProcessKeyDown(MakeKey(0xBB, 20));
    CHECK(next1.eaten && kp.PageIndex() == 1);
    CHECK(next1.view_state.candidates.size() == 3);
    CHECK(next1.view_state.candidates[0].text == L"十");

    // Prev page with '-' (VK_OEM_MINUS = 0xBD)
    kp.ProcessKeyDown(MakeKey(0xBD, 30));
    CHECK(kp.PageIndex() == 0);

    // Next page with PageDown (0x22)
    kp.ProcessKeyDown(MakeKey(0x22, 40));
    CHECK(kp.PageIndex() == 1);

    // Select '2' on page 2 -> L"百"
    KeyAction sel = kp.ProcessKeyDown(MakeKey('2', 50));
    CHECK(sel.eaten && sel.commit_text == L"百" && sel.clear_composition);

    // Enter commits raw stroke string
    kp.ProcessKeyDown(MakeKey('U', 60));
    kp.ProcessKeyDown(MakeKey('I', 70));
    KeyAction ent = kp.ProcessKeyDown(MakeKey(0x0D, 80));
    CHECK(ent.eaten && ent.commit_text == L"12" && ent.clear_composition);
    CHECK(kp.GetCandidateMode() == CandidateMode::Hidden);

    // Esc cancels composition
    kp.ProcessKeyDown(MakeKey('U', 90));
    KeyAction esc = kp.ProcessKeyDown(MakeKey(0x1B, 100));
    CHECK(esc.eaten && esc.clear_composition && kp.GetCandidateMode() == CandidateMode::Hidden);
}

void TestSafeShiftTapToggleAndGamingSprintHold() {
    KeyProcessor kp;
    CHECK(kp.Mode() == InputMode::Chinese);

    // 1. Solo quick Shift tap (120ms <= 400ms) -> toggles to English, NEVER eats Shift!
    KeyEvent sd = MakeKey(0xA0 /* VK_LSHIFT */, 1000);
    sd.shift_down = true;
    KeyAction a_down = kp.ProcessKeyDown(sd, false);
    CHECK(!a_down.eaten);
    KeyEvent su = MakeKey(0xA0, 1120);
    su.is_up = true;
    KeyAction a_up = kp.ProcessKeyUp(su);
    CHECK(!a_up.eaten && a_up.mode_toggled && a_up.new_mode == InputMode::English);
    CHECK(kp.Mode() == InputMode::English);

    // 2. Gaming sprint hold (2500ms WITH repeated auto-repeat WM_KEYDOWN!) -> MUST NOT toggle!
    KeyEvent hold0 = MakeKey(0xA0, 2000);
    hold0.shift_down = true;
    kp.ProcessKeyDown(hold0, false);
    kp.ProcessKeyDown(MakeKey(0xA0, 2500), false);
    kp.ProcessKeyDown(MakeKey(0xA0, 3000), false);
    kp.ProcessKeyDown(MakeKey(0xA0, 4400), false); // auto-repeat right before release!
    KeyEvent hold_up = MakeKey(0xA0, 4500);
    hold_up.is_up = true;
    KeyAction a_hold = kp.ProcessKeyUp(hold_up);
    CHECK(!a_hold.eaten && !a_hold.mode_toggled);
    CHECK(kp.Mode() == InputMode::English);

    // 3. Fast Shift+A chord (100ms total) -> MUST NOT toggle!
    kp.ProcessKeyDown(MakeKey(0xA0, 5000), false);
    KeyEvent evA = MakeKey('A', 5040);
    evA.shift_down = true;
    kp.ProcessKeyDown(evA, true);
    KeyAction a_chord = kp.ProcessKeyUp(MakeKey(0xA0, 5100));
    CHECK(!a_chord.eaten && !a_chord.mode_toggled);
    CHECK(kp.Mode() == InputMode::English);

    // 4. RightShift tap toggles back to Chinese when ToggleKey::Shift.
    kp.ProcessKeyDown(MakeKey(0xA1 /* VK_RSHIFT */, 6000), false);
    KeyAction a_rs = kp.ProcessKeyUp(MakeKey(0xA1, 6100));
    CHECK(!a_rs.eaten && a_rs.mode_toggled && kp.Mode() == InputMode::Chinese);

    // 5. LeftShift-only toggle ignores RightShift.
    AppSettings s = AppSettings::MakeDefaults();
    s.keys.toggle_key = ToggleKey::LeftShift;
    kp.SetSettings(s);
    kp.ProcessKeyDown(MakeKey(0xA1, 7000), false);
    KeyAction a_ign = kp.ProcessKeyUp(MakeKey(0xA1, 7050));
    CHECK(!a_ign.mode_toggled && kp.Mode() == InputMode::Chinese);
    kp.ProcessKeyDown(MakeKey(0xA0, 7200), false);
    KeyAction a_l = kp.ProcessKeyUp(MakeKey(0xA0, 7250));
    CHECK(a_l.mode_toggled && kp.Mode() == InputMode::English);

    // 6. Ctrl+Space toggle mode.
    s.keys.toggle_key = ToggleKey::CtrlSpace;
    kp.SetSettings(s);
    KeyEvent cs = MakeKey(0x20, 8000);
    cs.ctrl_down = true;
    KeyAction a_cs = kp.ProcessKeyDown(cs, true);
    CHECK(a_cs.eaten && a_cs.mode_toggled && kp.Mode() == InputMode::Chinese);

    // 7. CapsLock toggle mode.
    s.keys.toggle_key = ToggleKey::CapsLock;
    kp.SetSettings(s);
    KeyAction a_cap = kp.ProcessKeyDown(MakeKey(0x14, 9000), true);
    CHECK(a_cap.eaten && a_cap.mode_toggled && kp.Mode() == InputMode::English);
}

void TestShortcutsNeverEaten() {
    MockStrokeProvider mock;
    mock.stroke_map["1"] = MakeCands({L"一"});
    KeyProcessor kp(&mock);
    kp.ProcessKeyDown(MakeKey('U', 10));

    KeyEvent ctrl_c = MakeKey('C', 20);
    ctrl_c.ctrl_down = true;
    CHECK(!kp.ProcessKeyDown(ctrl_c, true).eaten);

    KeyEvent alt_tab = MakeKey(0x09, 30);
    alt_tab.alt_down = true;
    CHECK(!kp.ProcessKeyDown(alt_tab, true).eaten);

    KeyEvent win_d = MakeKey('D', 40);
    win_d.win_down = true;
    CHECK(!kp.ProcessKeyDown(win_d, true).eaten);
}

void TestCustomKeyRemapping() {
    MockStrokeProvider mock;
    mock.stroke_map["12345*"] = MakeCands({L"自"});
    mock.stroke_map["12345*"].push_back(Candidate{L"訂", 900});

    AppSettings s = AppSettings::MakeDefaults();
    // Remap stroke keys to Q/W/E/A/S/D and selection keys to Z/X
    s.keys.key_heng     = 'Q';
    s.keys.key_shu      = 'W';
    s.keys.key_pie      = 'E';
    s.keys.key_dian     = 'A';
    s.keys.key_zhe      = 'S';
    s.keys.key_wildcard = 'D';
    s.keys.selection_keys = {'Z', 'X', 'C', 'V', 'B', 'N', 'M', '1', '2'};
    s.keys.key_cancel = 'P';

    KeyProcessor kp(&mock);
    kp.SetSettings(s);

    // Old default 'U' must NOT be eaten now!
    CHECK(!kp.ProcessKeyDown(MakeKey('U', 10), true).eaten);

    kp.ProcessKeyDown(MakeKey('Q', 20));
    kp.ProcessKeyDown(MakeKey('W', 30));
    kp.ProcessKeyDown(MakeKey('E', 40));
    kp.ProcessKeyDown(MakeKey('A', 50));
    kp.ProcessKeyDown(MakeKey('S', 60));
    kp.ProcessKeyDown(MakeKey('D', 70));
    CHECK(kp.RawStrokes() == "12345*");

    // Select 2nd candidate with remapped 'X'
    KeyAction sel = kp.ProcessKeyDown(MakeKey('X', 80));
    CHECK(sel.eaten && sel.commit_text == L"訂");

    // Cancel with remapped 'P'
    kp.ProcessKeyDown(MakeKey('Q', 90));
    KeyAction cancel = kp.ProcessKeyDown(MakeKey('P', 100));
    CHECK(cancel.eaten && cancel.clear_composition && kp.GetCandidateMode() == CandidateMode::Hidden);
}

void TestPunctuationAndPairedQuotes() {
    KeyProcessor kp;

    KeyAction comma = kp.ProcessKeyDown(MakeKey(0xBC, 10, ','));
    CHECK(comma.eaten && comma.commit_text == L"\uFF0C"); // ，

    KeyAction period = kp.ProcessKeyDown(MakeKey(0xBE, 20, '.'));
    CHECK(period.eaten && period.commit_text == L"\u3002"); // 。

    KeyAction q1 = kp.ProcessKeyDown(MakeKey(0xDE, 30, '\''));
    KeyAction q2 = kp.ProcessKeyDown(MakeKey(0xDE, 40, '\''));
    KeyAction q3 = kp.ProcessKeyDown(MakeKey(0xDE, 50, '\''));
    CHECK(q1.commit_text == L"\u300C"); // 「
    CHECK(q2.commit_text == L"\u300D"); // 」
    CHECK(q3.commit_text == L"\u300C"); // 「

    KeyAction dq1 = kp.ProcessKeyDown(MakeKey(0xDE, 60, '"'));
    KeyAction dq2 = kp.ProcessKeyDown(MakeKey(0xDE, 70, '"'));
    CHECK(dq1.commit_text == L"\u300E"); // 『
    CHECK(dq2.commit_text == L"\u300F"); // 』

    // English mode leaves punctuation untouched.
    kp.SetMode(InputMode::English);
    CHECK(!kp.ProcessKeyDown(MakeKey(0xBC, 80, ',')).eaten);
}

void TestChainedNextWordPrediction() {
    MockStrokeProvider mock;
    mock.stroke_map["5"] = MakeCands({L"屌"});
    mock.pred_map[L"屌"] = MakeCands({L"你", L"爆"});
    mock.pred_map[L"你"] = MakeCands({L"老母", L"好"});
    mock.pred_map[L"老母"] = MakeCands({L"呀"});

    KeyProcessor kp(&mock);
    kp.ProcessKeyDown(MakeKey('K', 10)); // '5'

    // Commit 屌 -> immediately triggers prediction [你, 爆]!
    KeyAction c1 = kp.ProcessKeyDown(MakeKey('1', 20));
    CHECK(c1.commit_text == L"屌");
    CHECK(c1.view_state.mode == CandidateMode::Prediction);
    CHECK(c1.view_state.candidates.size() == 2 && c1.view_state.candidates[0].text == L"你");

    // Chained prediction via keyboard '1' -> commits 你, immediately predicts [老母, 好]!
    KeyAction c2 = kp.ProcessKeyDown(MakeKey('1', 30));
    CHECK(c2.eaten && c2.commit_text == L"你");
    CHECK(c2.view_state.mode == CandidateMode::Prediction);
    CHECK(c2.view_state.candidates[0].text == L"老母");

    // Chained prediction via mouse click -> commits 老母, immediately predicts [呀]!
    KeyAction c3 = kp.SelectCandidateInPage(0);
    CHECK(c3.eaten && c3.commit_text == L"老母");
    CHECK(c3.view_state.mode == CandidateMode::Prediction);
    CHECK(c3.view_state.candidates[0].text == L"呀");

    // Backspace during prediction hides prediction AND passes through (single-Backspace UX!).
    KeyAction bs = kp.ProcessKeyDown(MakeKey(0x08, 40));
    CHECK(!bs.eaten && bs.view_state.mode == CandidateMode::Hidden);

    // Mid-composition punctuation auto-commits #1 candidate + appends mapped HK punctuation.
    kp.ProcessKeyDown(MakeKey('K', 45)); // '5' -> 屌
    KeyAction mid_comma = kp.ProcessKeyDown(MakeKey(0xBC, 46, ','));
    CHECK(mid_comma.eaten && mid_comma.clear_composition);
    CHECK(mid_comma.commit_text == L"屌\uFF0C"); // 屌，
    CHECK(kp.GetCandidateMode() == CandidateMode::Hidden);

    // Shifted punctuation ('?') mid-composition also auto-commits #1 + appends '？'.
    kp.ProcessKeyDown(MakeKey('K', 47));
    KeyEvent qmark = MakeKey(0xBF, 48, '?');
    qmark.shift_down = true;
    KeyAction mid_q = kp.ProcessKeyDown(qmark);
    CHECK(mid_q.eaten && mid_q.clear_composition && mid_q.commit_text == L"屌\uFF1F"); // 屌？

    // Trigger prediction again, verify Space dismisses & passes through!
    kp.ProcessKeyDown(MakeKey('K', 50));
    kp.ProcessKeyDown(MakeKey('1', 60));
    CHECK(kp.GetCandidateMode() == CandidateMode::Prediction);
    KeyAction sp = kp.ProcessKeyDown(MakeKey(0x20, 70));
    CHECK(!sp.eaten && kp.GetCandidateMode() == CandidateMode::Hidden);
}

} // namespace

int main() {
    TestDefaultGridAndFullStrokeNoTruncation();
    TestSelectionPaginationEnterEsc();
    TestSafeShiftTapToggleAndGamingSprintHold();
    TestShortcutsNeverEaten();
    TestCustomKeyRemapping();
    TestPunctuationAndPairedQuotes();
    TestChainedNextWordPrediction();

    std::printf("test_key_processor: %d checks, %d failed\n", g_tests_run, g_tests_failed);
    return g_tests_failed == 0 ? 0 : 1;
}
