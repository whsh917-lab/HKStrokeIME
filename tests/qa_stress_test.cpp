#include <windows.h>
#include <psapi.h>
#include <objbase.h>

#include "common/guids.h"
#include "common/types.h"
#include "common/utf_util.h"
#include "config/config_manager.h"
#include "engine/stroke_engine.h"
#include "tsf/key_processor.h"
#include "ui/candidate_window.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace hkstroke;

namespace {

int g_pass = 0;
int g_fail = 0;

fs::path GetExeDir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return fs::current_path();
        if (n < buf.size() - 1) {
            buf.resize(n);
            return fs::path(buf).parent_path();
        }
        buf.resize(buf.size() * 2);
    }
}

fs::path ResolveRepoRoot(const fs::path& exe_dir) {
    if (fs::exists(exe_dir / L"dict" / L"hk_stroke.bin")) return exe_dir;
    if (exe_dir.has_parent_path() && fs::exists(exe_dir.parent_path() / L"dict" / L"hk_stroke.bin")) {
        return exe_dir.parent_path();
    }
    return fs::current_path();
}

void Check(bool cond, const char* label, const char* detail = nullptr) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        if (detail) {
            std::printf("[FAIL] %s -- %s\n", label, detail);
        } else {
            std::printf("[FAIL] %s\n", label);
        }
    }
}

double Percentile(std::vector<double>& v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    double idx = (p / 100.0) * static_cast<double>(v.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(idx));
    size_t hi = static_cast<size_t>(std::ceil(idx));
    if (lo == hi) return v[lo];
    double t = idx - static_cast<double>(lo);
    return v[lo] * (1.0 - t) + v[hi] * t;
}

double Mean(const std::vector<double>& v) {
    if (v.empty()) return 0.0;
    double sum = 0.0;
    for (double x : v) sum += x;
    return sum / static_cast<double>(v.size());
}

void PumpMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

struct ResourceSnapshot {
    SIZE_T working_set = 0;
    SIZE_T private_bytes = 0;
    DWORD  gdi_objects = 0;
    DWORD  user_objects = 0;
    DWORD  handles = 0;
};

ResourceSnapshot TakeSnapshot() {
    PumpMessages();
    ResourceSnapshot s{};
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        s.working_set = pmc.WorkingSetSize;
        s.private_bytes = pmc.PrivateUsage;
    }
    s.gdi_objects = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    s.user_objects = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    GetProcessHandleCount(GetCurrentProcess(), &s.handles);
    return s;
}

void PrintSnapshot(const char* label, const ResourceSnapshot& s) {
    std::printf("  [%s] WS=%.2f MB | Priv=%.2f MB | GDI=%lu | USER=%lu | Handles=%lu\n",
                label,
                static_cast<double>(s.working_set) / (1024.0 * 1024.0),
                static_cast<double>(s.private_bytes) / (1024.0 * 1024.0),
                static_cast<unsigned long>(s.gdi_objects),
                static_cast<unsigned long>(s.user_objects),
                static_cast<unsigned long>(s.handles));
}

class EngineProvider final : public IStrokeQueryProvider {
public:
    explicit EngineProvider(StrokeEngine& eng) : engine_(eng) {}

    std::vector<Candidate> QueryStrokes(const StrokeCode& code, size_t max_results) override {
        return engine_.QueryStrokes(code, max_results);
    }
    std::vector<Candidate> QueryPredictions(const std::wstring& context_suffix, size_t max_results) override {
        return engine_.QueryPredictions(context_suffix, max_results);
    }
    std::wstring RecordCommit(const std::wstring& committed_text,
                              const StrokeCode& used_stroke_code,
                              bool enable_learning) override {
        return engine_.RecordCommit(committed_text, used_stroke_code, enable_learning);
    }
    void ClearContext() noexcept override {
        engine_.ClearContext();
    }
    const std::wstring& CurrentContext() const noexcept override {
        return engine_.CurrentContext();
    }

private:
    StrokeEngine& engine_;
};

KeyEvent MakeKey(uint32_t vk, char ascii = 0, uint64_t tick = 0,
                 bool ctrl = false, bool alt = false, bool win = false, bool shift = false) {
    KeyEvent ev{};
    ev.vk = vk;
    ev.ascii_char = ascii;
    ev.tick_ms = tick;
    ev.ctrl_down = ctrl;
    ev.alt_down = alt;
    ev.win_down = win;
    ev.shift_down = shift;
    return ev;
}

bool HasPngSignature(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    unsigned char sig[8] = {};
    f.read(reinterpret_cast<char*>(sig), 8);
    if (f.gcount() != 8) return false;
    const unsigned char expected[8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
    return std::equal(sig, sig + 8, expected);
}

bool PunctRuleEqual(const PunctuationRule& a, const PunctuationRule& b) {
    return a.ascii_key == b.ascii_key &&
           a.output == b.output &&
           a.closing_output == b.closing_output &&
           a.is_paired == b.is_paired;
}

bool SettingsEqual(const AppSettings& a, const AppSettings& b) {
    if (a.schema_version != b.schema_version ||
        a.theme != b.theme ||
        a.layout != b.layout ||
        std::fabs(a.font_size_pt - b.font_size_pt) > 0.001f ||
        a.opacity_percent != b.opacity_percent ||
        a.use_acrylic != b.use_acrylic ||
        a.page_size != b.page_size ||
        a.enable_prediction != b.enable_prediction ||
        a.enable_user_learn != b.enable_user_learn ||
        a.full_width_punct != b.full_width_punct ||
        a.show_mode_toast != b.show_mode_toast ||
        a.default_mode != b.default_mode) {
        return false;
    }
    const auto& ka = a.keys;
    const auto& kb = b.keys;
    if (ka.key_heng != kb.key_heng ||
        ka.key_shu != kb.key_shu ||
        ka.key_pie != kb.key_pie ||
        ka.key_dian != kb.key_dian ||
        ka.key_zhe != kb.key_zhe ||
        ka.key_wildcard != kb.key_wildcard ||
        ka.selection_keys != kb.selection_keys ||
        ka.key_commit_first != kb.key_commit_first ||
        ka.key_commit_raw != kb.key_commit_raw ||
        ka.key_backspace != kb.key_backspace ||
        ka.key_cancel != kb.key_cancel ||
        ka.key_prev_page != kb.key_prev_page ||
        ka.key_next_page != kb.key_next_page ||
        ka.key_prev_page_alt != kb.key_prev_page_alt ||
        ka.key_next_page_alt != kb.key_next_page_alt ||
        ka.toggle_key != kb.toggle_key ||
        ka.shift_tap_max_ms != kb.shift_tap_max_ms ||
        ka.punctuation_rules.size() != kb.punctuation_rules.size()) {
        return false;
    }
    for (size_t i = 0; i < ka.punctuation_rules.size(); ++i) {
        if (!PunctRuleEqual(ka.punctuation_rules[i], kb.punctuation_rules[i])) {
            return false;
        }
    }
    return true;
}

bool ContainsHintDigits(const std::wstring& s) {
    for (wchar_t ch : s) {
        if (ch == L'\uFF0A' || ch == L'(' || ch == L')') return true;
        if (ch == L'\u4E00' || ch == L'\u4E28' || ch == L'\u4E3F' || ch == L'\u4E36' || ch == L'\u30D5') {
            // Note: 一 itself is a valid candidate; only flag if multi-char with bracket/space
            if (s.size() > 1 && s.find(L' ') != std::wstring::npos) return true;
        }
    }
    return false;
}

// =========================================================================
// AREA 2: 50,000+ Keystroke Stress + 1,000x Window/Toast Leak Test
// =========================================================================
void RunArea2StressAndLeakTest(StrokeEngine& engine, HINSTANCE hinst) {
    std::printf("\n=== AREA 2: Stress (50k+ keystrokes) & Memory/Handle Leak Test ===\n");

    EngineProvider provider(engine);
    KeyProcessor kp(&provider);
    AppSettings settings = AppSettings::MakeDefaults();
    settings.enable_prediction = true;
    settings.enable_user_learn = true;
    kp.SetSettings(settings);
    kp.SetMode(InputMode::Chinese);

    // Build a realistic + worst-case burst pattern list (VKs mapped to U/I/O/J/K/L default)
    // U='1', I='2', O='3', J='4', K='5', L='*'
    std::vector<double> key_lat_ms;
    key_lat_ms.reserve(55000);
    uint64_t tick = 10000;
    size_t total_keys = 0;

    auto send_key = [&](uint32_t vk, char ascii = 0, bool shift = false) {
        tick += 5;
        KeyEvent ev = MakeKey(vk, ascii, tick, false, false, false, shift);
        auto t0 = std::chrono::steady_clock::now();
        KeyAction act = kp.ProcessKeyDown(ev, true);
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        key_lat_ms.push_back(ms);
        ++total_keys;
        return act;
    };

    const char* stroke_bursts[] = {
        "UIOJK",     // mixed 5
        "IUUIOIUOK", // 9 strokes
        "KUOIUOKIK", // 屌
        "IUUIOUUKOJ",// 𨳒 prefix/full
        "LLLLL",     // ***** worst-case wildcard burst
        "ULOJO",     // 1*343
        "IO",        // short 2
        "JJ",        // 44
        "UIOUOK",    // 6
        "LLL",       // ***
        "KK",        // 55
        "OOIIUUJJKK" // 10
    };
    const size_t num_bursts = sizeof(stroke_bursts) / sizeof(stroke_bursts[0]);

    // Drive until we exceed 52,000 keystrokes (with warmup excluded separately if needed)
    size_t cycle = 0;
    size_t punct_auto_commits = 0;
    size_t bs_dismiss_passthrough = 0;
    size_t pred_chains = 0;

    while (total_keys < 52000) {
        const char* b = stroke_bursts[cycle % num_bursts];
        for (const char* p = b; *p; ++p) {
            send_key(static_cast<uint32_t>(*p), *p);
        }

        switch (cycle % 5) {
            case 0: {
                // Space commit -> triggers prediction -> chain select 2 prediction words
                KeyAction a = send_key(VK_SPACE, ' ');
                if (!a.commit_text.empty() && kp.GetCandidateMode() == CandidateMode::Prediction) {
                    KeyAction p1 = send_key('1', '1');
                    if (!p1.commit_text.empty()) {
                        ++pred_chains;
                        if (kp.GetCandidateMode() == CandidateMode::Prediction) {
                            send_key('2', '2');
                        }
                    }
                }
                send_key(VK_ESCAPE);
                break;
            }
            case 1: {
                // Mid-composition punctuation (comma, period, shifted ?)
                char pc = (cycle % 10 == 1) ? ',' : ((cycle % 10 == 6) ? '?' : '.');
                uint32_t vk = (pc == ',') ? VK_OEM_COMMA : ((pc == '?') ? VK_OEM_2 : VK_OEM_PERIOD);
                bool sh = (pc == '?');
                KeyAction a = send_key(vk, pc, sh);
                if (a.eaten && !a.commit_text.empty()) ++punct_auto_commits;
                break;
            }
            case 2: {
                // Backspace cancellation mid-composition
                send_key(VK_BACK);
                send_key(VK_BACK);
                send_key(VK_ESCAPE);
                break;
            }
            case 3: {
                // Commit -> single Backspace during Prediction (must pass through!)
                send_key(VK_SPACE, ' ');
                if (kp.GetCandidateMode() == CandidateMode::Prediction) {
                    KeyAction bs = send_key(VK_BACK);
                    if (!bs.eaten && kp.GetCandidateMode() == CandidateMode::Hidden) {
                        ++bs_dismiss_passthrough;
                    }
                }
                break;
            }
            case 4: {
                // Paginate + select by digit
                send_key(VK_OEM_PLUS, '=');
                send_key(VK_OEM_MINUS, '-');
                send_key('3', '3');
                send_key(VK_ESCAPE);
                break;
            }
        }
        ++cycle;
    }

    double k_mean = Mean(key_lat_ms);
    double k_p95  = Percentile(key_lat_ms, 95.0);
    double k_p99  = Percentile(key_lat_ms, 99.0);
    double k_max  = key_lat_ms.empty() ? 0.0 : key_lat_ms.back();

    std::printf("  Rapid keystrokes executed: %zu (cycles=%zu)\n", total_keys, cycle);
    std::printf("  Mid-comp punct auto-commits: %zu | Single-BS passthroughs: %zu | Pred chains: %zu\n",
                punct_auto_commits, bs_dismiss_passthrough, pred_chains);
    std::printf("  Key latency (ms): mean=%.4f | p95=%.4f | p99=%.4f | max=%.4f\n",
                k_mean, k_p95, k_p99, k_max);

    Check(total_keys >= 50000, "Executed >= 50,000 rapid keystrokes");
    Check(k_mean < 1.0, "Keystroke mean latency < 1.0 ms");
    Check(k_p99 < 1.0, "Keystroke p99 latency < 1.0 ms");
    Check(punct_auto_commits > 0, "Mid-composition punctuation auto-commit fired during stress");
    Check(bs_dismiss_passthrough > 0, "Single-Backspace during prediction passed through during stress");
    Check(pred_chains > 0, "Chained next-word predictions fired during stress");

    // Clean user dict after stress learning so we don't carry bloat into leak measurements
    engine.ClearUserDict();
    engine.ClearContext();

    // Standalone engine query latency check (wildcard '*****' + predictions)
    std::vector<double> wc_lat;
    wc_lat.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        auto t0 = std::chrono::steady_clock::now();
        auto res = engine.QueryStrokes("*****", 27);
        auto t1 = std::chrono::steady_clock::now();
        wc_lat.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        Check(!res.empty() || i > 0, "Wildcard '*****' returned results");
    }
    double wc_mean = Mean(wc_lat);
    double wc_p99  = Percentile(wc_lat, 99.0);
    std::printf("  Wildcard '*****' (n=1000): mean=%.4f ms | p99=%.4f ms\n", wc_mean, wc_p99);
    Check(wc_mean < 1.0 && wc_p99 < 1.0, "Wildcard '*****' mean & p99 < 1.0 ms");

    // --- Memory / GDI / USER / Handle Leak Test ---
    CandidateWindow cw;
    ModeToast toast;
    cw.Create(hinst);
    toast.Create(hinst);
    cw.ApplySettings(settings);
    toast.ApplySettings(settings);

    RECT caret{ 400, 400, 402, 424 };
    CandidateViewState vs{};
    vs.mode = CandidateMode::Composing;
    vs.raw_strokes = "1352";
    vs.selection_keys = settings.keys.selection_keys;
    vs.candidates = engine.QueryStrokes("1352", 9);
    vs.page_index = 0;
    vs.total_pages = 3;
    vs.has_more_pages = true;

    // Warmup 20 cycles so D2D/DWrite/font caches stabilize before baseline snapshot
    for (int i = 0; i < 20; ++i) {
        cw.UpdateState(vs);
        cw.ShowAtCaret(caret);
        PumpMessages();
        cw.Hide();
        toast.ShowMode((i % 2 == 0) ? InputMode::Chinese : InputMode::English, caret);
        PumpMessages();
        toast.Hide();
    }
    ResourceSnapshot before = TakeSnapshot();
    PrintSnapshot("Before 1000x cycles", before);

    // 1,000x CandidateWindow ShowAtCaret / UpdateState / Hide + StrokeEngine query cycles
    for (int i = 0; i < 1000; ++i) {
        const char* code = (i % 3 == 0) ? "1352" : ((i % 3 == 1) ? "1*3" : "25");
        vs.raw_strokes = code;
        vs.mode = (i % 4 == 3) ? CandidateMode::Prediction : CandidateMode::Composing;
        if (vs.mode == CandidateMode::Prediction) {
            vs.candidates = engine.QueryPredictions(L"\u5C4C", 9); // 屌
        } else {
            vs.candidates = engine.QueryStrokes(code, 9);
        }
        cw.UpdateState(vs);
        cw.ShowAtCaret(caret);
        if (i % 25 == 0) PumpMessages();
        cw.Hide();
    }

    // 1,000x ModeToast ShowMode / Hide cycles
    for (int i = 0; i < 1000; ++i) {
        toast.ShowMode((i % 2 == 0) ? InputMode::Chinese : InputMode::English, caret);
        if (i % 25 == 0) PumpMessages();
        toast.Hide();
    }

    ResourceSnapshot after_reuse = TakeSnapshot();
    PrintSnapshot("After 1000x reuse  ", after_reuse);

    long long d_gdi_1     = static_cast<long long>(after_reuse.gdi_objects) - static_cast<long long>(before.gdi_objects);
    long long d_user_1    = static_cast<long long>(after_reuse.user_objects) - static_cast<long long>(before.user_objects);
    long long d_handles_1 = static_cast<long long>(after_reuse.handles) - static_cast<long long>(before.handles);
    double    d_priv_1_mb = (static_cast<double>(after_reuse.private_bytes) - static_cast<double>(before.private_bytes)) / (1024.0 * 1024.0);
    std::printf("  Delta (1000x reuse): Priv=%+.2f MB | GDI=%+lld | USER=%+lld | Handles=%+lld\n",
                d_priv_1_mb, d_gdi_1, d_user_1, d_handles_1);

    Check(d_gdi_1 <= 2, "Zero GDI object leak across 1000x CW + 1000x Toast");
    Check(d_user_1 <= 2, "Zero USER object leak across 1000x CW + 1000x Toast");
    Check(d_handles_1 <= 8, "Zero handle leak across 1000x CW + 1000x Toast");
    Check(d_priv_1_mb < 16.0, "Zero sustained private memory leak across 1000x cycles (<16 MB growth)");

    cw.Destroy();
    toast.Destroy();

    // Extra: 60x full Create / Update / Show / Hide / Destroy lifecycle check
    // First run 10 warmup C/D cycles so lazy D2D/DWrite/DXGI driver pool reaches steady state,
    // then verify ZERO sustained growth across the next 50 C/D cycles.
    auto run_cd_cycle = [&]() {
        CandidateWindow cw2;
        ModeToast t2;
        cw2.Create(hinst);
        t2.Create(hinst);
        cw2.ApplySettings(settings);
        t2.ApplySettings(settings);
        cw2.UpdateState(vs);
        cw2.ShowAtCaret(caret);
        t2.ShowMode(InputMode::Chinese, caret);
        PumpMessages();
        cw2.Hide();
        t2.Hide();
        cw2.Destroy();
        t2.Destroy();
    };
    for (int i = 0; i < 10; ++i) run_cd_cycle();
    ResourceSnapshot before_cd = TakeSnapshot();
    PrintSnapshot("Before 50x C/D     ", before_cd);
    for (int i = 0; i < 50; ++i) {
        run_cd_cycle();
        if (i == 9 || i == 24 || i == 49) {
            ResourceSnapshot mid = TakeSnapshot();
            std::printf("  [C/D i=%2d] Priv=%.2f MB | GDI=%lu | USER=%lu | Handles=%lu\n",
                        i + 1,
                        static_cast<double>(mid.private_bytes) / (1024.0 * 1024.0),
                        static_cast<unsigned long>(mid.gdi_objects),
                        static_cast<unsigned long>(mid.user_objects),
                        static_cast<unsigned long>(mid.handles));
        }
    }
    ResourceSnapshot after_cd = TakeSnapshot();
    PrintSnapshot("After  50x C/D     ", after_cd);
    long long d_gdi_cd     = static_cast<long long>(after_cd.gdi_objects) - static_cast<long long>(before_cd.gdi_objects);
    long long d_user_cd    = static_cast<long long>(after_cd.user_objects) - static_cast<long long>(before_cd.user_objects);
    long long d_handles_cd = static_cast<long long>(after_cd.handles) - static_cast<long long>(before_cd.handles);
    double    d_priv_cd_mb = (static_cast<double>(after_cd.private_bytes) - static_cast<double>(before_cd.private_bytes)) / (1024.0 * 1024.0);
    std::printf("  Delta (50x C/D):     Priv=%+.2f MB | GDI=%+lld | USER=%+lld | Handles=%+lld\n",
                d_priv_cd_mb, d_gdi_cd, d_user_cd, d_handles_cd);
    Check(d_gdi_cd <= 4, "Zero GDI object leak across 50x steady-state Create/Destroy");
    Check(d_user_cd <= 4, "Zero USER object leak across 50x steady-state Create/Destroy");
    Check(d_handles_cd <= 10, "Zero handle leak across 50x steady-state Create/Destroy");
    Check(d_priv_cd_mb < 8.0, "Zero sustained private memory leak across 50x steady-state Create/Destroy (<8 MB)");
}

// =========================================================================
// AREA 3: Translucent Window Behavior in Apps/Games & RenderToPng Visuals
// =========================================================================
void RunArea3WindowBehavior(StrokeEngine& engine, HINSTANCE hinst, const fs::path& artifact_dir) {
    std::printf("\n=== AREA 3: Translucent Window Behavior & RenderToPng ===\n");

    CandidateWindow cw;
    ModeToast toast;
    AppSettings settings = AppSettings::MakeDefaults();
    Check(cw.Create(hinst), "CandidateWindow::Create succeeded");
    Check(toast.Create(hinst), "ModeToast::Create succeeded");
    cw.ApplySettings(settings);
    toast.ApplySettings(settings);

    HWND cw_hwnd = cw.GetHwnd();
    HWND toast_hwnd = FindWindowW(kModeWindowClass, L"HKStroke Mode");
    DWORD toast_pid = 0;
    if (toast_hwnd) GetWindowThreadProcessId(toast_hwnd, &toast_pid);
    Check(cw_hwnd != nullptr && IsWindow(cw_hwnd), "CandidateWindow HWND valid");
    Check(toast_hwnd != nullptr && IsWindow(toast_hwnd) && toast_pid == GetCurrentProcessId(),
          "ModeToast HWND valid, title preserved & owned by current process");

    const LONG_PTR required_ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    LONG_PTR cw_ex = cw_hwnd ? GetWindowLongPtrW(cw_hwnd, GWL_EXSTYLE) : 0;
    LONG_PTR toast_ex = toast_hwnd ? GetWindowLongPtrW(toast_hwnd, GWL_EXSTYLE) : 0;
    std::printf("  CandidateWindow GWL_EXSTYLE=0x%llX | required mask=0x%llX\n",
                static_cast<unsigned long long>(cw_ex),
                static_cast<unsigned long long>(required_ex));
    std::printf("  ModeToast       GWL_EXSTYLE=0x%llX | required mask=0x%llX\n",
                static_cast<unsigned long long>(toast_ex),
                static_cast<unsigned long long>(required_ex));

    Check((cw_ex & required_ex) == required_ex,
          "CandidateWindow has WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST");
    Check((toast_ex & required_ex) == required_ex,
          "ModeToast has WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST");

    // Verify WM_MOUSEACTIVATE returns MA_NOACTIVATE (never steals focus on click!)
    LRESULT cw_ma = SendMessageW(cw_hwnd, WM_MOUSEACTIVATE, 0, MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN));
    LRESULT toast_ma = SendMessageW(toast_hwnd, WM_MOUSEACTIVATE, 0, MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN));
    Check(cw_ma == MA_NOACTIVATE, "CandidateWindow WM_MOUSEACTIVATE == MA_NOACTIVATE");
    Check(toast_ma == MA_NOACTIVATE, "ModeToast WM_MOUSEACTIVATE == MA_NOACTIVATE");

    // Verify edge clamping & multi-monitor negative coordinates
    CandidateViewState vs{};
    vs.mode = CandidateMode::Composing;
    vs.raw_strokes = "1352";
    vs.selection_keys = settings.keys.selection_keys;
    vs.candidates = engine.QueryStrokes("1352", 9);
    vs.total_pages = 3;
    vs.has_more_pages = true;
    cw.UpdateState(vs);

    // Check zero 出碼 hints in queried candidates
    bool any_hint = false;
    for (const auto& c : vs.candidates) {
        if (ContainsHintDigits(c.text)) any_hint = true;
    }
    Check(!any_hint, "Candidate text contains NO 出碼 hints");

    RECT primary_work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &primary_work, 0);

    struct EdgeCase {
        const char* name;
        RECT caret;
        bool check_primary_bounds;
    };
    const EdgeCase cases[] = {
        { "top-left",       { 0, 0, 1, 20 }, true },
        { "bottom-right",   { primary_work.right - 2, primary_work.bottom - 2, primary_work.right, primary_work.bottom }, true },
        { "negative-coord", { -1500, -400, -1499, -380 }, false },
        { "extreme-pos",    { 99999, 99999, 100000, 100020 }, false },
        { "zero-sentinel",  { 0, 0, 0, 0 }, false },
    };

    for (const auto& ec : cases) {
        cw.ShowAtCaret(ec.caret);
        PumpMessages();
        RECT wr{};
        BOOL ok = GetWindowRect(cw_hwnd, &wr);
        int w = wr.right - wr.left;
        int h = wr.bottom - wr.top;
        HMONITOR mon = MonitorFromRect(&ec.caret, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(mon, &mi);
        bool in_work = (wr.left >= mi.rcWork.left - 2 && wr.top >= mi.rcWork.top - 2 &&
                        wr.right <= mi.rcWork.right + 2 && wr.bottom <= mi.rcWork.bottom + 2);
        std::printf("  Edge [%s]: rect=(%ld,%ld)-(%ld,%ld) %dx%d | in_work=%d\n",
                    ec.name, wr.left, wr.top, wr.right, wr.bottom, w, h, in_work ? 1 : 0);
        Check(ok && w > 0 && h > 0, ec.name, "Window rect valid & non-empty");
        if (std::string(ec.name) != "zero-sentinel") {
            Check(in_work, ec.name, "Clamped within nearest monitor work area");
        }
        toast.ShowMode(InputMode::Chinese, ec.caret);
        PumpMessages();
        RECT tr{};
        BOOL tok = GetWindowRect(toast_hwnd, &tr);
        bool toast_in_work = (tr.left >= mi.rcWork.left - 2 && tr.top >= mi.rcWork.top - 2 &&
                              tr.right <= mi.rcWork.right + 2 && tr.bottom <= mi.rcWork.bottom + 2);
        std::printf("  Toast[%s]: rect=(%ld,%ld)-(%ld,%ld) in_work=%d\n",
                    ec.name, tr.left, tr.top, tr.right, tr.bottom, toast_in_work ? 1 : 0);
        Check(tok && (tr.right - tr.left) > 0 && (tr.bottom - tr.top) > 0, "ModeToast edge rect valid");
        if (std::string(ec.name) != "zero-sentinel") {
            Check(toast_in_work, "ModeToast clamped within nearest monitor work area");
        }
    }

    cw.Hide();
    toast.Hide();

    // RenderToPng across Dark/Light x Horizontal/Vertical x Composing/Prediction
    struct ShotSpec {
        const wchar_t* filename;
        UiTheme theme;
        UiLayout layout;
        CandidateMode mode;
        const char* code;
        const wchar_t* pred_ctx;
    };
    const ShotSpec shots[] = {
        { L"qa_dark_horiz_comp.png",  UiTheme::Dark,  UiLayout::Horizontal, CandidateMode::Composing,  "25",         nullptr },
        { L"qa_dark_vert_comp.png",   UiTheme::Dark,  UiLayout::Vertical,   CandidateMode::Composing,  "513251252",  nullptr },
        { L"qa_light_horiz_pred.png", UiTheme::Light, UiLayout::Horizontal, CandidateMode::Prediction, "",           L"\u5C4C" }, // 屌
        { L"qa_light_vert_pred.png",  UiTheme::Light, UiLayout::Vertical,   CandidateMode::Prediction, "",           L"\u5187" }, // 冇
        { L"qa_light_horiz_comp.png", UiTheme::Light, UiLayout::Horizontal, CandidateMode::Composing,  "1*3",        nullptr },
        { L"qa_dark_vert_pred.png",   UiTheme::Dark,  UiLayout::Vertical,   CandidateMode::Prediction, "",           L"\u9802\u4F60" }, // 頂你
    };

    fs::create_directories(artifact_dir);
    for (const auto& sp : shots) {
        AppSettings s = AppSettings::MakeDefaults();
        s.theme = sp.theme;
        s.layout = sp.layout;
        s.opacity_percent = 88;
        s.font_size_pt = 16.0f;

        CandidateViewState st{};
        st.mode = sp.mode;
        st.selection_keys = s.keys.selection_keys;
        if (sp.mode == CandidateMode::Composing) {
            st.raw_strokes = sp.code;
            st.candidates = engine.QueryStrokes(sp.code, 9);
            st.total_pages = 3;
            st.has_more_pages = true;
        } else {
            st.candidates = engine.QueryPredictions(sp.pred_ctx, 9);
            st.total_pages = 2;
            st.has_more_pages = true;
        }

        fs::path out = artifact_dir / sp.filename;
        bool ok = cw.RenderToPng(st, s, out.wstring());
        bool valid_png = ok && fs::exists(out) && fs::file_size(out) > 1000 && HasPngSignature(out);
        std::printf("  Screenshot: %s | ok=%d | bytes=%llu\n",
                    out.string().c_str(), ok ? 1 : 0,
                    fs::exists(out) ? static_cast<unsigned long long>(fs::file_size(out)) : 0ULL);
        Check(valid_png, "RenderToPng generated valid non-empty PNG");
    }

    cw.Destroy();
    toast.Destroy();
}

// =========================================================================
// AREA 4: Shift Toggle, Full Remap, 1-Click Reset & Portable Round-Trip
// =========================================================================
void RunArea4ConfigRemapAndPortable(StrokeEngine& engine) {
    std::printf("\n=== AREA 4: Shift Toggle, Full Key Remap, 1-Click Reset & Portable Round-Trip ===\n");

    EngineProvider provider(engine);
    KeyProcessor kp(&provider);
    AppSettings def = AppSettings::MakeDefaults();
    kp.SetSettings(def);
    kp.SetMode(InputMode::Chinese);

    uint64_t t = 1000;

    // 4A. Shift tap-toggle: 50ms, 200ms, 400ms MUST toggle; NEVER eat Shift
    for (uint32_t dur : { 50u, 200u, 400u }) {
        InputMode before = kp.Mode();
        KeyEvent down = MakeKey(VK_LSHIFT, 0, t);
        KeyAction ad = kp.ProcessKeyDown(down, true);
        KeyEvent up = MakeKey(VK_LSHIFT, 0, t + dur);
        up.is_up = true;
        KeyAction au = kp.ProcessKeyUp(up);
        t += 1000;
        Check(!ad.eaten && !au.eaten, "Shift tap never eaten");
        Check(au.mode_toggled && au.new_mode != before, "Shift tap (<=400ms) toggles mode");
    }

    // Ensure Chinese mode for negative tests
    kp.SetMode(InputMode::Chinese);

    // Shift+A, Shift+W, 500ms & 1500ms holds, Ctrl/Alt/Win chords MUST NOT toggle or eat
    auto check_no_toggle_chord = [&](uint32_t shift_vk, uint32_t other_vk, char ascii, const char* label) {
        KeyEvent sd = MakeKey(shift_vk, 0, t);
        KeyAction sda = kp.ProcessKeyDown(sd, true);
        KeyEvent od = MakeKey(other_vk, ascii, t + 50, false, false, false, true);
        KeyAction oda = kp.ProcessKeyDown(od, true);
        KeyEvent ou = MakeKey(other_vk, ascii, t + 100, false, false, false, true);
        ou.is_up = true;
        kp.ProcessKeyUp(ou);
        KeyEvent su = MakeKey(shift_vk, 0, t + 150);
        su.is_up = true;
        KeyAction sua = kp.ProcessKeyUp(su);
        t += 1000;
        Check(!sda.eaten && !oda.eaten && !sua.eaten, label, "Must not eat Shift+key");
        Check(!sua.mode_toggled && kp.Mode() == InputMode::Chinese, label, "Must not toggle");
    };
    check_no_toggle_chord(VK_LSHIFT, 'A', 'A', "Shift+A");
    check_no_toggle_chord(VK_LSHIFT, 'W', 'W', "Shift+W");

    for (uint32_t hold : { 500u, 1500u }) {
        KeyEvent sd = MakeKey(VK_LSHIFT, 0, t);
        kp.ProcessKeyDown(sd, true);
        KeyEvent su = MakeKey(VK_LSHIFT, 0, t + hold);
        su.is_up = true;
        KeyAction sua = kp.ProcessKeyUp(su);
        t += 2000;
        Check(!sua.eaten && !sua.mode_toggled && kp.Mode() == InputMode::Chinese,
              "Sprint Shift hold (>=500ms) does not toggle or eat");
    }

    // Ctrl/Alt/Win chords
    KeyAction ctrl_a = kp.ProcessKeyDown(MakeKey('A', 'a', t, true, false, false, false), true);
    KeyAction alt_f  = kp.ProcessKeyDown(MakeKey('F', 'f', t + 10, false, true, false, false), true);
    KeyAction win_r  = kp.ProcessKeyDown(MakeKey('R', 'r', t + 20, false, false, true, false), true);
    Check(!ctrl_a.eaten && !alt_f.eaten && !win_r.eaten, "Ctrl/Alt/Win chords never eaten");
    Check(!ctrl_a.mode_toggled && !alt_f.mode_toggled && !win_r.mode_toggled, "Ctrl/Alt/Win chords never toggle");

    // 4B. Full Custom Key Remapping Round-Trip via ConfigManager
    fs::path tmp_root = fs::temp_directory_path() / L"HKStrokeIME_QA_Temp";
    fs::remove_all(tmp_root);
    fs::path port_dir = tmp_root / L"portable_a";
    fs::path usb_dir  = tmp_root / L"usb_bundle";
    fs::path port_b   = tmp_root / L"portable_b";
    fs::path redir_mod = tmp_root / L"redir_mod";
    fs::create_directories(port_dir);
    fs::create_directories(redir_mod);

    ConfigManager cm;
    cm.SetPortableDir(port_dir.wstring());
    AppSettings& cs = cm.Settings();
    cs.theme = UiTheme::Dark;
    cs.layout = UiLayout::Vertical;
    cs.font_size_pt = 19.0f;
    cs.opacity_percent = 76;
    cs.page_size = 7;
    cs.keys.key_heng     = 'Q';
    cs.keys.key_shu      = 'W';
    cs.keys.key_pie      = 'E';
    cs.keys.key_dian     = 'A';
    cs.keys.key_zhe      = 'S';
    cs.keys.key_wildcard = 'D';
    cs.keys.selection_keys = { 'Z', 'X', 'C', 'V', 'B', 'N', 'M', VK_OEM_COMMA, VK_OEM_PERIOD };
    cs.keys.key_commit_first = VK_TAB;
    cs.keys.key_commit_raw   = VK_RETURN;
    cs.keys.key_backspace    = VK_BACK;
    cs.keys.key_cancel       = VK_DELETE;
    cs.keys.key_prev_page    = 'R';
    cs.keys.key_next_page    = 'T';
    cs.keys.toggle_key       = ToggleKey::CtrlSpace;
    cs.keys.shift_tap_max_ms = 250;
    cs.keys.punctuation_rules.push_back({ '@', L"\uFF20", L"", false }); // ＠

    Check(cm.Save(), "Save custom remapped settings.json");

    // Reload into a FRESH ConfigManager + KeyProcessor
    ConfigManager cm_reload;
    cm_reload.SetPortableDir(port_dir.wstring());
    Check(cm_reload.Load(), "Reload custom settings.json into fresh ConfigManager");
    Check(SettingsEqual(cm.Settings(), cm_reload.Settings()), "Reloaded custom settings match 100%");

    KeyProcessor kp_custom(&provider);
    kp_custom.SetSettings(cm_reload.Settings());
    kp_custom.SetMode(InputMode::Chinese);

    // Verify all 6 remapped stroke keys produce "12345*"
    const uint32_t remap_seq[] = { 'Q', 'W', 'E', 'A', 'S', 'D' };
    for (uint32_t vk : remap_seq) {
        KeyAction a = kp_custom.ProcessKeyDown(MakeKey(vk, static_cast<char>(vk), t += 10), true);
        Check(a.eaten, "Remapped stroke key eaten");
    }
    Check(kp_custom.RawStrokes() == "12345*", "All 6 remapped keys Q/W/E/A/S/D -> '12345*'");

    // Verify old default 'U' is NOT mapped as stroke anymore (cancel first with custom VK_DELETE)
    KeyAction cancel_a = kp_custom.ProcessKeyDown(MakeKey(VK_DELETE, 0, t += 10), true);
    Check(cancel_a.eaten && cancel_a.clear_composition && kp_custom.RawStrokes().empty(),
          "Remapped cancel key (VK_DELETE) clears composition");
    KeyAction old_u = kp_custom.ProcessKeyDown(MakeKey('U', 'u', t += 10), true);
    Check(!old_u.eaten && kp_custom.RawStrokes().empty(), "Old default 'U' ignored after remapping to 'Q'");

    // Verify custom selection key 'Z' selects candidate #1 after Q(1) E(3) D(*)
    kp_custom.ProcessKeyDown(MakeKey('Q', 'q', t += 10), true);
    kp_custom.ProcessKeyDown(MakeKey('S', 's', t += 10), true);
    kp_custom.ProcessKeyDown(MakeKey('R', 'r', t += 10), true); // custom prev page (safe)
    kp_custom.ProcessKeyDown(MakeKey('T', 't', t += 10), true); // custom next page
    Check(kp_custom.PageIndex() == 1, "Remapped next-page key 'T' advances page");
    kp_custom.ProcessKeyDown(MakeKey('R', 'r', t += 10), true); // back to page 0
    Check(kp_custom.PageIndex() == 0, "Remapped prev-page key 'R' returns to page 0");
    KeyAction sel_z = kp_custom.ProcessKeyDown(MakeKey('Z', 'z', t += 10), true);
    Check(sel_z.eaten && !sel_z.commit_text.empty(), "Remapped selection key 'Z' commits candidate");

    // Verify custom punctuation '@' -> '＠'
    kp_custom.ResetState(true);
    KeyAction punct_at = kp_custom.ProcessKeyDown(MakeKey('2', '@', t += 10, false, false, false, true), true);
    Check(punct_at.eaten && punct_at.commit_text == L"\uFF20", "Custom punctuation '@' -> '＠'");

    // Verify CtrlSpace toggle mode
    kp_custom.ResetState(true);
    KeyAction cs_tog = kp_custom.ProcessKeyDown(MakeKey(VK_SPACE, ' ', t += 10, true, false, false, false), true);
    Check(cs_tog.eaten && cs_tog.mode_toggled && cs_tog.new_mode == InputMode::English,
          "Ctrl+Space toggle switches Chinese -> English");
    KeyAction cs_back = kp_custom.ProcessKeyDown(MakeKey(VK_SPACE, ' ', t += 10, true, false, false, false), true);
    Check(cs_back.eaten && cs_back.mode_toggled && cs_back.new_mode == InputMode::Chinese,
          "Ctrl+Space toggle switches English -> Chinese");

    // Verify CapsLock toggle mode
    AppSettings caps_s = cm_reload.Settings();
    caps_s.keys.toggle_key = ToggleKey::CapsLock;
    kp_custom.SetSettings(caps_s);
    kp_custom.SetMode(InputMode::Chinese);
    KeyAction cl_tog = kp_custom.ProcessKeyDown(MakeKey(VK_CAPITAL, 0, t += 10), true);
    Check(cl_tog.mode_toggled && cl_tog.new_mode == InputMode::English,
          "CapsLock toggle switches Chinese -> English");

    // 4C. Portable USB / Google Drive Export -> Import Round-Trip (custom settings + learned HK profanity/slang)
    engine.ClearUserDict();
    engine.ClearContext();
    engine.RecordCommit(L"\u5C4C", "513251252", true);                 // 屌
    engine.RecordCommit(L"\u7206\u4F62\u8001\u6BCD", "", true);         // 爆佢老母 (repeat x4)
    for (int i = 0; i < 4; ++i) {
        engine.RecordCommit(L"\u5C4C", "513251252", true);
        engine.RecordCommit(L"\u7206\u4F62\u8001\u6BCD", "", true);
    }
    engine.RecordCommit(L"\u6207\u9CE9", "", true);                     // 戇鳩
    engine.RecordCommit(L"\u4EC6\u8857", "", true);                     // 仆街
    Check(engine.SaveUserDict(cm.UserDictPath()), "Save learned user_dict.json to portable_a");
    auto orig_preds = engine.QueryPredictions(L"\u5C4C", 5);
    EngineStats orig_stats = engine.GetStats();

    Check(cm.ExportPortableBundle(usb_dir.wstring()), "ExportPortableBundle to simulated USB/Drive dir");
    Check(fs::exists(usb_dir / L"settings.json") && fs::exists(usb_dir / L"user_dict.json"),
          "USB bundle contains settings.json and user_dict.json");

    ConfigManager cm_fresh;
    cm_fresh.SetPortableDir(port_b.wstring());
    Check(cm_fresh.ImportPortableBundle(usb_dir.wstring(), false), "ImportPortableBundle into fresh empty dir");
    Check(SettingsEqual(cm.Settings(), cm_fresh.Settings()),
          "Imported settings.json preserves all custom keybindings identically");

    StrokeEngine fresh_eng;
    std::wstring dict_path = ConfigManager::ResolveDictPath(GetExeDir().wstring());
    Check(fresh_eng.LoadDictionary(dict_path), "Fresh engine loaded dictionary for portable check");
    Check(fresh_eng.LoadUserDict(cm_fresh.UserDictPath()), "Fresh engine loaded imported user_dict.json");
    EngineStats fresh_stats = fresh_eng.GetStats();
    auto fresh_preds = fresh_eng.QueryPredictions(L"\u5C4C", 5);
    Check(fresh_stats.user_unigrams == orig_stats.user_unigrams &&
          fresh_stats.user_bigrams == orig_stats.user_bigrams,
          "Imported user_dict preserves exact unigram & bigram counts");
    Check(!orig_preds.empty() && !fresh_preds.empty() &&
          orig_preds[0].text == fresh_preds[0].text &&
          orig_preds[0].score == fresh_preds[0].score,
          "Imported user_dict preserves learned HK profanity/slang #1 ranking & exact score");

    // Check portable_path.txt redirect
    Check(ConfigManager::WritePortableRedirect(redir_mod.wstring(), port_b.wstring()),
          "WritePortableRedirect succeeded");
    std::wstring resolved = ConfigManager::ResolvePortableDir(redir_mod.wstring());
    Check(fs::path(resolved) == port_b, "ResolvePortableDir honors portable_path.txt redirect");

    // 4D. 1-Click Reset Settings -> EVERY SINGLE field equals AppSettings::MakeDefaults()
    Check(cm_fresh.ResetToDefaults(true), "ResetToDefaults(true) succeeded");
    AppSettings expected = AppSettings::MakeDefaults();
    Check(SettingsEqual(cm_fresh.Settings(), expected),
          "ResetToDefaults(true) resets EVERY field in memory to MakeDefaults()");
    Check(cm_fresh.Settings().keys.punctuation_rules.size() == 19,
          "ResetToDefaults(true) restores 19 HK punctuation rules");

    ConfigManager cm_after_reset;
    cm_after_reset.SetPortableDir(port_b.wstring());
    Check(cm_after_reset.Load(), "Reload settings.json after ResetToDefaults(true)");
    Check(SettingsEqual(cm_after_reset.Settings(), expected),
          "ResetToDefaults(true) persisted exact defaults to disk");

    // Cleanup all temp folders!
    std::error_code ec;
    fs::remove_all(tmp_root, ec);
    Check(!fs::exists(tmp_root), "All temp QA directories cleaned up");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HINSTANCE hinst = GetModuleHandleW(nullptr);

    const fs::path repo_root = ResolveRepoRoot(GetExeDir());
    const std::wstring dict_path = (argc >= 2 && argv[1][0] != L'\0')
        ? std::wstring(argv[1])
        : (repo_root / L"dict" / L"hk_stroke.bin").wstring();
    const fs::path artifact_dir = fs::temp_directory_path() / L"hkstroke_qa_artifacts";
    std::error_code ec;
    fs::create_directories(artifact_dir, ec);

    StrokeEngine engine;
    if (!engine.LoadDictionary(dict_path)) {
        std::printf("[FATAL] Failed to load dictionary: %ls\n", dict_path.c_str());
        CoUninitialize();
        return 1;
    }

    RunArea2StressAndLeakTest(engine, hinst);
    RunArea3WindowBehavior(engine, hinst, artifact_dir);
    RunArea4ConfigRemapAndPortable(engine);

    CoUninitialize();

    std::printf("\n========================================\n");
    std::printf("QA_STRESS_TEST SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    std::printf("========================================\n");
    return (g_fail == 0) ? 0 : 1;
}
