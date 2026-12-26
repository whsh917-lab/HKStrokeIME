#include "../src/common/types.h"
#include "../src/common/utf_util.h"
#include "../src/config/config_manager.h"
#include "../src/engine/stroke_engine.h"
#include "../src/tsf/key_processor.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using hkstroke::AppSettings;
using hkstroke::Candidate;
using hkstroke::CandidateMode;
using hkstroke::ConfigManager;
using hkstroke::InputMode;
using hkstroke::IStrokeQueryProvider;
using hkstroke::KeyAction;
using hkstroke::KeyEvent;
using hkstroke::KeyProcessor;
using hkstroke::StrokeCode;
using hkstroke::StrokeEngine;
using hkstroke::ToggleKey;
using hkstroke::Utf8ToWide;
using hkstroke::WideToUtf8;

namespace {

// ============================================================================
// Constants & Helpers
// ============================================================================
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

std::wstring ResolveProjectRoot(int argc, char** argv) {
    if (argc >= 2 && argv[1][0] != '\0') return Utf8ToWide(argv[1]);
    std::wstring exe_dir = GetExeDir();
    if (FileExistsW(exe_dir + L"\\dict\\hk_stroke.bin")) return exe_dir;
    size_t slash = exe_dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        std::wstring parent = exe_dir.substr(0, slash);
        if (FileExistsW(parent + L"\\dict\\hk_stroke.bin")) return parent;
    }
    return L".";
}

std::wstring GetTempUserDictPath() {
    wchar_t tmp[MAX_PATH] = {};
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = (n > 0 && n < MAX_PATH) ? std::wstring(tmp) : L".\\";
    return dir + L"hkstroke_typist_user_dict_" + std::to_wstring(GetCurrentProcessId()) + L".json";
}

struct LatencyStats {
    std::vector<double> samples_ms;
    void Add(double ms) { samples_ms.push_back(ms); }
    double Mean() const {
        if (samples_ms.empty()) return 0.0;
        double sum = 0.0;
        for (double v : samples_ms) sum += v;
        return sum / static_cast<double>(samples_ms.size());
    }
    double Pct(double p) const {
        if (samples_ms.empty()) return 0.0;
        std::vector<double> tmp = samples_ms;
        std::sort(tmp.begin(), tmp.end());
        size_t idx = static_cast<size_t>(std::clamp(p, 0.0, 1.0) * static_cast<double>(tmp.size() - 1));
        return tmp[idx];
    }
    double Max() const {
        if (samples_ms.empty()) return 0.0;
        return *std::max_element(samples_ms.begin(), samples_ms.end());
    }
};

// Surrogate-safe UTF-16 codepoint splitter.
std::vector<std::wstring> SplitCodePoints(const std::wstring& s) {
    std::vector<std::wstring> out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t ch = s[i];
        if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < s.size()) {
            wchar_t lo = s[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                out.push_back(s.substr(i, 2));
                ++i;
                continue;
            }
        }
        out.push_back(s.substr(i, 1));
    }
    return out;
}

uint32_t FirstCodePoint(const std::wstring& cp) {
    if (cp.empty()) return 0;
    if (cp.size() >= 2 && cp[0] >= 0xD800 && cp[0] <= 0xDBFF &&
        cp[1] >= 0xDC00 && cp[1] <= 0xDFFF) {
        return 0x10000u + ((static_cast<uint32_t>(cp[0]) - 0xD800u) << 10) +
               (static_cast<uint32_t>(cp[1]) - 0xDC00u);
    }
    return static_cast<uint32_t>(cp[0]);
}

bool IsHanCodePoint(uint32_t u) {
    return (u >= 0x3400 && u <= 0x4DBF) ||   // Ext-A
           (u >= 0x4E00 && u <= 0x9FFF) ||   // Unified
           (u >= 0xF900 && u <= 0xFAFF) ||   // Compat
           (u >= 0x20000 && u <= 0x2A6DF) || // Ext-B
           (u >= 0x2A700 && u <= 0x2EBEF) || // Ext-C..F
           (u >= 0x30000 && u <= 0x323AF) || // Ext-G..H
           (u >= 0x2EBF0 && u <= 0x2EE5F) || // Ext-I
           (u >= 0x323B0 && u <= 0x3347F);   // Ext-J
}

bool IsAsciiLetter(uint32_t u) {
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
}

bool IsAsciiDigit(uint32_t u) {
    return (u >= '0' && u <= '9');
}

bool IsAsciiTokenChar(uint32_t u) {
    return IsAsciiLetter(u) || IsAsciiDigit(u) || u == '-' || u == '\'';
}

bool ContainsChuMaHint(const std::wstring& s) {
    // Detect obvious leaked stroke-code hints like "(1234)", "[一丨]", or "一丨丿" appended to candidates.
    // Do NOT flag real HK phrases that contain digits like "2046" or "51區".
    int stroke_glyph_run = 0;
    for (wchar_t ch : s) {
        if (ch == L'一' || ch == L'丨' || ch == L'丿' || ch == L'丶' || ch == L'フ' || ch == L'＊') {
            ++stroke_glyph_run;
        } else {
            stroke_glyph_run = 0;
        }
        if (stroke_glyph_run >= 2) return true;
        if (ch == L'(' || ch == L')' || ch == L'[' || ch == L']') return true;
    }
    return false;
}

uint32_t StrokeDigitToVk(char d, const AppSettings& settings) {
    switch (d) {
        case '1': return settings.keys.key_heng;
        case '2': return settings.keys.key_shu;
        case '3': return settings.keys.key_pie;
        case '4': return settings.keys.key_dian;
        case '5': return settings.keys.key_zhe;
        case '*': return settings.keys.key_wildcard;
        default:  return 0;
    }
}

struct AsciiVkInfo {
    uint32_t vk = 0;
    bool shift = false;
};

AsciiVkInfo AsciiToVk(char ch) {
    if (ch >= 'a' && ch <= 'z') return { static_cast<uint32_t>(ch - 'a' + 'A'), false };
    if (ch >= 'A' && ch <= 'Z') return { static_cast<uint32_t>(ch), true };
    if (ch >= '0' && ch <= '9') return { static_cast<uint32_t>(ch), false };
    switch (ch) {
        case ' ':  return { VK_SPACE, false };
        case ',':  return { VK_OEM_COMMA, false };
        case '<':  return { VK_OEM_COMMA, true };
        case '.':  return { VK_OEM_PERIOD, false };
        case '>':  return { VK_OEM_PERIOD, true };
        case '/':  return { VK_OEM_2, false };
        case '?':  return { VK_OEM_2, true };
        case ';':  return { VK_OEM_1, false };
        case ':':  return { VK_OEM_1, true };
        case '\'': return { VK_OEM_7, false };
        case '"':  return { VK_OEM_7, true };
        case '[':  return { VK_OEM_4, false };
        case '{':  return { VK_OEM_4, true };
        case ']':  return { VK_OEM_6, false };
        case '}':  return { VK_OEM_6, true };
        case '\\': return { VK_OEM_5, false };
        case '|':  return { VK_OEM_5, true };
        case '-':  return { VK_OEM_MINUS, false };
        case '_':  return { VK_OEM_MINUS, true };
        case '=':  return { VK_OEM_PLUS, false };
        case '+':  return { VK_OEM_PLUS, true };
        case '`':  return { VK_OEM_3, false };
        case '~':  return { VK_OEM_3, true };
        case '!':  return { '1', true };
        case '@':  return { '2', true };
        case '#':  return { '3', true };
        case '$':  return { '4', true };
        case '%':  return { '5', true };
        case '^':  return { '6', true };
        case '&':  return { '7', true };
        case '*':  return { '8', true };
        case '(':  return { '9', true };
        case ')':  return { '0', true };
        default:   return { 0, false };
    }
}

// Map desired Chinese punctuation glyph back to ASCII key event (plus pair-order tracking)
bool MapChinesePunctToAscii(const std::wstring& cp, char& out_ascii, bool& out_is_close_quote) {
    out_is_close_quote = false;
    if (cp == L"，") { out_ascii = ','; return true; }
    if (cp == L"。") { out_ascii = '.'; return true; }
    if (cp == L"？") { out_ascii = '?'; return true; }
    if (cp == L"！") { out_ascii = '!'; return true; }
    if (cp == L"：") { out_ascii = ':'; return true; }
    if (cp == L"；") { out_ascii = ';'; return true; }
    if (cp == L"（") { out_ascii = '('; return true; }
    if (cp == L"）") { out_ascii = ')'; return true; }
    if (cp == L"「") { out_ascii = '['; return true; }
    if (cp == L"」") { out_ascii = ']'; out_is_close_quote = true; return true; }
    if (cp == L"『") { out_ascii = '{'; return true; }
    if (cp == L"』") { out_ascii = '}'; out_is_close_quote = true; return true; }
    if (cp == L"、") { out_ascii = '\\'; return true; }
    if (cp == L"《") { out_ascii = '<'; return true; }
    if (cp == L"》") { out_ascii = '>'; return true; }
    if (cp == L"～") { out_ascii = '~'; return true; }
    if (cp == L"…") { out_ascii = '^'; return true; } // note …… is 2 chars
    return false;
}

// ============================================================================
// Engine provider adapter with latency & hint-leak instrumentation
// ============================================================================
class InstrumentedProvider : public IStrokeQueryProvider {
public:
    explicit InstrumentedProvider(StrokeEngine* engine) : engine_(engine) {}

    LatencyStats stroke_query_lat;
    LatencyStats pred_query_lat;
    size_t hint_leaks = 0;
    std::vector<std::string> hint_leak_samples;

    std::vector<Candidate> QueryStrokes(const StrokeCode& code, size_t max_results) override {
        auto t0 = std::chrono::steady_clock::now();
        auto res = engine_->QueryStrokes(code, max_results);
        auto t1 = std::chrono::steady_clock::now();
        stroke_query_lat.Add(std::chrono::duration<double, std::milli>(t1 - t0).count());
        for (const auto& c : res) {
            if (ContainsChuMaHint(c.text)) {
                ++hint_leaks;
                if (hint_leak_samples.size() < 10) hint_leak_samples.push_back(WideToUtf8(c.text));
            }
        }
        return res;
    }

    std::vector<Candidate> QueryPredictions(const std::wstring& context_suffix, size_t max_results) override {
        auto t0 = std::chrono::steady_clock::now();
        auto res = engine_->QueryPredictions(context_suffix, max_results);
        auto t1 = std::chrono::steady_clock::now();
        pred_query_lat.Add(std::chrono::duration<double, std::milli>(t1 - t0).count());
        for (const auto& c : res) {
            if (ContainsChuMaHint(c.text)) {
                ++hint_leaks;
                if (hint_leak_samples.size() < 10) hint_leak_samples.push_back(WideToUtf8(c.text));
            }
        }
        return res;
    }

    std::wstring RecordCommit(const std::wstring& committed_text,
                              const StrokeCode& used_stroke_code,
                              bool enable_learning) override {
        return engine_->RecordCommit(committed_text, used_stroke_code, enable_learning);
    }

    void ClearContext() noexcept override { engine_->ClearContext(); }
    const std::wstring& CurrentContext() const noexcept override { return engine_->CurrentContext(); }

private:
    StrokeEngine* engine_;
};

// ============================================================================
// Independent HK Typist Stroke Oracle (reads data/raw/stroke.dict.yaml, NOT hk_stroke.bin!)
// ============================================================================
class HumanStrokeOracle {
public:
    bool LoadFromRimeYaml(const std::string& path) {
        std::ifstream f(path);
        if (!f.is_open()) return false;
        std::string line;
        bool in_body = false;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!in_body) {
                if (line == "...") in_body = true;
                continue;
            }
            if (line.empty() || line[0] == '#') continue;
            size_t t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            std::string ch = line.substr(0, t1);
            size_t t2 = line.find('\t', t1 + 1);
            std::string raw = (t2 == std::string::npos) ? line.substr(t1 + 1) : line.substr(t1 + 1, t2 - t1 - 1);
            std::string code;
            code.reserve(raw.size());
            bool ok = !raw.empty();
            for (char c : raw) {
                switch (c) {
                    case 'h': case '1': code.push_back('1'); break;
                    case 's': case '2': code.push_back('2'); break;
                    case 'p': case '3': code.push_back('3'); break;
                    case 'n': case '4': code.push_back('4'); break;
                    case 'z': case '5': code.push_back('5'); break;
                    default: ok = false; break;
                }
            }
            if (!ok) continue;
            std::wstring wch = Utf8ToWide(ch);
            auto& vec = codes_[wch];
            if (std::find(vec.begin(), vec.end(), code) == vec.end()) {
                vec.push_back(code);
            }
        }
        // Inject independent HK native speaker stroke knowledge for Ext-B profanity
        // that Rime-stroke omits (NOT read from hk_stroke_variants.tsv!).
        AddOverride(L"𨳒", "25112511534");  // 門 + 吊? Wait: HK commonly writes 門 (8) + 吊 (6)? Let's check real shapes separately!
        AddOverride(L"𨳒", "2511251152512"); // 門 + 吊
        AddOverride(L"𨳒", "25112511513251252"); // 門 + 屌
        AddOverride(L"𨳍", "251125111215"); // 門 + 七
        AddOverride(L"𨶙", "251125111212511"); // 門 + 𠂤/etc fallback
        AddOverride(L"𨳊", "25112511354"); // 門 + 久
        return !codes_.empty();
    }

    const std::vector<StrokeCode>* Lookup(const std::wstring& cp) const {
        auto it = codes_.find(cp);
        return (it == codes_.end()) ? nullptr : &it->second;
    }

    size_t Size() const { return codes_.size(); }

private:
    void AddOverride(const std::wstring& cp, const StrokeCode& code) {
        auto& vec = codes_[cp];
        if (std::find(vec.begin(), vec.end(), code) == vec.end()) {
            vec.push_back(code);
        }
    }
    std::unordered_map<std::wstring, std::vector<StrokeCode>> codes_;
};

// ============================================================================
// Corpora (authentic HK Traditional, unfiltered profanity, gaming callouts)
// ============================================================================
struct CorpusSpec {
    const char* id;
    const char* label;
    std::string utf8_text;
};

std::vector<CorpusSpec> BuildCorpora() {
    // Corpus A: Everyday HK WhatsApp/Signal/Discord chat, work, food, transit, weather, tech, punctuation
    std::string corpusA =
        "早晨呀！你今朝返工搭唔搭到地鐵？頭先東鐵又信號故障，我喺沙田等咗成十五分鐘先上到車，差啲遲到。"
        "唔好意思，今日個會可唔可以推遲到下晝三點？我仲改緊份報告，老細話要加返上季嘅數據同埋圖表，好快搞掂，做完即刻發電郵俾你。"
        "你晏晝想食咩？不如落樓下茶餐廳食常餐啦，我想飲杯凍檸茶少甜走冰，再叫個菠蘿油同埋沙嗲牛肉麵。佢哋啲蛋撻同埋西多士都幾正，不過今日唔好食咁多啦，好易肥。"
        "聽講今晚會打風，天文台話可能掛八號風球。如果真係黑雨或者八號，記得早啲收工返屋企，唔好喺街度周圍行，費事搭唔到的士又冇巴士返去。"
        "呢排天氣真係又濕又熱，開住冷氣都覺得好焗。你屋企部冷氣機有冇洗隔塵網？我上次洗完之後凍咗好多，電費仲平咗少少添。"
        "你幫我睇睇呢個檔案開唔開到？我頭先用電腦更新完系統之後，個軟件成日彈出嚟，仲試過藍畫面一次，真係好煩。你有冇做備份？記得擺啲重要資料上雲端呀。"
        "琴晚我哋成班同事去旺角打邊爐，之後仲去唱卡拉OK，玩到成十二點先返屋企。佢哋講起以前讀書啲嘢，笑到我個肚都痛埋。"
        "星期六有冇得閒出來飲茶傾偈？我好耐冇見過陳生同埋阿明，不如約埋佢哋一齊去銅鑼灣食點心。我想食蝦餃、燒賣、叉燒包同埋腸粉，仲要叫一壺香片。"
        "唔該晒你呀！如果冇你幫手搞掂個系統，我今日肯定要加班到凌晨。聽日我請你飲奶茶啦，你鍾意熱定凍？少甜定走甜？"
        "呢部新手機個影相質素真係冇得頂，夜景又清又唔會手震，而且舊電幾襟用，成日唔充電都仲有四成電。不過個價錢就有啲貴，諗緊買唔買好。"
        "你張八達通仲有冇錢？頭先我拍卡入閘先發現負數，要行返去增值機入錢，好彩唔係好多人排隊，如果唔係實趕唔切班車。"
        "老細尋日問起下個月個項目進度，話客戶想提前兩個星期睇示範版。我覺得呢個要求有啲離譜，不過我哋盡量配合啦，最緊要你哋設計組同程式組配合得好。"
        "「你到底係咪真係決定轉工？」佢問。「係呀，呢度人工低又要日日加班，我真係頂唔順嘞！」我答佢。『不過記得唔好同老細講得太絕，留返條後路俾自己嘛。』"
        "今日喺超級市場買嘢排隊俾錢，前面個阿姐搵咗成兩分鐘銀包都搵唔到張信用卡，後面啲人全部黑晒面，真係等到個人都忟。"
        "天氣報告話呢個禮拜都會落雨，出街記得帶遮，唔好又搞到濕晒身冷親。如果你覺得有啲唔舒服，就早啲睇醫生同埋瞓覺休息，唔好死頂呀！"
        "我哋公司隔籬新開咗間日本拉麵店，啲湯底好濃，啲叉燒又厚又腍，不過晏晝排隊要排成半個鐘。下次唔係太餓或者早少少去試下啦。"
        "啱啱收到快遞通知，我上網買嗰對波鞋已經到咗智能櫃，放工順便去拎返屋企。希望個尺碼啱着，唔啱又要寄返去換，麻煩到死。"
        "請問呢度有冇得連接無線網絡？我想下載返啲文件同埋覆幾封電郵。如果速度太慢，我就開返自己部手機個熱點算數啦。"
        "記得交租同埋水電煤呀，尋晚我先發現漏咗交電費單，差啲要俾罰款。而家乜都用自動轉賬會穩陣啲，唔使驚記漏。"
        "你知唔知邊度有好食嘅雲吞麵同埋魚蛋粉？最好唔好太遠，喺中環或者灣仔附近就最方便，我同個客傾完生意可以一齊去食。"
        "尋日搭小巴遇到個司機開得勁快，轉彎又唔減速，嚇到我抓實個扶手唔敢放。好彩最後平安落車，下次寧願行多幾步去搭巴士。"
        "阿媽話今晚煮咗老火湯同埋蒸魚，叫我早啲返屋企食飯。唔好意思呀，今晚唔同你哋去食車仔麵嘞，下次一定再約！"
        "呢份合約裡面有幾條細則寫得唔係好清楚，尤其是關於賠償同埋保密責任嗰部分。我覺得要搵律師幫手睇多一次，簽之前穩陣啲好。"
        "早晨，你幫我訂咗聽日去機場嘅的士未？我班機下晝一點起飛，最好朝早十點半出發，費事中途塞車搞到趕唔切登機。"
        "唔知點解最近成日好眼瞓，明明昨晚十二點前已經瞓覺，今朝起身都係覺得好攰。可能係工作壓力太大，放假要去行下山放鬆下。"
        "佢頭先喺群組度發咗條新聞連結，話下星期開始港鐵車費又會調整。乜嘢都加價，係份人工唔加，真係搵食艱難！"
        "你個電腦密碼係咪又忘記咗？上次先教過你點樣重設，記得唔好再寫喺張紙上面黐喺個螢幕邊啦，好危險㗎！"
        "今晚嘅節目係去睇戲定係去食甜品？我想睇嗰套新上嘅港產片，聽講劇情好緊張，仲有好多好笑嘅對白，唔會悶場喎。"
        "多謝你嘅提醒！頭先差啲唔記得寄返份表格俾人力資源部。好彩你提我一聲，如果唔係呢個月就收唔到津貼啦。"
        "你點解成日都咁夜先覆訊息嘅？係咪忙到連睇手機嘅時間都冇呀？忙完記得飲啖水同埋食返啲嘢，唔好餓親自己。"
        "呢間茶記嘅奶茶夠滑夠香，茶味又濃，真係香港先飲到呢種味道。你試下叫杯鴛鴦或者阿華田，配返份奶油多，正到爆！"
        "我哋打算下個月去台灣或者日本旅行幾日，你覺得邊度好啲？如果想食好嘢同埋行街買衫，兩個地方都好吸引，不過機票好似日本貴啲。"
        "佢話聽日會把啲樣本寄過嚟，到時我通知你落樓下接待處簽收。如果有任何損壞或者缺件，即刻影低張相俾我睇。"
        "呢個禮拜五放工之後，部門有個簡單聚餐，歡迎新嚟嘅同事。你得唔得閒參加？記得星期三之前回覆我，我要同餐廳確認人數。"
        "唔好意思阻你少少時間，我想問下呢條數係點樣計出嚟㗎？點解我計極都同你份表相差兩百幾蚊嘅？"
        "呢幾日個氣溫突然跌咗成十度，朝早出門口真係好凍，記得着多件褸同埋頸巾，唔好貪靚着咁少衫喎。"
        "原來你住喺將軍澳㗎？咁同我好近喎！下次放假可以約埋去海濱公園跑步或者踩單車，順便吹下水。"
        "呢個軟件個介面做得好靚，又簡潔又流暢，唔會好似其他程式咁卡住，用落真係好順手。如果可以再快少少就更加完美嘞。"
        "啱啱開完兩個鐘頭嘅視像會議，講到我把聲都沙埋。最慘係開完會都未有明確結論，下個禮拜又要再開一次，真係浪費時間。"
        "你買嗰本小說好唔好睇？我最近搭車冇嘢做，想搵啲書嚟睇下，打發下時間，好過成日篤住部手機睇短片。";

    // Corpus B: Authentic HK Cantonese colloquial slang & UNFILTERED profanity (zero censorship!)
    std::string corpusB =
        "屌！你搞撚錯呀？呢單嘢我講咗十萬次叫你唔好掂，你仲要喺度亂搞，而家搞到一鑊粥，你叫我點收科？"
        "𨳒你老母，呢個客真係閪到無朋友！啱啱已經幫佢改咗三次，佢仲要喺度挑骨頭，黑晒面擺款，真係想叫佢收皮。"
        "你個仆街仔，話咗今晚七點等，結果甩底又唔講聲，搞到我企喺街口吹風等咗你大半個鐘，真係中伏！"
        "冚家鏟，頭先部電腦唔記得存檔就死機，我成日做嘅嘢冇晒，真係屌那媽，火都滾埋！"
        "佢成日喺度鳩噏，啲說話一句都唔信得過。上次話帶我去食好嘢，點知伏到飛起，又貴又難食，根本係搵笨！"
        "你係咪戇鳩㗎？明知前面有差佬抄牌，你仲要喺度違例泊車，而家食咗張牛肉乾，抵你柒咗啦！"
        "嗰條撚樣真係好撚乞人憎，日日喺老細面前擦鞋卸膊，做嘢就蛇王，一到加人工就衝得最快，真係黐線！"
        "黐孖筋，今日地鐵又壞車，成班人迫喺月台度好似沙甸魚咁，頂你個肺，再唔走真係遲到俾老細屌爆。"
        "呢條𨳍頭成日扮晒醒目，其實蠢到隻豬咁，連啲基本嘢都唔識，仲要喺度撚化啲新人，正一廢柴！"
        "哇，個臭閪一開口就爆粗，唔係屌就係𨶙，成條街啲人都望住佢，佢自己仲覺得好型咁，真係柒到飛起。"
        "呢個項目已經走咗好幾次數，條友次次都話聽日俾你，結果拖足一個月。算啦，你同呢種毒撚講道理都嘥氣。"
        "佢尋晚飲醉咗酒，喺酒吧度又笑又喊，仲衝去同個陌生人含撚咁款搶枝咪唱歌，搞到我哋全場尷尬到想收爹。"
        "巴打，你問我呢間店伏唔伏？我可以好肯定同你講，超伏！啲服務差到閪面，嘢食又細碟，唔好去中伏呀。"
        "絲打話佢個前度係個世紀賤男，又食軟飯又講大話，成日同班豬朋狗友吹水吹到天咁大，真係好心醒水早啲飛咗佢啦。"
        "嗰個港女成日以為自己好撚靚，喺度發公主病，叫佢做少少嘢就黑面發脾氣，邊個頂得順呀？簡直係尻噏。"
        "師兄，呢科真係好伏呀，個教授又悶又嚴，功課多到做唔晒，考試仲要難到痴線，你下個學期千祈唔好揀！"
        "我屌你呀，佢賣嗰件貨係假貨嚟㗎，包裝印到甩色，啲質素差到好似垃圾，真係屄到冇眼睇，即刻搵佢退錢！"
        "你唔好成日喺度鳩吹啦，做人醒目啲好唔好？老細雖然表面笑笑口，其實佢睇晒你做啲乜嘢，唔好以為佢唔知啫。"
        "哎呀，頭先唔小心喺街度跣親跌咗一交，隔離啲靚女望住我笑，我即刻面都紅晒，真係柒頭到唔想出門嘞！"
        "佢兩兄弟感情好似好唔錯，平日得閒就會約出來吹水傾偈，講下波經講下女人，有時仲會互相屌下對方啲缺點。"
        "唔好理嗰啲廢青廢老嘈交啦，橫掂講極都唔會有結論，由佢哋喺網上互相爆粗算數，我哋食花生好過囉。"
        "你呢隻死仔成日玩遊戲唔溫書，考到啲咁嘅分數仲敢喺我面前講笑？再係咁我收起你部機，睇你仲點玩嘢！"
        "老細尋日叫我幫佢背黑鍋，話呢單錯唔係佢問題，真係激到我爆廠。呢種老屎忽唔走，成間公司都冇運行㗎。"
        "唔好睇佢平日斯斯文文，其實躁底起上嚟仲惡過虎，邊個踩親佢條尾就即刻俾佢屌到飛起，唔夠薑就咪去惹佢喎。"
        "好彩今日聽你勸冇買嗰隻股票，啱啱睇到佢跌咗成三成，買咗嘅朋友慘到喊，真係多得你醒水救我一命囉。"
        "佢份人最鍾意扮大袋，明明冇錢又要學人去高級餐廳打卡，轉頭就要捱杯麵過月尾，真係窮到燶仲要充大頭。"
        "喂，你頭先係咪叫我？呢度太嘈聽唔清楚呀，你講多次唔該！唔係呀嘛，佢真係打算下個月走佬去外國？"
        "乜事咁大陣仗呀？行過見到成班人圍住個阿叔鬧緊交，好似係因為有人排隊打尖，唔肯認錯仲要串嘴話人。"
        "呢間舖啲人做生意好唔老實，寫明優惠價點知去到埋單加一大堆雜費，擺明就係搵笨！以後咪鬼再幫襯啦。"
        "做咩成日扁晒嘴唔出聲啫？係咪俾同事串咗兩句唔開心呀？唔好咁上心啦，啲人鍾意講乜由佢講，開心返啲喔！"
        "𨳒，呢啲咁嘅爛片都有人吹到神作咁，我睇咗半個鐘已經頂唔順瞓着咗，真係浪費我一百蚊戲飛錢，好鳩無聊！"
        "你聽唔聽到佢啱啱講啲咩呀？居然話呢單嘢係我哋累死佢，我真係火都嚟埋！屌爆佢呢個縮沙卸膊嘅仆街！"
        "我哋呢班打工仔最慘就係冇得揀，老細話幾時加班就要幾時做，講多兩句就話你態度唔好，真係食屎大㗎啦。"
        "呢排唔知做咩黑仔到爆，前日銀包唔見咗，尋日部電話跌爆咗個Mon，今日仲俾人甩底，簡直倒霉到極點！"
        "你唔好成日係咪都話「算罷啦」，有时真係要企硬啲爭取自己權益，如果唔係啲人只會覺得你好好蝦，繼續撚你！"
        "好撚肚餓呀，快啲搞掂收工去食串魚蛋同燒賣啦，我成日未食嘢，個胃都抽緊筋囉，唔好再拖啦！"
        "屌你，𨳒，撚，𨳍，柒，𨶙，鳩，尻，閪，屄，仆街，冚家鏟，戇鳩，黐線，黐孖筋，頂你個肺，屌你老母，屌那媽，屌爆，撚樣，撚化，柒頭，柒咗，鳩噏，閪面，臭閪，收皮，收爹，含撚。"
        "吹水，傾偈，搵笨，伏咗，中伏，甩底，走數，爆粗，毒撚，廢柴，醒目，醒水，巴打，絲打，港女，老細，師兄。";

    // Corpus C: Fast HK Cantonese + English mixed gaming callouts
    std::string corpusC =
        "快啲來 mid 幫手啦，對面三個人喺度 push緊，我冇閃現又冇 ult，頂唔住㗎！ "
        "小心呀！對面打野唔見咗，應該係去下路 gank，你哋快啲撤退，唔好再貪嗰波兵線啦。 "
        "呢場我 carry 唔到呀，個輔助全程 afk 企喺泉水度，我哋四打五點打呀？算啦等十五分鐘直接投降 ff 啦。 "
        "唔好意思我啱啱有啲 lag，ping 飆到成二百幾，招技能按極都出唔到，差啲俾對面秒殺咗！ "
        "對面個中路冇閃現又冇大招，cd 仲有成四十秒，你哋有冇興趣一齊上去 dive 佢？ "
        "守點守點！唔好再單獨出去送頭啦，我哋只要 def 住高地，等我買完最後一件裝就有機會反勝。 "
        "頂住呀師兄！我仲有五秒就復活，你拉扯住對面個 tank 唔好俾佢沖過嚟打我哋嘅後排。 "
        "gg wp！呢場打得真係好撚精彩，差少少就俾佢哋偷家成功，好彩你最後一秒守住個塔！ "
        "你係咪 noob 呀？大招明明已經轉好 cd，隊友打團打到半死你仲喺野區食石頭人，真係雷隊友！ "
        "打殘咗！打殘咗！對面個輸出只剩返一絲 hp，快啲上去追擊收頭，唔好俾佢走甩返屋企補血呀！ "
        "大家記得插眼 ward 住龍坑，唔好俾對面偷偷地開 baron，如果被搶咗就真係玩完嘞。 "
        "呢波團戰我哋打得唔錯，對面個 adc 一入場就俾我秒殺咗，快啲趁佢哋唔齊人推塔 push 中路！ "
        "我哋呢邊少個開團嘅人，你要唔要揀隻硬啲嘅 tank？我就繼續打 mid 或者 jg 幫你哋帶節奏。 "
        "嘩，呢個版本真係好唔平衡，官方唔該快啲 nerf 下隻新英雄啦，佢個 burst 傷害高到黐線，根本冇得玩。 "
        "你今日啲 fps 穩唔穩定？我更新完顯卡驅動之後反而成日 drop 到四十幾，打團嗰陣卡到好似睇幻燈片咁。 "
        "對面個上單好似冇帶 tp，我哋可以喺下路開波打團，強行逼佢哋減員，贏咗呢波就直接上高地！ "
        "哎呀 mb，頭先我睇漏咗地圖，唔知對面個 supp 一直喺草叢度埋伏，累死你哋一齊俾人 gank 死咗。 "
        "nt nt！差少少就反殺到佢兩個，你操作其實已經好勁，只係我哋裝差咗少少啫，下場再贏返！ "
        "我已經叫咗團隊唔好分散，但佢哋個個都想單帶，真係好難協調。算啦，你跟住我打 roam 搵機會抓落單啦。 "
        "呢場輸咗唔緊要，下場繼續上分！不過如果再撞返頭先嗰個 troll 隊友，我一定會即刻 report 佢。 "
        "小心對面個刺客已經買齊裝，團戰記住要幫我 peel 住佢，唔好俾佢近我身，只要我生存就夠傷害！ "
        "快啲走啊！對面已經全員復活緊，唔好再貪嗰座外塔啦，如果俾佢哋包抄就團滅 gg 㗎喇！ "
        "有人見到對面個打野去邊未？頭先喺上路露咗頭之後就唔見咗，小心佢去反野或者繞後偷襲。 "
        "glhf！今日手感幾好，連贏咗三場，希望呢場都可以繼續 keep 住個狀態衝上鑽石！ "
        "對面啲技能放得太準，個輔助根本係開咗掛定係代打？我每次試圖 kite 都會俾佢控到郁唔到。 "
        "我出去攞個外賣，brb 大約兩分鐘，你哋幫我看住個房唔好開住呀，我好快返嚟！ "
        "呢個 patch 終於 buff 返我最鍾意玩嗰隻法師啦，以前對線成日俾人壓制，而家清兵快咗好多。 "
        "ty 師兄幫我讓藍！我有呢個 buff 就可以瘋狂洗線，幫上下兩路支援，我哋呢場實贏！ "
        "ez diff！講笑嘅啫，其實對面都打得唔錯，只係我哋中期配合好少少，拎晒啲小龍 drake 優勢啫。 "
        "掉分掉到我都想卸載隻驚啦，連輸五場，場場都係隊友互相屌老母唔肯合作，心態真係崩潰！ "
        "開團開團！對面個主力輸出走位失誤企得太前，我直接 flash 入去開大招控制，你哋全部跟上爆發！ "
        "佢已經 feed 到對面個劍聖起飛咗，一打三都唔會死，我哋呢場真係冇得救，早啲下場好過。"
        "救命呀！我俾三個人包夾喺龍坑後面，有冇隊友喺附近可以幫手掩護我撤退？ "
        "佢一直喺度 camp 我中路，五分鐘嚟咗四次，我仲點樣發育呀？你快啲幫我去下路打開缺口啦！ "
        "打完呢場就瞓覺嘞，聽日仲要早起返工，唔可以再打到凌晨兩點，如果你哋仲打我就先落線啦，晚安！ "
        "meta 角色真係好緊要，你揀隻冷門英點樣同對面打對線？不過最緊要係你熟練度夠高啦。 "
        "佢成日吹自己係前職業選手，但係一開波就被對面單殺兩次，真係笑死我，鳩噏唔使本。 "
        "幫手守住呢座塔，我返去補滿血量即刻 tp 返嚟，如果有機會反打就記得發信號通知我！ "
        "見到啦見到啦！佢哋全部集中喺中路草叢想偷襲，唔好過去探草，用遠程技能試探下先。 "
        "最後一波啦，push 爆佢哋個基地水晶，贏咗呢場今日就圓滿收工，大家辛苦晒！";

    return {
        { "A", "HK Daily Chat & Work", corpusA },
        { "B", "HK Colloquial Slang & Unfiltered Profanity", corpusB },
        { "C", "Fast Gaming Messages & Callouts", corpusC },
    };
}

// ============================================================================
// Typing simulation stats
// ============================================================================
struct CorpusMetrics {
    std::string id;
    std::string label;
    size_t total_chars = 0;       // Han + ASCII + Chinese punct actually processed
    size_t han_chars = 0;
    size_t missing_from_oracle = 0;
    size_t missing_from_engine = 0; // reachable by neither oracle nor wildcard!
    size_t unreachable_exact = 0;   // oracle stroke code didn't return char in exact+prefix top 90
    size_t wildcard_attempts = 0;
    size_t wildcard_rescued = 0;
    size_t keystrokes_total = 0;    // all key-downs incl. stroke, select, space, shift taps, punct
    size_t keystrokes_han = 0;      // keystrokes specifically spent committing Han chars (stroke + select + pred select)
    size_t shift_toggles = 0;
    size_t ascii_tokens = 0;

    // Accuracy after K strokes (only for Han chars typed via stroke, i.e., not predicted)
    // Bucket index: 0->1 stroke, 1->2, 2->3, 3->4, 4->5+
    size_t stroke_obs[5] = {};
    size_t top1_hits[5] = {};
    size_t top3_hits[5] = {};
    size_t top9_hits[5] = {};

    // Prediction hit rate (for Han chars when prediction bar was shown before typing any stroke)
    size_t pred_opportunities = 0;
    size_t pred_hit_top1 = 0;
    size_t pred_hit_top3 = 0;
    size_t pred_hit_top9 = 0;

    LatencyStats key_event_lat;

    std::map<std::wstring, size_t> missing_chars_map;
    std::map<std::wstring, size_t> unreachable_chars_map;
    std::map<std::wstring, std::vector<size_t>> char_kspc_map;
    std::vector<std::string> high_friction_examples;
};

struct SimulationResult {
    std::vector<CorpusMetrics> per_corpus;
    CorpusMetrics total;
    LatencyStats stroke_query_lat;
    LatencyStats pred_query_lat;
    size_t hint_leaks = 0;
    std::vector<std::string> hint_leak_samples;
};

void MergeMetrics(CorpusMetrics& dst, const CorpusMetrics& src) {
    dst.total_chars += src.total_chars;
    dst.han_chars += src.han_chars;
    dst.missing_from_oracle += src.missing_from_oracle;
    dst.missing_from_engine += src.missing_from_engine;
    dst.unreachable_exact += src.unreachable_exact;
    dst.wildcard_attempts += src.wildcard_attempts;
    dst.wildcard_rescued += src.wildcard_rescued;
    dst.keystrokes_total += src.keystrokes_total;
    dst.keystrokes_han += src.keystrokes_han;
    dst.shift_toggles += src.shift_toggles;
    dst.ascii_tokens += src.ascii_tokens;
    for (int i = 0; i < 5; ++i) {
        dst.stroke_obs[i] += src.stroke_obs[i];
        dst.top1_hits[i] += src.top1_hits[i];
        dst.top3_hits[i] += src.top3_hits[i];
        dst.top9_hits[i] += src.top9_hits[i];
    }
    dst.pred_opportunities += src.pred_opportunities;
    dst.pred_hit_top1 += src.pred_hit_top1;
    dst.pred_hit_top3 += src.pred_hit_top3;
    dst.pred_hit_top9 += src.pred_hit_top9;
    dst.key_event_lat.samples_ms.insert(
        dst.key_event_lat.samples_ms.end(),
        src.key_event_lat.samples_ms.begin(),
        src.key_event_lat.samples_ms.end());
    for (const auto& [k, v] : src.missing_chars_map) dst.missing_chars_map[k] += v;
    for (const auto& [k, v] : src.unreachable_chars_map) dst.unreachable_chars_map[k] += v;
    for (const auto& [k, v] : src.char_kspc_map) {
        auto& d = dst.char_kspc_map[k];
        d.insert(d.end(), v.begin(), v.end());
    }
}

int FindCandidateIndex(const std::vector<Candidate>& cands, const std::wstring& target) {
    for (size_t i = 0; i < cands.size(); ++i) {
        if (cands[i].text == target) return static_cast<int>(i);
    }
    return -1;
}

KeyAction SendKeyDown(KeyProcessor& kp, LatencyStats& lat, uint32_t vk, char ascii,
                      bool shift, uint64_t& tick_ms, bool is_up = false) {
    KeyEvent ev;
    ev.vk = vk;
    ev.ascii_char = ascii;
    ev.shift_down = shift;
    ev.is_up = is_up;
    ev.tick_ms = tick_ms;
    auto t0 = std::chrono::steady_clock::now();
    KeyAction a = is_up ? kp.ProcessKeyUp(ev) : kp.ProcessKeyDown(ev, true);
    auto t1 = std::chrono::steady_clock::now();
    if (!is_up) lat.Add(std::chrono::duration<double, std::milli>(t1 - t0).count());
    tick_ms += 45;
    return a;
}

void DoShiftTap(KeyProcessor& kp, LatencyStats& lat, uint64_t& tick_ms, uint64_t duration_ms = 120) {
    KeyEvent down;
    down.vk = VK_LSHIFT;
    down.shift_down = true;
    down.tick_ms = tick_ms;
    kp.ProcessKeyDown(down, true);
    tick_ms += duration_ms;
    KeyEvent up;
    up.vk = VK_LSHIFT;
    up.shift_down = false;
    up.is_up = true;
    up.tick_ms = tick_ms;
    auto t0 = std::chrono::steady_clock::now();
    kp.ProcessKeyUp(up);
    auto t1 = std::chrono::steady_clock::now();
    lat.Add(std::chrono::duration<double, std::milli>(t1 - t0).count());
    tick_ms += 30;
}

// Simulate typing a single Han character via real KeyProcessor (returns whether committed).
// Also tracks prediction hits and stroke accuracy at 1/2/3/4/5+ strokes.
bool TypeHanChar(KeyProcessor& kp,
                 const AppSettings& settings,
                 const HumanStrokeOracle& oracle,
                 const std::wstring& target_cp,
                 bool use_prediction,
                 uint64_t& tick_ms,
                 CorpusMetrics& m) {
    // 1. Check immediate iPhone-style next-word prediction if active!
    if (use_prediction && kp.GetCandidateMode() == CandidateMode::Prediction) {
        auto vs = kp.BuildViewState();
        ++m.pred_opportunities;
        int idx = FindCandidateIndex(vs.candidates, target_cp);
        if (idx >= 0) {
            if (idx == 0) ++m.pred_hit_top1;
            if (idx < 3)  ++m.pred_hit_top3;
            if (idx < 9)  ++m.pred_hit_top9;
            // Select directly from prediction bar: 1 keystroke! (Space for #1, digit key for 2..9)
            if (idx == 0) {
                SendKeyDown(kp, m.key_event_lat, settings.keys.key_commit_first, ' ', false, tick_ms);
            } else {
                uint32_t sel_vk = settings.keys.selection_keys[static_cast<size_t>(idx)];
                SendKeyDown(kp, m.key_event_lat, sel_vk, static_cast<char>(sel_vk), false, tick_ms);
            }
            m.keystrokes_total += 1;
            m.keystrokes_han += 1;
            m.char_kspc_map[target_cp].push_back(1);
            return true;
        }
    }

    // 2. Otherwise type using strokes from human oracle
    const auto* codes = oracle.Lookup(target_cp);
    if (!codes || codes->empty()) {
        ++m.missing_from_oracle;
        m.missing_chars_map[target_cp] += 1;
        return false;
    }

    // Try up to first 3 stroke orders known by the human oracle
    size_t max_tries = std::min<size_t>(codes->size(), 3);
    for (size_t try_i = 0; try_i < max_tries; ++try_i) {
        const StrokeCode& code = (*codes)[try_i];
        size_t keys_this_try = 0;
        bool committed = false;

        for (size_t si = 0; si < code.size(); ++si) {
            uint32_t vk = StrokeDigitToVk(code[si], settings);
            KeyAction a = SendKeyDown(kp, m.key_event_lat, vk, static_cast<char>(vk), false, tick_ms);
            ++keys_this_try;

            // Record Top-1/3/9 accuracy on first stroke order attempt
            int pos = FindCandidateIndex(a.view_state.candidates, target_cp);
            if (try_i == 0) {
                size_t bucket = std::min<size_t>(si, 4);
                ++m.stroke_obs[bucket];
                if (pos == 0) ++m.top1_hits[bucket];
                if (pos >= 0 && pos < 3) ++m.top3_hits[bucket];
                if (pos >= 0 && pos < 9) ++m.top9_hits[bucket];
            }

            // Like a real fast HK typist, commit immediately as soon as target appears in Top-9!
            if (pos >= 0 && pos < static_cast<int>(settings.page_size)) {
                if (pos == 0) {
                    SendKeyDown(kp, m.key_event_lat, settings.keys.key_commit_first, ' ', false, tick_ms);
                } else {
                    uint32_t sel_vk = settings.keys.selection_keys[static_cast<size_t>(pos)];
                    SendKeyDown(kp, m.key_event_lat, sel_vk, static_cast<char>(sel_vk), false, tick_ms);
                }
                ++keys_this_try;
                m.keystrokes_total += keys_this_try;
                m.keystrokes_han += keys_this_try;
                m.char_kspc_map[target_cp].push_back(keys_this_try);
                if (keys_this_try >= 8 && m.high_friction_examples.size() < 25) {
                    m.high_friction_examples.push_back(
                        WideToUtf8(target_cp) + " (code=" + code + ", keys=" + std::to_string(keys_this_try) + ")");
                }
                committed = true;
                break;
            }
        }
        if (committed) return true;

        // If full stroke code typed and target wasn't on page 1, try paginating up to 3 extra pages
        if (kp.GetCandidateMode() == CandidateMode::Composing && kp.TotalPages() > 1) {
            size_t max_pages = std::min<size_t>(kp.TotalPages(), 4);
            for (size_t p = 1; p < max_pages; ++p) {
                KeyAction pa = SendKeyDown(kp, m.key_event_lat, settings.keys.key_next_page, '=', false, tick_ms);
                ++keys_this_try;
                int pos = FindCandidateIndex(pa.view_state.candidates, target_cp);
                if (pos >= 0) {
                    if (pos == 0) {
                        SendKeyDown(kp, m.key_event_lat, settings.keys.key_commit_first, ' ', false, tick_ms);
                    } else {
                        uint32_t sel_vk = settings.keys.selection_keys[static_cast<size_t>(pos)];
                        SendKeyDown(kp, m.key_event_lat, sel_vk, static_cast<char>(sel_vk), false, tick_ms);
                    }
                    ++keys_this_try;
                    m.keystrokes_total += keys_this_try;
                    m.keystrokes_han += keys_this_try;
                    m.char_kspc_map[target_cp].push_back(keys_this_try);
                    if (m.high_friction_examples.size() < 25) {
                        m.high_friction_examples.push_back(
                            WideToUtf8(target_cp) + " (page " + std::to_string(p + 1) +
                            ", code=" + code + ", keys=" + std::to_string(keys_this_try) + ")");
                    }
                    return true;
                }
            }
        }

        // Cancel failed composition before trying next variant
        if (kp.GetCandidateMode() == CandidateMode::Composing) {
            SendKeyDown(kp, m.key_event_lat, settings.keys.key_cancel, 0, false, tick_ms);
            ++keys_this_try;
        }
        m.keystrokes_total += keys_this_try;
    }

    // 3. Last resort: real user forgets a middle stroke -> wildcard rescue ('*')!
    ++m.wildcard_attempts;
    const StrokeCode& base = (*codes)[0];
    if (base.size() >= 3) {
        StrokeCode wc = base;
        wc[wc.size() / 2] = '*';
        size_t keys_wc = 0;
        for (char d : wc) {
            uint32_t vk = StrokeDigitToVk(d, settings);
            KeyAction a = SendKeyDown(kp, m.key_event_lat, vk, static_cast<char>(vk), false, tick_ms);
            ++keys_wc;
            int pos = FindCandidateIndex(a.view_state.candidates, target_cp);
            if (pos >= 0) {
                if (pos == 0) SendKeyDown(kp, m.key_event_lat, settings.keys.key_commit_first, ' ', false, tick_ms);
                else {
                    uint32_t sel_vk = settings.keys.selection_keys[static_cast<size_t>(pos)];
                    SendKeyDown(kp, m.key_event_lat, sel_vk, static_cast<char>(sel_vk), false, tick_ms);
                }
                ++keys_wc;
                m.keystrokes_total += keys_wc;
                m.keystrokes_han += keys_wc;
                ++m.wildcard_rescued;
                return true;
            }
        }
        if (kp.GetCandidateMode() == CandidateMode::Composing) {
            SendKeyDown(kp, m.key_event_lat, settings.keys.key_cancel, 0, false, tick_ms);
            ++keys_wc;
        }
        m.keystrokes_total += keys_wc;
    }

    ++m.unreachable_exact;
    ++m.missing_from_engine;
    m.unreachable_chars_map[target_cp] += 1;
    return false;
}

SimulationResult RunCorpora(StrokeEngine& engine,
                            const AppSettings& base_settings,
                            const HumanStrokeOracle& oracle,
                            const std::vector<CorpusSpec>& corpora,
                            bool enable_prediction,
                            bool enable_learning) {
    SimulationResult out;
    InstrumentedProvider provider(&engine);
    KeyProcessor kp(&provider);

    AppSettings settings = base_settings;
    settings.enable_prediction = enable_prediction;
    settings.enable_user_learn = enable_learning;
    kp.SetSettings(settings);
    kp.SetMode(InputMode::Chinese);
    provider.ClearContext();

    uint64_t tick_ms = 10000;

    for (const auto& spec : corpora) {
        CorpusMetrics m;
        m.id = spec.id;
        m.label = spec.label;

        kp.ResetState(true);
        kp.SetMode(InputMode::Chinese);

        std::wstring wtext = Utf8ToWide(spec.utf8_text);
        auto cps = SplitCodePoints(wtext);

        size_t i = 0;
        while (i < cps.size()) {
            const std::wstring& cp = cps[i];
            uint32_t u = FirstCodePoint(cp);

            // Handle spaces cleanly
            if (u == ' ' || u == '\n' || u == '\r' || u == '\t') {
                ++i;
                continue;
            }

            // ASCII English word/token (e.g., "mid", "gank", "gg", "wp", "hp")
            if (IsAsciiTokenChar(u)) {
                size_t j = i;
                while (j < cps.size() && IsAsciiTokenChar(FirstCodePoint(cps[j]))) ++j;
                // Tap Shift to switch to English mode
                DoShiftTap(kp, m.key_event_lat, tick_ms, 120);
                ++m.shift_toggles;
                ++m.keystrokes_total;
                if (kp.Mode() == InputMode::English) {
                    for (size_t k = i; k < j; ++k) {
                        char ch = static_cast<char>(FirstCodePoint(cps[k]));
                        auto info = AsciiToVk(ch);
                        SendKeyDown(kp, m.key_event_lat, info.vk, ch, info.shift, tick_ms);
                        ++m.keystrokes_total;
                        ++m.total_chars;
                    }
                    ++m.ascii_tokens;
                }
                // Tap Shift back to Chinese mode
                DoShiftTap(kp, m.key_event_lat, tick_ms, 110);
                ++m.shift_toggles;
                ++m.keystrokes_total;
                i = j;
                continue;
            }

            // Han character
            if (IsHanCodePoint(u)) {
                ++m.total_chars;
                ++m.han_chars;
                TypeHanChar(kp, settings, oracle, cp, enable_prediction, tick_ms, m);
                ++i;
                continue;
            }

            // Chinese punctuation
            char ascii_p = 0;
            bool is_close = false;
            if (MapChinesePunctToAscii(cp, ascii_p, is_close)) {
                if (cp == L"…" && i + 1 < cps.size() && cps[i + 1] == L"…") {
                    ++i; // …… is 1 keystroke '^'
                }
                auto info = AsciiToVk(ascii_p);
                SendKeyDown(kp, m.key_event_lat, info.vk, ascii_p, info.shift, tick_ms);
                ++m.keystrokes_total;
                ++m.total_chars;
                ++i;
                continue;
            }

            // Any other char (skip unknown symbols cleanly)
            ++i;
        }

        MergeMetrics(out.total, m);
        out.per_corpus.push_back(std::move(m));
    }

    out.stroke_query_lat = provider.stroke_query_lat;
    out.pred_query_lat = provider.pred_query_lat;
    out.hint_leaks = provider.hint_leaks;
    out.hint_leak_samples = provider.hint_leak_samples;
    return out;
}

// ============================================================================
// Focused Audits: Wildcard rescue, HK EDB variants, Ranking annoyances,
// Simplified pollution, Gaming Shift/Shortcut safety, Punctuation/UX edge cases
// ============================================================================
void PrintSimSummary(const char* title, const SimulationResult& r) {
    const auto& t = r.total;
    std::printf("\n============================================================\n");
    std::printf("%s\n", title);
    std::printf("============================================================\n");
    std::printf("Total chars: %zu (Han: %zu, ASCII tokens: %zu, Shift toggles: %zu)\n",
                t.total_chars, t.han_chars, t.ascii_tokens, t.shift_toggles);
    std::printf("Overall KSPC (all chars): %.3f  |  Han KSPC: %.3f\n",
                t.total_chars ? (double)t.keystrokes_total / t.total_chars : 0.0,
                t.han_chars ? (double)t.keystrokes_han / t.han_chars : 0.0);
    std::printf("Missing from oracle: %zu (%zu unique) | Unreachable in engine: %zu (%zu unique)\n",
                t.missing_from_oracle, t.missing_chars_map.size(),
                t.missing_from_engine, t.unreachable_chars_map.size());
    std::printf("Wildcard rescue: %zu / %zu (%.1f%%)\n",
                t.wildcard_rescued, t.wildcard_attempts,
                t.wildcard_attempts ? 100.0 * t.wildcard_rescued / t.wildcard_attempts : 100.0);
    if (t.pred_opportunities > 0) {
        std::printf("Next-Word Prediction hit rate (n=%zu): Top-1 %.2f%% | Top-3 %.2f%% | Top-9 %.2f%%\n",
                    t.pred_opportunities,
                    100.0 * t.pred_hit_top1 / t.pred_opportunities,
                    100.0 * t.pred_hit_top3 / t.pred_opportunities,
                    100.0 * t.pred_hit_top9 / t.pred_opportunities);
    }
    std::printf("Stroke accuracy (non-predicted Han typing):\n");
    const char* bnames[5] = { "1 stroke ", "2 strokes", "3 strokes", "4 strokes", "5+ strokes" };
    for (int i = 0; i < 5; ++i) {
        if (t.stroke_obs[i] == 0) continue;
        std::printf("  %s (n=%4zu): Top-1 %5.1f%% | Top-3 %5.1f%% | Top-9 %5.1f%%\n",
                    bnames[i], t.stroke_obs[i],
                    100.0 * t.top1_hits[i] / t.stroke_obs[i],
                    100.0 * t.top3_hits[i] / t.stroke_obs[i],
                    100.0 * t.top9_hits[i] / t.stroke_obs[i]);
    }
    std::printf("Per-corpus breakdown:\n");
    for (const auto& m : r.per_corpus) {
        std::printf("  [%s] %-44s | chars=%4zu Han=%4zu | Han KSPC=%.3f | Pred Top-1/3/9=",
                    m.id.c_str(), m.label.c_str(), m.total_chars, m.han_chars,
                    m.han_chars ? (double)m.keystrokes_han / m.han_chars : 0.0);
        if (m.pred_opportunities) {
            std::printf("%.1f%%/%.1f%%/%.1f%%",
                        100.0 * m.pred_hit_top1 / m.pred_opportunities,
                        100.0 * m.pred_hit_top3 / m.pred_opportunities,
                        100.0 * m.pred_hit_top9 / m.pred_opportunities);
        } else {
            std::printf("OFF");
        }
        std::printf(" | unreach=%zu\n", m.missing_from_engine);
    }
    std::printf("Latency (ms):\n");
    std::printf("  KeyEvent   (n=%5zu): mean=%.4f  p50=%.4f  p95=%.4f  p99=%.4f  max=%.4f\n",
                t.key_event_lat.samples_ms.size(), t.key_event_lat.Mean(),
                t.key_event_lat.Pct(0.50), t.key_event_lat.Pct(0.95),
                t.key_event_lat.Pct(0.99), t.key_event_lat.Max());
    std::printf("  StrokeQry  (n=%5zu): mean=%.4f  p50=%.4f  p95=%.4f  p99=%.4f  max=%.4f\n",
                r.stroke_query_lat.samples_ms.size(), r.stroke_query_lat.Mean(),
                r.stroke_query_lat.Pct(0.50), r.stroke_query_lat.Pct(0.95),
                r.stroke_query_lat.Pct(0.99), r.stroke_query_lat.Max());
    std::printf("  PredQry    (n=%5zu): mean=%.4f  p50=%.4f  p95=%.4f  p99=%.4f  max=%.4f\n",
                r.pred_query_lat.samples_ms.size(), r.pred_query_lat.Mean(),
                r.pred_query_lat.Pct(0.50), r.pred_query_lat.Pct(0.95),
                r.pred_query_lat.Pct(0.99), r.pred_query_lat.Max());
    std::printf("Chu-Ma hint leaks: %zu\n", r.hint_leaks);
    if (!r.hint_leak_samples.empty()) {
        std::printf("  Samples:");
        for (const auto& s : r.hint_leak_samples) std::printf(" %s", s.c_str());
        std::printf("\n");
    }
    if (!t.unreachable_chars_map.empty()) {
        std::printf("UNREACHABLE chars in engine:");
        for (const auto& [w, cnt] : t.unreachable_chars_map) {
            std::printf(" %s(%zu)", WideToUtf8(w).c_str(), cnt);
        }
        std::printf("\n");
    }
    if (!t.missing_chars_map.empty()) {
        std::printf("MISSING from oracle (Rime YAML):");
        for (const auto& [w, cnt] : t.missing_chars_map) {
            std::printf(" %s(%zu)", WideToUtf8(w).c_str(), cnt);
        }
        std::printf("\n");
    }
}

void RunWildcardRescueAudit(StrokeEngine& engine, const HumanStrokeOracle& oracle) {
    std::printf("\n============================================================\n");
    std::printf("WILDCARD ('L' / '*') RESCUE AUDIT (Hard/Uncertain Strokes)\n");
    std::printf("============================================================\n");
    // Hard/common HK chars where typists frequently forget 1 or 2 strokes
    std::vector<std::pair<const char*, const char*>> tests = {
        { "鬱", "鬱 (middle unclear)" },
        { "贏", "贏 (complex)" },
        { "龜", "龜 (notorious stroke order)" },
        { "龍", "龍 (right side order)" },
        { "飛", "飛 (inside strokes)" },
        { "鼎", "鼎 (rarely written)" },
        { "齊", "齊 (middle order)" },
        { "齒", "齒 (inside order)" },
        { "黐", "黐 (HK slang)" },
        { "戇", "戇 (HK profanity)" },
        { "鏟", "鏟 (HK profanity)" },
        { "喺", "喺 (HK particle)" },
        { "嘅", "嘅 (HK particle)" },
        { "瞓", "瞓 (HK char)" },
        { "攞", "攞 (HK char)" },
        { "睇", "睇 (HK char)" },
        { "撚", "撚 (HK profanity)" },
        { "閪", "閪 (HK profanity)" },
        { "鳩", "鳩 (HK profanity)" },
        { "屌", "屌 (HK profanity)" },
    };
    size_t pass1 = 0, pass2 = 0;
    for (const auto& [ch8, note] : tests) {
        std::wstring w = Utf8ToWide(ch8);
        const auto* codes = oracle.Lookup(w);
        if (!codes || codes->empty()) {
            std::printf("  [NO-ORACLE] %s\n", note);
            continue;
        }
        StrokeCode c1 = (*codes)[0];
        StrokeCode c2 = c1;
        if (c1.size() >= 4) c1[c1.size() / 2] = '*';
        if (c2.size() >= 6) {
            c2[c2.size() / 3] = '*';
            c2[(c2.size() * 2) / 3] = '*';
        }
        auto r1 = engine.QueryStrokes(c1, 9);
        auto r2 = engine.QueryStrokes(c2, 9);
        int i1 = FindCandidateIndex(r1, w);
        int i2 = FindCandidateIndex(r2, w);
        if (i1 >= 0) ++pass1;
        if (i2 >= 0) ++pass2;
        std::printf("  %-26s | 1-wc %s -> #%d | 2-wc %s -> #%d\n",
                    note, c1.c_str(), i1 >= 0 ? i1 + 1 : -1,
                    c2.c_str(), i2 >= 0 ? i2 + 1 : -1);
    }
    std::printf("Wildcard Top-9 rescue: 1-wildcard=%zu/%zu (%.1f%%), 2-wildcard=%zu/%zu (%.1f%%)\n",
                pass1, tests.size(), 100.0 * pass1 / tests.size(),
                pass2, tests.size(), 100.0 * pass2 / tests.size());
}

void RunHkStrokeOrderAudit(StrokeEngine& engine) {
    std::printf("\n============================================================\n");
    std::printf("HK EDB & ALTERNATE STROKE-ORDER AUDIT\n");
    std::printf("============================================================\n");
    struct Case { const char* ch; const char* code; const char* desc; };
    std::vector<Case> cases = {
        { "冇", "1325",      "冇 HK EDB (一丿丨フ)" },
        { "冇", "1352",      "冇 common alt (一丿フ丨)" },
        { "必", "45434",     "必 HK EDB" },
        { "必", "43544",     "必 mainland/alt" },
        { "心", "4544",      "心 standard" },
        { "心", "3544",      "心 HK alt" },
        { "火", "4334",      "火 standard" },
        { "火", "3434",      "火 alt (pie first)" },
        { "方", "4153",      "方 standard (横折钩 then 撇)" },
        { "方", "4135",      "方 alt (撇 before 折)" },
        { "王", "1121",      "王 HK EDB" },
        { "王", "1211",      "王 alt" },
        { "女", "531",       "女 standard" },
        { "母", "55414",     "母 HK/TW (点横点)" },
        { "母", "55441",     "母 alt" },
        { "貫", "55212511134", "貫 standard" },
        { "長", "12111534",  "長 HK EDB (一丨一一一フ丿丶)" },
        { "長", "21111534",  "長 alt (丨first)" },
        { "馬", "2111254444", "馬 HK" },
        { "馬", "1211254444", "馬 alt" },
        { "骨", "2512453544", "骨 standard" },
        { "鬼", "325113554",  "鬼 standard" },
        { "萬", "122251125214", "萬 standard" },
        { "巨", "1515",      "巨 HK EDB" },
        { "巨", "12511",     "巨 alt" },
        { "臣", "125125",    "臣 partial" },
        { "區", "12512512515", "區 HK" },
        { "區", "1251251251", "區 alt" },
        { "凸", "21251",     "凸 HK" },
        { "凹", "25251",     "凹 HK" },
        { "凹", "25151",     "凹 alt" },
        { "之", "454",       "之 standard" },
        { "為", "435554444", "為 HK/TW standard" },
        { "為", "4354444",   "為 HK shorthand alt" },
        { "唔", "2511251251", "唔 10-stroke full" },
        { "佢", "3212511",   "佢 7-stroke full" },
        { "嘅", "251511541535", "嘅 12-stroke check" },
        { "咗", "25113121",  "咗 8-stroke full" },
        { "啲", "25132511354", "啲 11-stroke check" },
        { "喺", "251323554234", "喺 12-stroke check" },
        { "屌", "513251252", "屌 full" },
        { "𨳒", "25112511534", "𨳒 Ext-B (門+乃)" },
        { "𨳍", "2511251115",  "𨳍 Ext-B (門+七)" },
        { "𨶙", "251125115435441515", "𨶙 Ext-B full" },
        { "𨳊", "2511251135",  "𨳊 Ext-B (門+九)" },
        { "撚", "151354413444444", "撚 full" },
        { "柒", "441151234", "柒 full" },
        { "鳩", "3532511154444", "鳩 full" },
        { "尻", "51335",     "尻 full" },
        { "閪", "25112511125351", "閪 full" },
        { "屄", "51344534",  "屄 full" },
        { "裏", "4125112113534", "裏 HK" },
        { "裡", "452342511211", "裡 alt" },
        { "這", "4111251454", "這" },
        { "比", "1535",      "比" },
        { "北", "21135",     "北" },
        { "非", "21112111",  "非" },
        { "成", "135534",    "成" },
        { "我", "3121534",   "我" },
    };
    int missed = 0;
    for (const auto& c : cases) {
        std::wstring w = Utf8ToWide(c.ch);
        auto res = engine.QueryStrokes(c.code, 90);
        int idx = FindCandidateIndex(res, w);
        std::printf("  %-30s code=%-16s -> %s", c.desc, c.code,
                    idx >= 0 ? ("FOUND #" + std::to_string(idx + 1) + (res[idx].is_exact ? " [exact]" : " [prefix]")).c_str()
                             : "MISS!");
        if (idx < 0 || idx >= 9) {
            std::printf("  (top5:");
            for (size_t i = 0; i < std::min<size_t>(5, res.size()); ++i) {
                std::printf(" %s", WideToUtf8(res[i].text).c_str());
            }
            std::printf(")");
            if (idx < 0) ++missed;
        }
        std::printf("\n");
    }
    std::printf("HK stroke-order audit total misses: %d / %zu\n", missed, cases.size());
}

void RunSlangProfanityPredictionAudit(StrokeEngine& engine) {
    std::printf("\n============================================================\n");
    std::printf("HK SLANG & UNFILTERED PROFANITY PREDICTION CHAIN AUDIT\n");
    std::printf("============================================================\n");
    struct PredExpect { const char* ctx; std::vector<const char*> expects; };
    std::vector<PredExpect> checks = {
        { "屌",   { "你", "你老母", "那媽", "爆", "𨳒", "絲" } },
        { "屌你", { "老母" } },
        { "𨳒",   { "你", "你老母" } },
        { "仆",   { "街", "你" } },
        { "冚",   { "家鏟", "家" } },
        { "冚家", { "鏟", "富貴" } },
        { "戇",   { "鳩", "居" } },
        { "黐",   { "線", "孖筋" } },
        { "頂你", { "個肺" } },
        { "撚",   { "樣", "化", "屌" } },
        { "柒",   { "頭", "咗", "到" } },
        { "鳩",   { "噏", "吹", "流流" } },
        { "閪",   { "面", "客" } },
        { "臭",   { "閪" } },
        { "含",   { "撚" } },
        { "收",   { "皮", "爹", "工", "檔" } },
        { "吹",   { "水", "脹" } },
        { "傾",   { "偈" } },
        { "搵",   { "笨", "食", "錢", "到" } },
        { "中",   { "伏" } },
        { "甩",   { "底" } },
        { "走",   { "數", "佬" } },
        { "爆",   { "粗", "機", "燈", "廠" } },
        { "毒",   { "撚" } },
        { "廢",   { "柴", "青", "老" } },
        { "醒",   { "目", "水" } },
        { "巴",   { "打" } },
        { "絲",   { "打" } },
        { "港",   { "女" } },
        { "老",   { "細" } },
        { "師",   { "兄" } },
        { "唔",   { "係", "該", "知", "好", "得", "識", "使", "會" } },
        { "冇",   { "問題", "所謂", "錯", "嘢", "得頂", "事", "人", "錢" } },
        { "係",   { "咪", "呀", "喎", "唔係" } },
        { "佢",   { "哋", "話", "講", "係" } },
        { "我",   { "哋", "唔", "係", "想", "有" } },
        { "你",   { "哋", "係", "唔", "想", "有" } },
        { "好",   { "撚", "柒", "正", "勁", "廢", "煩", "攰" } },
        { "搞",   { "掂", "錯", "邊科" } },
        { "點",   { "解", "算", "樣" } },
        { "凍",   { "檸茶" } },
        { "菠",   { "蘿油" } },
        { "雲",   { "吞麵" } },
        { "。",   { "我", "你", "唔", "係", "但" } },
        { "？",   { "係", "唔", "你", "我" } },
    };
    int hits = 0, total = 0;
    for (const auto& ck : checks) {
        auto preds = engine.QueryPredictions(Utf8ToWide(ck.ctx), 18);
        std::vector<std::string> missing_here;
        for (const char* e : ck.expects) {
            ++total;
            if (FindCandidateIndex(preds, Utf8ToWide(e)) >= 0) ++hits;
            else missing_here.push_back(e);
        }
        std::printf("  %-8s -> top6:", ck.ctx);
        for (size_t i = 0; i < std::min<size_t>(6, preds.size()); ++i) {
            std::printf(" %s", WideToUtf8(preds[i].text).c_str());
        }
        if (!missing_here.empty()) {
            std::printf("  | MISS(top18):");
            for (const auto& ms : missing_here) std::printf(" %s", ms.c_str());
        }
        std::printf("\n");
    }
    std::printf("Slang/Profanity prediction hits (in top 18): %d / %d (%.1f%%)\n",
                hits, total, 100.0 * hits / total);
}

void RunSimplifiedAndRankingAudit(StrokeEngine& engine) {
    std::printf("\n============================================================\n");
    std::printf("SIMPLIFIED CHINESE POLLUTION & HK RANKING ANNOYANCE AUDIT\n");
    std::printf("============================================================\n");

    // High-frequency Simplified-ONLY chars that HK Traditional users hate seeing in Top-9
    std::vector<const char*> simp_only = {
        "这","们","说","话","请","谢","没","给","让","还","过","来","电","机","车",
        "门","开","关","马","鱼","鸟","龙","发","见","贝","长","东","为","书","画",
        "买","卖","读","写","听","觉","时","间","问","题","应","该","对","错","认",
        "识","进","运","动","学","实","现","产","经","网","软","数","据","联","国",
        "爱","华","风","云","气","飞","无","专","与","个","么","习","乱","会","传",
        "伤","优","价","众","级","红","线","练","组","细","终","结","绘","绝","统",
        "继","续","维","综","绿","编","边","达","迁","远","连","迟","选","适","递",
        "铁","铜","银","链","锁","键","镜","顶","项","顺","须","顾","顿","预","领",
        "饭","饮","饱","饿","馆","验","骑","骗","鲜","鸡","鸭","盐","麦","齐","齿","龄","龟"
    };
    std::unordered_set<std::wstring> simp_set;
    for (const char* s : simp_only) simp_set.insert(Utf8ToWide(s));

    // Check 1-, 2-, and 3-stroke top-9 candidates for simplified pollution!
    std::vector<std::string> short_codes;
    for (char a = '1'; a <= '5'; ++a) {
        short_codes.push_back(std::string(1, a));
        for (char b = '1'; b <= '5'; ++b) {
            short_codes.push_back(std::string{a, b});
            for (char c = '1'; c <= '5'; ++c) {
                short_codes.push_back(std::string{a, b, c});
            }
        }
    }
    int polluted_queries = 0;
    std::vector<std::string> polluted_samples;
    for (const auto& code : short_codes) {
        auto res = engine.QueryStrokes(code, 9);
        std::string found;
        for (size_t i = 0; i < res.size(); ++i) {
            if (simp_set.count(res[i].text)) {
                found += WideToUtf8(res[i].text) + "@" + std::to_string(i + 1) + " ";
            }
        }
        if (!found.empty()) {
            ++polluted_queries;
            if (polluted_samples.size() < 20) {
                polluted_samples.push_back(code + ": " + found);
            }
        }
    }
    std::printf("1..3 stroke queries (n=%zu) with Simplified-only char in Top-9: %d (%.1f%%)\n",
                short_codes.size(), polluted_queries,
                100.0 * polluted_queries / short_codes.size());
    for (const auto& s : polluted_samples) std::printf("  [SIMP] %s\n", s.c_str());

    // Print Top-9 for 1-stroke and common 2-stroke queries for human eyeball review
    std::printf("\nTop-9 eyeball check (1-stroke & key HK prefixes):\n");
    const char* eye[] = { "1", "2", "3", "4", "5", "12", "25", "32", "41", "51", "13", "35", "21", "44", "55" };
    for (const char* code : eye) {
        auto res = engine.QueryStrokes(code, 9);
        std::printf("  %-4s:", code);
        for (const auto& c : res) std::printf(" %s%s", WideToUtf8(c.text).c_str(), c.is_exact ? "*" : "");
        std::printf("\n");
    }

    // Check prediction for simplified pollution after top 25 common HK starters
    const char* starters[] = { "我","你","佢","係","唔","冇","嘅","咗","啲","嗰","喺","咁","想","要","去","食","飲","講","睇","返","做","好","大","中","香" };
    int pred_polluted = 0;
    for (const char* st : starters) {
        auto res = engine.QueryPredictions(Utf8ToWide(st), 9);
        std::string found;
        for (size_t i = 0; i < res.size(); ++i) {
            for (const auto& cp : SplitCodePoints(res[i].text)) {
                if (simp_set.count(cp)) {
                    found += WideToUtf8(res[i].text) + "@" + std::to_string(i + 1) + " ";
                    break;
                }
            }
        }
        if (!found.empty()) {
            ++pred_polluted;
            std::printf("  [PRED-SIMP] %s -> %s\n", st, found.c_str());
        }
    }
    std::printf("Common HK starters (n=25) with Simplified-only char in Top-9 predictions: %d\n", pred_polluted);
}

void RunGamingAndUxSafetySuite(StrokeEngine& engine, const AppSettings& base_settings) {
    std::printf("\n============================================================\n");
    std::printf("GAMING SHIFT-TOGGLE, CHORD SAFETY & UX EDGE-CASE SUITE\n");
    std::printf("============================================================\n");
    InstrumentedProvider provider(&engine);
    KeyProcessor kp(&provider);
    kp.SetSettings(base_settings);
    kp.SetMode(InputMode::Chinese);

    int passed = 0, failed = 0;
    auto Check = [&](bool cond, const char* msg) {
        if (cond) ++passed;
        else { ++failed; std::printf("  [FAIL] %s\n", msg); }
    };

    uint64_t t = 1000;
    auto ShiftPress = [&](uint32_t vk, uint64_t dur_ms, bool with_other_vk = false, uint32_t other_vk = 'W', bool with_ctrl = false, bool with_alt = false, bool with_win = false, int repeats = 0) -> KeyAction {
        KeyEvent down;
        down.vk = vk; down.shift_down = true; down.ctrl_down = with_ctrl; down.alt_down = with_alt; down.win_down = with_win; down.tick_ms = t;
        auto d_act = kp.ProcessKeyDown(down, true);
        Check(!d_act.eaten, "Shift down must never be eaten");
        for (int r = 0; r < repeats; ++r) {
            t += 35;
            KeyEvent rep = down; rep.tick_ms = t;
            auto ra = kp.ProcessKeyDown(rep, true);
            Check(!ra.eaten, "Shift auto-repeat must never be eaten");
        }
        if (with_other_vk) {
            t += 30;
            KeyEvent od; od.vk = other_vk; od.shift_down = true; od.ctrl_down = with_ctrl; od.alt_down = with_alt; od.win_down = with_win; od.tick_ms = t;
            od.ascii_char = (other_vk >= 'A' && other_vk <= 'Z') ? static_cast<char>(other_vk) : 0;
            kp.ProcessKeyDown(od, true);
            t += 40;
            KeyEvent ou = od; ou.is_up = true; ou.tick_ms = t;
            kp.ProcessKeyUp(ou);
        }
        t += dur_ms;
        KeyEvent up; up.vk = vk; up.is_up = true; up.shift_down = false; up.ctrl_down = with_ctrl; up.alt_down = with_alt; up.win_down = with_win; up.tick_ms = t;
        t += 50;
        return kp.ProcessKeyUp(up);
    };

    // 1. Quick solo taps MUST toggle
    for (uint64_t d : { 1ULL, 50ULL, 150ULL, 300ULL, 400ULL }) {
        InputMode before = kp.Mode();
        auto a = ShiftPress(VK_LSHIFT, d);
        Check(a.mode_toggled && kp.Mode() != before, "Quick LeftShift tap <= 400ms must toggle");
    }
    for (uint64_t d : { 50ULL, 180ULL, 399ULL }) {
        InputMode before = kp.Mode();
        auto a = ShiftPress(VK_RSHIFT, d);
        Check(a.mode_toggled && kp.Mode() != before, "Quick RightShift tap <= 400ms must toggle");
    }

    // 2. Boundary & FPS sprint holds MUST NOT toggle (500..2500ms!)
    kp.SetMode(InputMode::Chinese);
    for (uint64_t d : { 401ULL, 450ULL, 500ULL, 800ULL, 1200ULL, 1500ULL, 2000ULL, 2500ULL }) {
        auto a = ShiftPress(VK_LSHIFT, d, false, 0, false, false, false, d >= 800 ? 20 : 0);
        Check(!a.mode_toggled && kp.Mode() == InputMode::Chinese, "Sprint/long Shift hold > 400ms must NOT toggle");
    }

    // 3. Shift + gaming chords (short AND long) MUST NOT toggle
    for (uint32_t vk : { (uint32_t)'W', (uint32_t)'A', (uint32_t)'S', (uint32_t)'D', (uint32_t)VK_SPACE, (uint32_t)'1', (uint32_t)'2' }) {
        auto a1 = ShiftPress(VK_LSHIFT, 100, true, vk);
        Check(!a1.mode_toggled && kp.Mode() == InputMode::Chinese, "Short Shift+game key must NOT toggle");
        auto a2 = ShiftPress(VK_LSHIFT, 1500, true, vk, false, false, false, 15);
        Check(!a2.mode_toggled && kp.Mode() == InputMode::Chinese, "Long Shift+game key must NOT toggle");
    }

    // 4. Ctrl/Alt/Win chords MUST NOT be eaten and MUST NOT toggle
    struct Chord { uint32_t vk; bool ctrl, alt, win; const char* name; };
    std::vector<Chord> chords = {
        { 'A', true, false, false, "Ctrl+A" },
        { 'C', true, false, false, "Ctrl+C" },
        { 'V', true, false, false, "Ctrl+V" },
        { 'Z', true, false, false, "Ctrl+Z" },
        { 'S', true, false, false, "Ctrl+S" },
        { 'F', true, false, false, "Ctrl+F" },
        { VK_TAB, false, true, false, "Alt+Tab" },
        { VK_F4, false, true, false, "Alt+F4" },
        { 'D', false, false, true, "Win+D" },
        { 'E', false, false, true, "Win+E" },
    };
    for (const auto& ch : chords) {
        KeyEvent ev; ev.vk = ch.vk; ev.ctrl_down = ch.ctrl; ev.alt_down = ch.alt; ev.win_down = ch.win; ev.tick_ms = t;
        auto a = kp.ProcessKeyDown(ev, true);
        t += 50;
        Check(!a.eaten && !a.mode_toggled && kp.Mode() == InputMode::Chinese, ch.name);
    }

    // 5. Shift + Chinese punctuation (e.g. Shift+/ -> ?, Shift+1 -> !) must NOT toggle to English!
    kp.ResetState(true);
    kp.SetMode(InputMode::Chinese);
    {
        KeyEvent sd; sd.vk = VK_LSHIFT; sd.shift_down = true; sd.tick_ms = t; kp.ProcessKeyDown(sd, true); t += 40;
        KeyEvent qd; qd.vk = VK_OEM_2; qd.ascii_char = '?'; qd.shift_down = true; qd.tick_ms = t;
        auto qa = kp.ProcessKeyDown(qd, true); t += 40;
        Check(qa.eaten && qa.commit_text == L"？", "Shift+/ should produce full-width ？");
        KeyEvent qu = qd; qu.is_up = true; qu.tick_ms = t; kp.ProcessKeyUp(qu); t += 30;
        KeyEvent su; su.vk = VK_LSHIFT; su.is_up = true; su.shift_down = false; su.tick_ms = t;
        auto sa = kp.ProcessKeyUp(su); t += 30;
        Check(!sa.mode_toggled && kp.Mode() == InputMode::Chinese, "Shift+? must NOT toggle to English");
    }

    // 6. UX Edge-case checks (strict assertions on P0 fixes!)
    std::printf("  UX edge-case probes:\n");
    // 6a. Pressing comma/period/question/exclamation while composing -> must auto-commit #1 + append punct
    kp.ResetState(true);
    kp.SetMode(InputMode::Chinese);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    KeyAction comma_mid = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_COMMA, ',', false, t);
    std::printf("    Punctuation ',' mid-composition: eaten=%d commit='%s' mode=%d raw='%s'\n",
                comma_mid.eaten, WideToUtf8(comma_mid.commit_text).c_str(),
                (int)kp.GetCandidateMode(), kp.RawStrokes().c_str());
    Check(comma_mid.eaten && comma_mid.commit_text.size() >= 2 &&
          comma_mid.commit_text.back() == L'，' && kp.RawStrokes().empty(),
          "Punctuation ',' mid-composition must auto-commit #1 + append '，'");

    kp.ResetState(true);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    KeyAction q_mid = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_2, '?', true, t);
    Check(q_mid.eaten && q_mid.commit_text.size() >= 2 &&
          q_mid.commit_text.back() == L'？' && kp.RawStrokes().empty(),
          "Punctuation '?' mid-composition must auto-commit #1 + append '？'");

    // 6b. Pressing non-stroke letter (e.g. 'A') while composing
    kp.ResetState(true);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    KeyAction letter_mid = SendKeyDown(kp, provider.stroke_query_lat, 'A', 'a', false, t);
    std::printf("    Non-stroke 'A' mid-composition: eaten=%d commit='%s' mode=%d raw='%s'\n",
                letter_mid.eaten, WideToUtf8(letter_mid.commit_text).c_str(),
                (int)kp.GetCandidateMode(), kp.RawStrokes().c_str());

    // 6c. Pressing Backspace when Prediction bar is visible -> must dismiss prediction AND pass through!
    kp.ResetState(true);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    SendKeyDown(kp, provider.stroke_query_lat, VK_SPACE, ' ', false, t); // commits #1 + shows prediction
    bool pred_before_bs = (kp.GetCandidateMode() == CandidateMode::Prediction);
    KeyAction bs_pred = SendKeyDown(kp, provider.stroke_query_lat, VK_BACK, 0, false, t);
    std::printf("    Backspace during Prediction (active=%d): eaten=%d mode_after=%d\n",
                pred_before_bs, bs_pred.eaten, (int)kp.GetCandidateMode());
    Check(pred_before_bs && !bs_pred.eaten && kp.GetCandidateMode() == CandidateMode::Hidden,
          "Backspace during Prediction must dismiss prediction AND pass through (eaten=false)");

    // 6d. Pressing Enter while composing
    kp.ResetState(true);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    SendKeyDown(kp, provider.stroke_query_lat, 'I', 'i', false, t);
    KeyAction enter_mid = SendKeyDown(kp, provider.stroke_query_lat, VK_RETURN, '\r', false, t);
    std::printf("    Enter mid-composition (raw='12'): eaten=%d commit='%s'\n",
                enter_mid.eaten, WideToUtf8(enter_mid.commit_text).c_str());

    // 6e. Pressing digit '0' while composing or in Chinese mode
    kp.ResetState(true);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    KeyAction zero_mid = SendKeyDown(kp, provider.stroke_query_lat, '0', '0', false, t);
    std::printf("    Digit '0' mid-composition: eaten=%d mode=%d raw='%s'\n",
                zero_mid.eaten, (int)kp.GetCandidateMode(), kp.RawStrokes().c_str());

    // 6f. Typing Chinese punctuation ',' when Prediction bar is active
    kp.ResetState(true);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    SendKeyDown(kp, provider.stroke_query_lat, VK_SPACE, ' ', false, t);
    KeyAction punct_pred = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_COMMA, ',', false, t);
    std::printf("    Punctuation ',' during Prediction: eaten=%d commit='%s' mode=%d\n",
                punct_pred.eaten, WideToUtf8(punct_pred.commit_text).c_str(), (int)kp.GetCandidateMode());

    // 6g. Pressing Space when Prediction bar is active (does it commit #1 prediction instead of a space?!)
    kp.ResetState(true);
    SendKeyDown(kp, provider.stroke_query_lat, 'U', 'u', false, t);
    SendKeyDown(kp, provider.stroke_query_lat, VK_SPACE, ' ', false, t);
    KeyAction space_pred = SendKeyDown(kp, provider.stroke_query_lat, VK_SPACE, ' ', false, t);
    std::printf("    Space during Prediction: eaten=%d commit='%s' mode=%d\n",
                space_pred.eaten, WideToUtf8(space_pred.commit_text).c_str(), (int)kp.GetCandidateMode());

    // 6h. Paired quote alternation test: ' then ' then " then "
    kp.ResetState(true);
    KeyAction q1 = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_7, '\'', false, t);
    KeyAction q2 = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_7, '\'', false, t);
    KeyAction q3 = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_7, '"', true, t);
    KeyAction q4 = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_7, '"', true, t);
    std::printf("    Paired quotes '' \"\": '%s' '%s' '%s' '%s'\n",
                WideToUtf8(q1.commit_text).c_str(), WideToUtf8(q2.commit_text).c_str(),
                WideToUtf8(q3.commit_text).c_str(), WideToUtf8(q4.commit_text).c_str());

    // 6i. Backslash / dash / underscore / slash / period-in-numbers check
    kp.ResetState(true);
    KeyAction dash_ch = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_MINUS, '-', false, t);
    KeyAction eq_ch   = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_PLUS, '=', false, t);
    KeyAction sl_ch   = SendKeyDown(kp, provider.stroke_query_lat, VK_OEM_2, '/', false, t);
    std::printf("    Idle Chinese punct: '-'->eaten=%d '%s', '='->eaten=%d '%s', '/'->eaten=%d '%s'\n",
                dash_ch.eaten, WideToUtf8(dash_ch.commit_text).c_str(),
                eq_ch.eaten, WideToUtf8(eq_ch.commit_text).c_str(),
                sl_ch.eaten, WideToUtf8(sl_ch.commit_text).c_str());

    std::printf("Gaming & Safety Suite: %d passed, %d failed\n", passed, failed);
}

void PrintWorstKspcChars(const CorpusMetrics& m, size_t top_n = 20) {
    struct Entry { std::wstring ch; double avg; size_t count; size_t max_k; };
    std::vector<Entry> list;
    for (const auto& [ch, ks] : m.char_kspc_map) {
        if (ks.empty()) continue;
        size_t sum = 0, mx = 0;
        for (size_t k : ks) { sum += k; mx = std::max(mx, k); }
        list.push_back({ ch, (double)sum / ks.size(), ks.size(), mx });
    }
    std::sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) {
        if (std::abs(a.avg - b.avg) > 0.01) return a.avg > b.avg;
        return a.count > b.count;
    });
    std::printf("\nTop %zu HIGHEST-KSPC chars (cold, prediction OFF):\n", top_n);
    for (size_t i = 0; i < std::min(top_n, list.size()); ++i) {
        std::printf("  %2zu. %s  avg=%.2f keys  max=%zu  (n=%zu)\n",
                    i + 1, WideToUtf8(list[i].ch).c_str(), list[i].avg, list[i].max_k, list[i].count);
    }
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::printf("=== HKStrokeIME Independent Typist Simulator (打字師) ===\n");

    const std::wstring project_root = ResolveProjectRoot(argc, argv);
    const std::wstring dict_path = project_root + L"\\dict\\hk_stroke.bin";
    const std::wstring portable_dir = project_root + L"\\portable_data";
    const std::wstring temp_user_dict = GetTempUserDictPath();
    const std::string stroke_yaml_path = (argc >= 3 && argv[2][0] != '\0')
        ? std::string(argv[2])
        : WideToUtf8(project_root + L"\\data\\raw\\stroke.dict.yaml");

    // Load production settings.json via ConfigManager
    ConfigManager cfg;
    cfg.SetPortableDir(portable_dir);
    bool cfg_ok = cfg.Load();
    std::printf("Config loaded from portable_data/settings.json: %s (page_size=%d, toggle=%d, shift_tap_max_ms=%u, punct_rules=%zu)\n",
                cfg_ok ? "YES" : "NO (defaults)",
                cfg.Settings().page_size,
                (int)cfg.Settings().keys.toggle_key,
                cfg.Settings().keys.shift_tap_max_ms,
                cfg.Settings().keys.punctuation_rules.size());

    // Load human stroke oracle from Rime YAML (NOT hk_stroke.bin!)
    HumanStrokeOracle oracle;
    if (!oracle.LoadFromRimeYaml(stroke_yaml_path)) {
        std::printf("[FATAL] Failed to load human stroke oracle from %s\n", stroke_yaml_path.c_str());
        return 1;
    }
    std::printf("Human stroke oracle loaded: %zu chars\n", oracle.Size());

    // Load real StrokeEngine with dict/hk_stroke.bin
    StrokeEngine engine;
    auto t0 = std::chrono::steady_clock::now();
    if (!engine.LoadDictionary(dict_path)) {
        std::printf("[FATAL] Failed to load dict/hk_stroke.bin\n");
        return 1;
    }
    auto t1 = std::chrono::steady_clock::now();
    auto stats = engine.GetStats();
    std::printf("Dictionary loaded in %.2f ms (entries=%u, trie_nodes=%u, pred_keys=%u, pred_items=%u)\n",
                std::chrono::duration<double, std::milli>(t1 - t0).count(),
                stats.entry_count, stats.trie_node_count, stats.pred_key_count, stats.pred_item_count);

    auto corpora = BuildCorpora();

    // Run 1: COLD, Prediction OFF (pure full-stroke accuracy & KSPC baseline)
    engine.ClearUserDict();
    auto run_off = RunCorpora(engine, cfg.Settings(), oracle, corpora, /*pred=*/false, /*learn=*/false);
    PrintSimSummary("RUN 1 — COLD, PREDICTION OFF (Pure Full-Stroke Baseline)", run_off);
    PrintWorstKspcChars(run_off.total, 20);
    if (!run_off.total.high_friction_examples.empty()) {
        std::printf("\nHigh-friction stroke examples (sample):\n");
        for (const auto& s : run_off.total.high_friction_examples) {
            std::printf("  - %s\n", s.c_str());
        }
    }

    // Run 2: COLD, Prediction ON, Learning OFF (out-of-the-box iPhone-style prediction)
    engine.ClearUserDict();
    auto run_cold_pred = RunCorpora(engine, cfg.Settings(), oracle, corpora, /*pred=*/true, /*learn=*/false);
    PrintSimSummary("RUN 2 — COLD, PREDICTION ON, LEARNING OFF (Out-of-the-Box)", run_cold_pred);

    // Run 3: WARM Pass 1 (learning ON) -> Save temp user_dict.json -> Reload fresh engine -> Pass 2
    engine.ClearUserDict();
    (void)RunCorpora(engine, cfg.Settings(), oracle, corpora, /*pred=*/true, /*learn=*/true);
    bool saved = engine.SaveUserDict(temp_user_dict);
    StrokeEngine warm_engine;
    bool loaded_dict = warm_engine.LoadDictionary(dict_path);
    bool loaded_user = warm_engine.LoadUserDict(temp_user_dict);
    auto wstats = warm_engine.GetStats();
    std::printf("\nUser dict persistence check: save=%d reload_dict=%d reload_user=%d (unigrams=%u, bigrams=%u)\n",
                saved, loaded_dict, loaded_user, wstats.user_unigrams, wstats.user_bigrams);
    auto run_warm = RunCorpora(warm_engine, cfg.Settings(), oracle, corpora, /*pred=*/true, /*learn=*/true);
    PrintSimSummary("RUN 3 — WARM PASS 2 (Prediction ON + Reloaded User Dict Learning)", run_warm);
    DeleteFileW(temp_user_dict.c_str());

    // Focused independent audits (run on COLD engine so warm user_dict does not skew base dict rankings!)
    engine.ClearUserDict();
    RunWildcardRescueAudit(engine, oracle);
    RunHkStrokeOrderAudit(engine);
    RunSlangProfanityPredictionAudit(engine);
    RunSimplifiedAndRankingAudit(engine);
    RunGamingAndUxSafetySuite(engine, cfg.Settings());

    std::printf("\n=== TYPIST SIMULATION COMPLETE ===\n");
    return 0;
}
