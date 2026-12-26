#include "../src/engine/stroke_engine.h"
#include "../src/common/utf_util.h"

#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using hkstroke::Candidate;
using hkstroke::StrokeEngine;
using hkstroke::Utf8ToWide;
using hkstroke::WideToUtf8;

namespace {

int g_failures = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::printf("[FAIL] %s\n", msg);
        ++g_failures;
    } else {
        std::printf("[PASS] %s\n", msg);
    }
}

bool ContainsText(const std::vector<Candidate>& cands, const std::wstring& target) {
    for (const auto& c : cands) {
        if (c.text == target) return true;
    }
    return false;
}

double Percentile(std::vector<double> vals, double p) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    size_t idx = static_cast<size_t>(p * static_cast<double>(vals.size() - 1));
    return vals[idx];
}

void PrintTop(const char* label, const std::vector<Candidate>& cands, size_t n = 8) {
    std::printf("  %s:", label);
    for (size_t i = 0; i < std::min(n, cands.size()); ++i) {
        std::string u8 = WideToUtf8(cands[i].text);
        std::printf(" %s%s(%u)", u8.c_str(), cands[i].is_exact ? "*" : "", cands[i].score);
    }
    std::printf("\n");
}

std::wstring GetExeDir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return L".";
        if (n < buf.size() - 1) {
            buf.resize(n);
            size_t slash = buf.find_last_of(L"\\/");
            return (slash == std::wstring::npos) ? L"." : buf.substr(0, slash);
        }
        buf.resize(buf.size() * 2);
    }
}

bool FileExistsW(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring ResolveDictPath(int argc, char** argv) {
    if (argc >= 2 && argv[1][0] != '\0') return Utf8ToWide(argv[1]);
    std::wstring exe_dir = GetExeDir();
    std::wstring direct = exe_dir + L"\\dict\\hk_stroke.bin";
    if (FileExistsW(direct)) return direct;
    size_t slash = exe_dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        std::wstring parent = exe_dir.substr(0, slash) + L"\\dict\\hk_stroke.bin";
        if (FileExistsW(parent)) return parent;
    }
    return L"dict\\hk_stroke.bin";
}

std::wstring GetTempUserDictPath() {
    wchar_t tmp[MAX_PATH] = {};
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = (n > 0 && n < MAX_PATH) ? std::wstring(tmp) : L".\\";
    return dir + L"hkstroke_test_user_dict_" + std::to_wstring(GetCurrentProcessId()) + L".json";
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);

    std::wstring dict_path = ResolveDictPath(argc, argv);
    StrokeEngine engine;

    auto t0 = std::chrono::steady_clock::now();
    bool loaded = engine.LoadDictionary(dict_path);
    auto t1 = std::chrono::steady_clock::now();
    double load_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    std::printf("=== HKStrokeIME Engine Test ===\n");
    std::printf("LoadDictionary: %s in %.2f ms\n", loaded ? "OK" : "FAILED", load_ms);
    Check(loaded, "Dictionary loaded successfully");
    Check(load_ms < 50.0, "Dictionary load time < 50 ms");
    if (!loaded) return 1;

    auto stats = engine.GetStats();
    std::printf("Stats: entries=%u nodes=%u pred_keys=%u pred_items=%u\n",
                stats.entry_count, stats.trie_node_count, stats.pred_key_count, stats.pred_item_count);
    Check(stats.entry_count > 100000, "Entry count > 100,000");
    Check(stats.pred_key_count > 50000, "Prediction keys > 50,000");

    // 1. Exact + prefix full-stroke lookup
    std::printf("\n-- Exact & Prefix Lookups --\n");
    auto c1 = engine.QueryStrokes("1");
    PrintTop("1", c1);
    Check(!c1.empty() && c1[0].is_exact, "'1' returns exact match first");
    bool no_tangut_khitan = true;
    for (const auto& c : c1) {
        if (c.text.size() == 2 && c.text[0] >= 0xD800 && c.text[0] <= 0xDBFF) {
            uint32_t cp = 0x10000u + (((c.text[0] - 0xD800u) << 10) | (c.text[1] - 0xDC00u));
            if (cp >= 0x17000u && cp <= 0x18DFFu) no_tangut_khitan = false;
        }
    }
    Check(no_tangut_khitan, "'1' contains NO Tangut/Khitan non-Han characters");

    // Verify obscure radical/Ext-B exact matches don't crowd out HK prefixes on short codes
    auto c44 = engine.QueryStrokes("44");
    PrintTop("44", c44);
    Check(!c44.empty() && c44[0].score >= 500, "'44' #1 is a common HK char, not obscure exact");
    auto c25 = engine.QueryStrokes("25");
    PrintTop("25", c25);
    Check(ContainsText(std::vector<Candidate>(c25.begin(), c25.begin() + std::min<size_t>(9, c25.size())), L"\u5514"),
          "'25' top-9 includes HK #1 prefix 唔");
    auto c5 = engine.QueryStrokes("5");
    PrintTop("5", c5);
    auto c245 = engine.QueryStrokes("245");
    PrintTop("245", c245);
    Check(!ContainsText(std::vector<Candidate>(c245.begin(), c245.begin() + std::min<size_t>(9, c245.size())), L"\u95E8"),
          "'245' top-9 does NOT include Simplified-only 门");
    auto c541 = engine.QueryStrokes("541");
    Check(!ContainsText(std::vector<Candidate>(c541.begin(), c541.begin() + std::min<size_t>(9, c541.size())), L"\u4E60"),
          "'541' top-9 does NOT include Simplified-only 习");
    auto c_ao = engine.QueryStrokes("25151");
    Check(ContainsText(c_ao, L"\u51F9"), "HK alternate '25151' matches 凹");
    auto c_ju = engine.QueryStrokes("1512");
    Check(ContainsText(c_ju, L"\u5DE8"), "HK alternate '1512' matches 巨");
    auto c_chen = engine.QueryStrokes("125125");
    PrintTop("125125 (臣)", c_chen);
    Check(!c_chen.empty() && c_chen[0].text == L"\u81E3" && c_chen[0].is_exact,
          "6-stroke 臣 ranks #1 [exact] on '125125'");
    auto c_gong = engine.QueryStrokes("12153");
    Check(ContainsText(std::vector<Candidate>(c_gong.begin(), c_gong.begin() + std::min<size_t>(5, c_gong.size())), L"\u529F"),
          "5-stroke 功 ranks in top-5 [exact] on '12153'");
    auto c_chi = engine.QueryStrokes("5134");
    Check(ContainsText(std::vector<Candidate>(c_chi.begin(), c_chi.begin() + std::min<size_t>(5, c_chi.size())), L"\u5C3A"),
          "4-stroke 尺 ranks in top-5 [exact] on '5134'");

    auto c12 = engine.QueryStrokes("12");
    PrintTop("12", c12);
    Check(!c12.empty(), "'12' returns candidates");

    auto c_wo = engine.QueryStrokes("3121534"); // 我 (HK standard)
    PrintTop("3121534 (我)", c_wo);
    Check(ContainsText(c_wo, L"\u6211"), "Full stroke '3121534' matches 我");

    // 2. HK Cantonese variant stroke orders
    std::printf("\n-- HK Variant Stroke Orders --\n");
    auto c_mou1 = engine.QueryStrokes("1325"); // 冇 primary
    auto c_mou2 = engine.QueryStrokes("1352"); // 冇 HK alternate
    auto c_mou3 = engine.QueryStrokes("1335"); // 冇 CNS alternate
    PrintTop("1325 (冇)", c_mou1);
    PrintTop("1352 (冇 alt)", c_mou2);
    Check(ContainsText(c_mou1, L"\u5187"), "'1325' matches 冇");
    Check(ContainsText(c_mou2, L"\u5187"), "'1352' (HK alt) matches 冇");
    Check(ContainsText(c_mou3, L"\u5187"), "'1335' (CNS alt) matches 冇");

    auto c_bi1 = engine.QueryStrokes("45434"); // 必 HK EDB
    auto c_bi2 = engine.QueryStrokes("43544"); // 必 mainland
    Check(ContainsText(c_bi1, L"\u5FC5") && ContainsText(c_bi2, L"\u5FC5"),
          "Both HK EDB '45434' and mainland '43544' match 必");

    auto c_xin1 = engine.QueryStrokes("4544");
    auto c_xin2 = engine.QueryStrokes("3544");
    Check(ContainsText(c_xin1, L"\u5FC3") && ContainsText(c_xin2, L"\u5FC3"),
          "Both '4544' and alternate '3544' match 心");

    // 3. NO 3+3 truncation check (>6-stroke chars require/accept full stroke sequence)
    std::printf("\n-- Full-Stroke Only (NO 3+3 Truncation) --\n");
    auto c_m_full = engine.QueryStrokes("2511251251"); // 唔 (10 strokes)
    PrintTop("2511251251 (唔)", c_m_full);
    Check(ContainsText(c_m_full, L"\u5514") && c_m_full[0].is_exact,
          "10-stroke 唔 matches exact full stroke '2511251251'");

    auto c_keoi_full = engine.QueryStrokes("3212511"); // 佢 (7 strokes)
    PrintTop("3212511 (佢)", c_keoi_full);
    Check(ContainsText(c_keoi_full, L"\u4F62"), "7-stroke 佢 matches full stroke '3212511'");

    auto c_diu_full = engine.QueryStrokes("513251252"); // 屌 (9 strokes)
    PrintTop("513251252 (屌)", c_diu_full);
    Check(ContainsText(c_diu_full, L"\u5C4C"), "9-stroke 屌 matches full stroke '513251252'");

    // Confirm 3+3 code does NOT falsely report exact match for 10-stroke 唔
    auto c_33 = engine.QueryStrokes("251251"); // 頭三尾三 of 唔
    bool false_exact = false;
    for (const auto& c : c_33) {
        if (c.text == L"\u5514" && c.is_exact) false_exact = true;
    }
    Check(!false_exact, "NO 3+3 rule: '251251' is NOT an exact match for 10-stroke 唔");

    // CJK Extension B HK profanity full-stroke lookup
    auto c_extb = engine.QueryStrokes("25112511534"); // 𨳒 (11 strokes)
    PrintTop("25112511534 (𨳒)", c_extb);
    Check(ContainsText(c_extb, Utf8ToWide("\xF0\xA8\xB3\x92")),
          "CJK Ext-B profanity 𨳒 matches full stroke '25112511534'");

    // 4. Wildcard lookups
    std::printf("\n-- Wildcard Lookups --\n");
    auto w1 = engine.QueryStrokes("1*3");
    PrintTop("1*3", w1);
    Check(!w1.empty(), "Wildcard '1*3' returns candidates");

    auto w3 = engine.QueryStrokes("***");
    PrintTop("***", w3);
    Check(!w3.empty(), "Wildcard '***' returns candidates");

    auto w5 = engine.QueryStrokes("*****");
    PrintTop("*****", w5);
    Check(!w5.empty(), "Wildcard '*****' returns candidates");

    // 5. No 出碼 hints in candidate text
    bool clean_text = true;
    for (const auto& c : c1) {
        for (wchar_t ch : c.text) {
            if (ch == L'(' || ch == L'[' || ch == L'1' || ch == L'2') {
                clean_text = false;
            }
        }
    }
    Check(clean_text, "Candidate text contains NO 出碼 hints");

    // 6. Unfiltered HK Cantonese slang & profanity prediction chains
    std::printf("\n-- HK Slang & Profanity Prediction Chains --\n");
    struct PredTest { const char* ctx; const char* expect; };
    PredTest tests[] = {
        { "屌", "你老母" },
        { "屌", "你" },
        { "屌", "爆" },
        { "仆", "街" },
        { "冚", "家鏟" },
        { "戇", "鳩" },
        { "黐", "線" },
        { "黐", "孖筋" },
        { "唔", "係" },
        { "唔", "該" },
        { "冇", "問題" },
        { "冇", "所謂" },
        { "佢", "哋" },
        { "我", "哋" },
        { "你", "哋" },
        { "收", "皮" },
        { "吹", "水" },
        { "搞", "掂" },
        { "點", "解" },
        { "屌你", "老母" },
        { "頂你", "個肺" },
        { "吹", "得漲" },
        { "搵", "到" },
        { "。", "我" },
        { "？", "你" },
    };
    for (const auto& t : tests) {
        auto preds = engine.QueryPredictions(Utf8ToWide(t.ctx), 20);
        bool found = ContainsText(preds, Utf8ToWide(t.expect));
        char msg[128];
        std::snprintf(msg, sizeof(msg), "Pred '%s' -> '%s'", t.ctx, t.expect);
        Check(found, msg);
    }

    // 7. Latency benchmark (mean & p99 < 1.0 ms)
    std::printf("\n-- Latency Benchmarks --\n");
    const std::vector<std::string> queries = {
        "1", "12", "123", "1325", "3121534", "2511251251",
        "1*3", "***", "*****", "25*1*5"
    };
    std::vector<double> lat_ms;
    lat_ms.reserve(queries.size() * 100);
    for (int iter = 0; iter < 100; ++iter) {
        for (const auto& q : queries) {
            auto s0 = std::chrono::steady_clock::now();
            volatile size_t n = engine.QueryStrokes(q, 36).size();
            (void)n;
            auto s1 = std::chrono::steady_clock::now();
            lat_ms.push_back(std::chrono::duration<double, std::milli>(s1 - s0).count());
        }
    }
    double sum = 0.0;
    for (double v : lat_ms) sum += v;
    double mean = sum / static_cast<double>(lat_ms.size());
    double p99 = Percentile(lat_ms, 0.99);
    std::printf("  Stroke query (n=%zu): mean=%.4f ms, p99=%.4f ms\n", lat_ms.size(), mean, p99);
    Check(mean < 1.0 && p99 < 1.0, "Stroke query mean & p99 latency < 1.0 ms");

    // Dedicated wildcard '*****' latency
    std::vector<double> w5_lat;
    for (int iter = 0; iter < 50; ++iter) {
        auto s0 = std::chrono::steady_clock::now();
        volatile size_t n = engine.QueryStrokes("*****", 36).size();
        (void)n;
        auto s1 = std::chrono::steady_clock::now();
        w5_lat.push_back(std::chrono::duration<double, std::milli>(s1 - s0).count());
    }
    double w5_p99 = Percentile(w5_lat, 0.99);
    std::printf("  Wildcard '*****' p99=%.4f ms\n", w5_p99);
    Check(w5_p99 < 1.0, "Wildcard '*****' p99 < 1.0 ms");

    // Prediction latency
    std::vector<double> p_lat;
    const std::vector<std::wstring> p_ctxs = {
        Utf8ToWide("屌"), Utf8ToWide("唔"), Utf8ToWide("冇"), Utf8ToWide("屌你"), Utf8ToWide("唔好意")
    };
    for (int iter = 0; iter < 100; ++iter) {
        for (const auto& ctx : p_ctxs) {
            auto s0 = std::chrono::steady_clock::now();
            volatile size_t n = engine.QueryPredictions(ctx, 27).size();
            (void)n;
            auto s1 = std::chrono::steady_clock::now();
            p_lat.push_back(std::chrono::duration<double, std::milli>(s1 - s0).count());
        }
    }
    double p_sum = 0.0;
    for (double v : p_lat) p_sum += v;
    double p_mean = p_sum / static_cast<double>(p_lat.size());
    double p_p99 = Percentile(p_lat, 0.99);
    std::printf("  Prediction query (n=%zu): mean=%.4f ms, p99=%.4f ms\n", p_lat.size(), p_mean, p_p99);
    Check(p_mean < 1.0 && p_p99 < 1.0, "Prediction query mean & p99 latency < 1.0 ms");

    // 8. User learning boost + JSON save/reload persistence
    std::printf("\n-- User Learning & Persistence --\n");
    std::wstring tmp_user = GetTempUserDictPath();
    engine.ClearUserDict();
    engine.ClearContext();
    engine.RecordCommit(Utf8ToWide("屌"), "513251252", true);
    for (int i = 0; i < 6; ++i) {
        engine.ClearContext();
        engine.RecordCommit(Utf8ToWide("屌"), "513251252", true);
        engine.RecordCommit(Utf8ToWide("爆佢老母"), "", true);
    }
    Check(engine.IsUserDictDirty(), "IsUserDictDirty() true after commits");

    auto learned_preds = engine.QueryPredictions(Utf8ToWide("屌"), 10);
    PrintTop("屌 (after learn)", learned_preds, 5);
    Check(!learned_preds.empty() && learned_preds[0].text == Utf8ToWide("爆佢老母") && learned_preds[0].is_user_boosted,
          "Learned phrase rises to #1 with is_user_boosted=true");

    bool saved = engine.SaveUserDict(tmp_user);
    Check(saved, "SaveUserDict atomic write succeeded");
    Check(!engine.IsUserDictDirty(), "IsUserDictDirty() cleared after save");

    StrokeEngine engine2;
    engine2.LoadDictionary(dict_path);
    bool reloaded = engine2.LoadUserDict(tmp_user);
    Check(reloaded, "LoadUserDict succeeded on fresh engine");
    auto reloaded_preds = engine2.QueryPredictions(Utf8ToWide("屌"), 10);
    Check(!reloaded_preds.empty() && reloaded_preds[0].text == Utf8ToWide("爆佢老母"),
          "Reloaded user dict preserves learned ranking");
    DeleteFileW(tmp_user.c_str());

    std::printf("\n=== SUMMARY: %d failure(s) ===\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
