#include "stroke_engine.h"
#include "binary_format.h"
#include "../common/utf_util.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace hkstroke {

namespace {

static_assert(sizeof(dict::DictHeader) == 88, "DictHeader size mismatch");
static_assert(sizeof(dict::DictEntry) == 16, "DictEntry size mismatch");
static_assert(sizeof(dict::TrieNode) == 32, "TrieNode size mismatch");
static_assert(sizeof(dict::PredKey) == 20, "PredKey size mismatch");
static_assert(sizeof(dict::PredItem) == 12, "PredItem size mismatch");

constexpr uint32_t kNoneNode = 0xFFFFFFFFu;
constexpr size_t   kMaxContextCodePoints = 6;
constexpr size_t   kMaxWildcardVisits    = 1536;
constexpr size_t   kMaxDfsVisits         = 256;
constexpr size_t   kMaxQueryLength       = 64;
constexpr uint32_t kMaxUserCount         = 1000000u;

inline uint32_t SaturatingAddU32(uint32_t a, uint32_t b) noexcept {
    uint64_t s = static_cast<uint64_t>(a) + static_cast<uint64_t>(b);
    return s > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(s);
}

inline uint32_t ClampU32(uint64_t v) noexcept {
    return v > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(v);
}

inline bool CheckRange(uint64_t file_size, uint64_t offset, uint64_t count, uint64_t elem_size) noexcept {
    if (offset > file_size) return false;
    if (elem_size > 0 && count > (file_size - offset) / elem_size) return false;
    return true;
}

inline bool IsHighSurrogate(wchar_t c) noexcept {
    return c >= 0xD800 && c <= 0xDBFF;
}

inline bool IsLowSurrogate(wchar_t c) noexcept {
    return c >= 0xDC00 && c <= 0xDFFF;
}

// Splits a UTF-16 string into code point start/end byte offsets (handles CJK Ext-B surrogate pairs).
std::vector<std::wstring_view> SplitCodePoints(std::wstring_view s) {
    std::vector<std::wstring_view> cps;
    cps.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        size_t len = 1;
        if (IsHighSurrogate(s[i]) && i + 1 < s.size() && IsLowSurrogate(s[i + 1])) {
            len = 2;
        }
        cps.push_back(s.substr(i, len));
        i += len;
    }
    return cps;
}

std::wstring TrimTrailingCodePoints(const std::wstring& s, size_t max_cp) {
    auto cps = SplitCodePoints(s);
    if (cps.size() <= max_cp) return s;
    std::wstring out;
    for (size_t i = cps.size() - max_cp; i < cps.size(); ++i) {
        out.append(cps[i]);
    }
    return out;
}

std::wstring JoinTrailingCodePoints(const std::vector<std::wstring_view>& cps, size_t n) {
    if (n == 0 || cps.empty()) return {};
    size_t start = cps.size() > n ? cps.size() - n : 0;
    std::wstring out;
    for (size_t i = start; i < cps.size(); ++i) {
        out.append(cps[i]);
    }
    return out;
}

// Minimal JSON string escaping/unescaping (UTF-8 clean, no external dependencies).
void AppendJsonEscaped(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b");  break;
            case '\f': out.append("\\f");  break;
            case '\n': out.append("\\n");  break;
            case '\r': out.append("\\r");  break;
            case '\t': out.append("\\t");  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void AppendUtf8CodePoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class JsonCursor {
public:
    explicit JsonCursor(std::string_view src) : src_(src) {}

    void SkipWs() noexcept {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool Consume(char ch) noexcept {
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == ch) {
            ++pos_;
            return true;
        }
        return false;
    }

    char Peek() noexcept {
        SkipWs();
        return pos_ < src_.size() ? src_[pos_] : '\0';
    }

    bool ParseHex4(uint32_t& out) noexcept {
        if (pos_ + 4 > src_.size()) return false;
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_ + i];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(10 + c - 'A');
            else return false;
        }
        pos_ += 4;
        out = val;
        return true;
    }

    bool ParseString(std::string& out) {
        out.clear();
        if (!Consume('"')) return false;
        while (pos_ < src_.size()) {
            char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= src_.size()) return false;
                char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"');  break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/');  break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!ParseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                uint32_t low = 0;
                                if (!ParseHex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                            } else {
                                return false;
                            }
                        }
                        AppendUtf8CodePoint(out, cp);
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ParseUInt(uint32_t& out) noexcept {
        SkipWs();
        if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            return false;
        }
        uint64_t val = 0;
        while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
            val = val * 10 + static_cast<uint64_t>(src_[pos_++] - '0');
            if (val > UINT32_MAX) val = UINT32_MAX;
        }
        out = static_cast<uint32_t>(val);
        return true;
    }

    bool SkipValue() {
        char c = Peek();
        if (c == '"') {
            std::string dummy;
            return ParseString(dummy);
        }
        if (c == '{') {
            Consume('{');
            if (Consume('}')) return true;
            std::string key;
            while (true) {
                if (!ParseString(key) || !Consume(':') || !SkipValue()) return false;
                if (Consume('}')) return true;
                if (!Consume(',')) return false;
            }
        }
        if (c == '[') {
            Consume('[');
            if (Consume(']')) return true;
            while (true) {
                if (!SkipValue()) return false;
                if (Consume(']')) return true;
                if (!Consume(',')) return false;
            }
        }
        while (pos_ < src_.size()) {
            char ch = src_[pos_];
            if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
                return true;
            }
            ++pos_;
        }
        return true;
    }

private:
    std::string_view src_;
    size_t pos_ = 0;
};

} // namespace

struct StrokeEngine::Impl {
    // Mapped binary dictionary view (read-only, shared across processes)
    HANDLE file_handle    = INVALID_HANDLE_VALUE;
    HANDLE mapping_handle = nullptr;
    const uint8_t* base   = nullptr;
    uint64_t file_size    = 0;

    // Direct pointers into mapped dictionary
    const dict::DictHeader* header     = nullptr;
    const char*             str_pool   = nullptr;
    uint32_t                str_size   = 0;
    const dict::DictEntry*  entries    = nullptr;
    uint32_t                entry_cnt  = 0;
    const dict::TrieNode*   trie_nodes = nullptr;
    uint32_t                node_cnt   = 0;
    const uint32_t*         trie_exact = nullptr;
    uint32_t                exact_cnt  = 0;
    const uint32_t*         trie_top   = nullptr;
    uint32_t                top_cnt    = 0;
    const dict::PredKey*    pred_keys  = nullptr;
    uint32_t                pred_k_cnt = 0;
    const dict::PredItem*   pred_items = nullptr;
    uint32_t                pred_i_cnt = 0;

    // Adaptive local user learning data (UTF-8 keys)
    std::unordered_map<std::string, uint32_t> user_unigrams;
    std::unordered_map<std::string, std::unordered_map<std::string, uint32_t>> user_bigrams;
    bool user_dict_dirty = false;

    // Trailing context buffer (up to 6 code points)
    std::wstring current_context;

    ~Impl() {
        Unload();
    }

    void Unload() noexcept {
        if (base) {
            UnmapViewOfFile(base);
            base = nullptr;
        }
        if (mapping_handle) {
            CloseHandle(mapping_handle);
            mapping_handle = nullptr;
        }
        if (file_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(file_handle);
            file_handle = INVALID_HANDLE_VALUE;
        }
        file_size  = 0;
        header     = nullptr;
        str_pool   = nullptr;
        str_size   = 0;
        entries    = nullptr;
        entry_cnt  = 0;
        trie_nodes = nullptr;
        node_cnt   = 0;
        trie_exact = nullptr;
        exact_cnt  = 0;
        trie_top   = nullptr;
        top_cnt    = 0;
        pred_keys  = nullptr;
        pred_k_cnt = 0;
        pred_items = nullptr;
        pred_i_cnt = 0;
    }

    std::string_view GetString(uint32_t offset) const noexcept {
        if (!str_pool || offset >= str_size) return {};
        const char* p = str_pool + offset;
        size_t max_len = static_cast<size_t>(str_size - offset);
        const void* nul = std::memchr(p, '\0', max_len);
        if (!nul) return {};
        return std::string_view(p, static_cast<const char*>(nul) - p);
    }

    uint32_t NodeLeadScore(uint32_t nid) const noexcept {
        if (nid >= node_cnt) return 0;
        const auto& node = trie_nodes[nid];
        if (node.top_count > 0 && node.top_offset < top_cnt) {
            uint32_t eidx = trie_top[node.top_offset];
            if (eidx < entry_cnt) return entries[eidx].base_score;
        }
        if (node.exact_count > 0 && node.exact_offset < exact_cnt) {
            uint32_t eidx = trie_exact[node.exact_offset];
            if (eidx < entry_cnt) return entries[eidx].base_score;
        }
        return 0;
    }

    bool Load(const std::wstring& bin_path) {
        Unload();

        HANDLE hFile = CreateFileW(
            bin_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) {
            return false;
        }

        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(hFile, &sz) || sz.QuadPart < static_cast<LONGLONG>(sizeof(dict::DictHeader))) {
            CloseHandle(hFile);
            return false;
        }
        uint64_t fsize = static_cast<uint64_t>(sz.QuadPart);

        HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!hMap) {
            CloseHandle(hFile);
            return false;
        }

        const uint8_t* view = static_cast<const uint8_t*>(
            MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0));
        if (!view) {
            CloseHandle(hMap);
            CloseHandle(hFile);
            return false;
        }

        const auto* hdr = reinterpret_cast<const dict::DictHeader*>(view);
        if (std::memcmp(hdr->magic, dict::kDictMagic, sizeof(dict::kDictMagic)) != 0 ||
            hdr->version != dict::kDictVersion) {
            UnmapViewOfFile(view);
            CloseHandle(hMap);
            CloseHandle(hFile);
            return false;
        }

        // Strict bounds validation for every section
        bool ok =
            hdr->string_pool_size > 0 &&
            CheckRange(fsize, hdr->string_pool_offset, hdr->string_pool_size, 1) &&
            CheckRange(fsize, hdr->entries_offset, hdr->entry_count, sizeof(dict::DictEntry)) &&
            CheckRange(fsize, hdr->trie_nodes_offset, hdr->trie_node_count, sizeof(dict::TrieNode)) &&
            CheckRange(fsize, hdr->trie_exact_offset, hdr->trie_exact_count, sizeof(uint32_t)) &&
            CheckRange(fsize, hdr->trie_top_offset, hdr->trie_top_count, sizeof(uint32_t)) &&
            CheckRange(fsize, hdr->pred_keys_offset, hdr->pred_key_count, sizeof(dict::PredKey)) &&
            CheckRange(fsize, hdr->pred_items_offset, hdr->pred_item_count, sizeof(dict::PredItem)) &&
            hdr->trie_node_count > 0;

        if (!ok || view[hdr->string_pool_offset + hdr->string_pool_size - 1] != '\0') {
            UnmapViewOfFile(view);
            CloseHandle(hMap);
            CloseHandle(hFile);
            return false;
        }

        file_handle    = hFile;
        mapping_handle = hMap;
        base           = view;
        file_size      = fsize;
        header         = hdr;

        str_pool   = reinterpret_cast<const char*>(view + hdr->string_pool_offset);
        str_size   = hdr->string_pool_size;
        entries    = reinterpret_cast<const dict::DictEntry*>(view + hdr->entries_offset);
        entry_cnt  = hdr->entry_count;
        trie_nodes = reinterpret_cast<const dict::TrieNode*>(view + hdr->trie_nodes_offset);
        node_cnt   = hdr->trie_node_count;
        trie_exact = reinterpret_cast<const uint32_t*>(view + hdr->trie_exact_offset);
        exact_cnt  = hdr->trie_exact_count;
        trie_top   = reinterpret_cast<const uint32_t*>(view + hdr->trie_top_offset);
        top_cnt    = hdr->trie_top_count;
        pred_keys  = reinterpret_cast<const dict::PredKey*>(view + hdr->pred_keys_offset);
        pred_k_cnt = hdr->pred_key_count;
        pred_items = reinterpret_cast<const dict::PredItem*>(view + hdr->pred_items_offset);
        pred_i_cnt = hdr->pred_item_count;

        return true;
    }

    uint32_t ComputeUserBoost(std::string_view text_utf8,
                              const std::vector<std::string>& ctx_keys,
                              bool& out_boosted) const {
        uint32_t boost = 0;
        out_boosted = false;

        std::string key(text_utf8);
        auto uit = user_unigrams.find(key);
        if (uit != user_unigrams.end() && uit->second > 0) {
            // Smooth adaptive boost so frequent user choices rise naturally
            boost = SaturatingAddU32(boost, uit->second * 400000u);
            out_boosted = true;
        }

        // Subtle contextual boost during stroke lookup
        for (size_t i = 0; i < ctx_keys.size(); ++i) {
            auto bit = user_bigrams.find(ctx_keys[i]);
            if (bit != user_bigrams.end()) {
                auto nit = bit->second.find(key);
                if (nit != bit->second.end() && nit->second > 0) {
                    uint32_t mult = static_cast<uint32_t>(i == 0 ? 1500000u : (i == 1 ? 1000000u : 600000u));
                    boost = SaturatingAddU32(boost, nit->second * mult);
                    out_boosted = true;
                }
            }
        }
        return boost;
    }

    std::vector<std::string> BuildRecentCtxKeys(const std::wstring& ctx_wide) const {
        std::vector<std::string> out;
        if (ctx_wide.empty()) return out;
        auto cps = SplitCodePoints(ctx_wide);
        // Longest suffix first (3, 2, 1)
        for (size_t n = std::min<size_t>(3, cps.size()); n >= 1; --n) {
            std::wstring sub = JoinTrailingCodePoints(cps, n);
            out.push_back(WideToUtf8(sub));
        }
        return out;
    }
};

StrokeEngine::StrokeEngine() : impl_(std::make_unique<Impl>()) {}
StrokeEngine::~StrokeEngine() = default;

bool StrokeEngine::LoadDictionary(const std::wstring& bin_path) {
    return impl_->Load(bin_path);
}

bool StrokeEngine::IsLoaded() const noexcept {
    return impl_->base != nullptr;
}

bool StrokeEngine::LoadUserDict(const std::wstring& user_dict_path) {
    HANDLE hFile = CreateFileW(
        user_dict_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(hFile, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(hFile);
        return false;
    }

    std::string content(static_cast<size_t>(sz.QuadPart), '\0');
    DWORD bytes_read = 0;
    BOOL ok = ReadFile(hFile, content.data(), static_cast<DWORD>(content.size()), &bytes_read, nullptr);
    CloseHandle(hFile);
    if (!ok || bytes_read != content.size()) {
        return false;
    }

    std::unordered_map<std::string, uint32_t> new_unigrams;
    std::unordered_map<std::string, std::unordered_map<std::string, uint32_t>> new_bigrams;

    JsonCursor jc(content);
    if (!jc.Consume('{')) return false;
    if (!jc.Consume('}')) {
        std::string key;
        while (true) {
            if (!jc.ParseString(key) || !jc.Consume(':')) return false;
            if (key == "unigrams") {
                if (!jc.Consume('{')) return false;
                if (!jc.Consume('}')) {
                    std::string word;
                    uint32_t count = 0;
                    while (true) {
                        if (!jc.ParseString(word) || !jc.Consume(':') || !jc.ParseUInt(count)) return false;
                        if (!word.empty() && count > 0) {
                            new_unigrams[std::move(word)] = std::min(count, kMaxUserCount);
                        }
                        if (jc.Consume('}')) break;
                        if (!jc.Consume(',')) return false;
                    }
                }
            } else if (key == "bigrams") {
                if (!jc.Consume('{')) return false;
                if (!jc.Consume('}')) {
                    std::string ctx;
                    while (true) {
                        if (!jc.ParseString(ctx) || !jc.Consume(':') || !jc.Consume('{')) return false;
                        if (!jc.Consume('}')) {
                            std::string nxt;
                            uint32_t count = 0;
                            while (true) {
                                if (!jc.ParseString(nxt) || !jc.Consume(':') || !jc.ParseUInt(count)) return false;
                                if (!ctx.empty() && !nxt.empty() && count > 0) {
                                    new_bigrams[ctx][std::move(nxt)] = std::min(count, kMaxUserCount);
                                }
                                if (jc.Consume('}')) break;
                                if (!jc.Consume(',')) return false;
                            }
                        }
                        if (jc.Consume('}')) break;
                        if (!jc.Consume(',')) return false;
                    }
                }
            } else {
                if (!jc.SkipValue()) return false;
            }
            if (jc.Consume('}')) break;
            if (!jc.Consume(',')) return false;
        }
    }

    impl_->user_unigrams = std::move(new_unigrams);
    impl_->user_bigrams = std::move(new_bigrams);
    impl_->user_dict_dirty = false;
    return true;
}

bool StrokeEngine::SaveUserDict(const std::wstring& user_dict_path) const {
    if (user_dict_path.empty()) return false;

    std::string out;
    out.reserve(4096);
    out.append("{\"version\":1,\"unigrams\":{");
    bool first = true;
    for (const auto& [k, v] : impl_->user_unigrams) {
        if (!first) out.push_back(',');
        first = false;
        AppendJsonEscaped(out, k);
        out.push_back(':');
        out.append(std::to_string(v));
    }
    out.append("},\"bigrams\":{");
    bool first_ctx = true;
    for (const auto& [ctx, nexts] : impl_->user_bigrams) {
        if (nexts.empty()) continue;
        if (!first_ctx) out.push_back(',');
        first_ctx = false;
        AppendJsonEscaped(out, ctx);
        out.append(":{");
        bool first_nxt = true;
        for (const auto& [nxt, v] : nexts) {
            if (!first_nxt) out.push_back(',');
            first_nxt = false;
            AppendJsonEscaped(out, nxt);
            out.push_back(':');
            out.append(std::to_string(v));
        }
        out.push_back('}');
    }
    out.append("}}\n");

    std::wstring tmp_path = user_dict_path + L".tmp";
    HANDLE hFile = CreateFileW(
        tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD written = 0;
    BOOL ok = WriteFile(hFile, out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
    if (ok) {
        FlushFileBuffers(hFile);
    }
    CloseHandle(hFile);

    if (!ok || written != out.size()) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }

    if (!MoveFileExW(tmp_path.c_str(), user_dict_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }

    impl_->user_dict_dirty = false;
    return true;
}

void StrokeEngine::ClearUserDict() {
    impl_->user_unigrams.clear();
    impl_->user_bigrams.clear();
    impl_->user_dict_dirty = false;
}

std::vector<Candidate> StrokeEngine::QueryStrokes(const StrokeCode& code, size_t max_results) const {
    if (!IsLoaded() || code.empty() || max_results == 0 || code.size() > kMaxQueryLength) {
        return {};
    }

    bool has_wildcard = false;
    for (char c : code) {
        if (c == '*') {
            has_wildcard = true;
        } else if (c < '1' || c > '5') {
            return {};
        }
    }

    std::vector<uint32_t> exact_ids;
    std::vector<uint32_t> prefix_ids;
    exact_ids.reserve(16);
    prefix_ids.reserve(std::min<size_t>(max_results * 2, 128));

    auto add_exact = [&](uint32_t eidx) {
        if (eidx >= impl_->entry_cnt) return;
        exact_ids.push_back(eidx);
    };

    auto add_prefix = [&](uint32_t eidx) {
        if (eidx >= impl_->entry_cnt) return;
        prefix_ids.push_back(eidx);
    };

    if (!has_wildcard) {
        // O(code.size()) direct full-stroke trie walk
        uint32_t cur = 0;
        for (char c : code) {
            uint32_t d = static_cast<uint32_t>(c - '1');
            uint32_t nxt = impl_->trie_nodes[cur].child[d];
            if (nxt == kNoneNode || nxt >= impl_->node_cnt) {
                return {};
            }
            cur = nxt;
        }

        const auto& node = impl_->trie_nodes[cur];
        uint32_t ex_end = std::min(node.exact_offset + static_cast<uint32_t>(node.exact_count), impl_->exact_cnt);
        for (uint32_t i = node.exact_offset; i < ex_end; ++i) {
            add_exact(impl_->trie_exact[i]);
        }

        uint32_t top_end = std::min(node.top_offset + static_cast<uint32_t>(node.top_count), impl_->top_cnt);
        for (uint32_t i = node.top_offset; i < top_end; ++i) {
            add_prefix(impl_->trie_top[i]);
        }

        // Bounded DFS fallback only if caller asks for more than precomputed top-K
        if (exact_ids.size() + prefix_ids.size() < max_results) {
            std::vector<uint32_t> stack;
            stack.reserve(64);
            for (int d = 4; d >= 0; --d) {
                uint32_t ch = node.child[d];
                if (ch != kNoneNode && ch < impl_->node_cnt) stack.push_back(ch);
            }
            size_t visits = 0;
            while (!stack.empty() && visits < kMaxDfsVisits &&
                   exact_ids.size() + prefix_ids.size() < max_results * 2) {
                uint32_t nid = stack.back();
                stack.pop_back();
                ++visits;
                const auto& n = impl_->trie_nodes[nid];
                uint32_t te = std::min(n.top_offset + static_cast<uint32_t>(n.top_count), impl_->top_cnt);
                for (uint32_t i = n.top_offset; i < te; ++i) {
                    add_prefix(impl_->trie_top[i]);
                }
                if (exact_ids.size() + prefix_ids.size() >= max_results * 2) break;
                for (int d = 4; d >= 0; --d) {
                    uint32_t ch = n.child[d];
                    if (ch != kNoneNode && ch < impl_->node_cnt) stack.push_back(ch);
                }
            }
        }
    } else {
        // Wildcard search using score-ordered beam BFS to keep worst-case `*****` well below 1 ms.
        constexpr size_t kMaxFrontierPerDepth = 96;
        struct NodeRef {
            uint32_t nid;
            uint32_t lead_score;
        };

        std::vector<NodeRef> frontier;
        frontier.reserve(kMaxFrontierPerDepth);
        frontier.push_back({ 0, impl_->NodeLeadScore(0) });
        std::vector<NodeRef> next_frontier;
        next_frontier.reserve(kMaxFrontierPerDepth * 2);

        size_t total_visits = 0;
        for (char c : code) {
            next_frontier.clear();
            for (const auto& nr : frontier) {
                if (++total_visits > kMaxWildcardVisits) break;
                const auto& node = impl_->trie_nodes[nr.nid];
                if (c == '*') {
                    for (int d = 0; d < 5; ++d) {
                        uint32_t ch = node.child[d];
                        if (ch != kNoneNode && ch < impl_->node_cnt) {
                            next_frontier.push_back({ ch, impl_->NodeLeadScore(ch) });
                        }
                    }
                } else {
                    uint32_t d = static_cast<uint32_t>(c - '1');
                    uint32_t ch = node.child[d];
                    if (ch != kNoneNode && ch < impl_->node_cnt) {
                        next_frontier.push_back({ ch, impl_->NodeLeadScore(ch) });
                    }
                }
            }
            if (next_frontier.empty()) return {};

            if (next_frontier.size() > kMaxFrontierPerDepth) {
                std::partial_sort(
                    next_frontier.begin(),
                    next_frontier.begin() + kMaxFrontierPerDepth,
                    next_frontier.end(),
                    [](const NodeRef& a, const NodeRef& b) {
                        return a.lead_score > b.lead_score;
                    });
                next_frontier.resize(kMaxFrontierPerDepth);
            }
            frontier.swap(next_frontier);
            if (total_visits > kMaxWildcardVisits) break;
        }

        // Gather exact matches across all matched frontier nodes first, then prefix top-K.
        for (const auto& nr : frontier) {
            const auto& node = impl_->trie_nodes[nr.nid];
            uint32_t ex_end = std::min(node.exact_offset + static_cast<uint32_t>(node.exact_count), impl_->exact_cnt);
            for (uint32_t i = node.exact_offset; i < ex_end; ++i) {
                add_exact(impl_->trie_exact[i]);
            }
        }
        for (const auto& nr : frontier) {
            const auto& node = impl_->trie_nodes[nr.nid];
            uint32_t top_end = std::min(node.top_offset + static_cast<uint32_t>(node.top_count), impl_->top_cnt);
            for (uint32_t i = node.top_offset; i < top_end; ++i) {
                add_prefix(impl_->trie_top[i]);
            }
        }
    }

    // Deduplicate entry IDs using fast sort + unique (no hash table heap allocs per keystroke).
    auto dedup_ids = [](std::vector<uint32_t>& ids) {
        if (ids.size() <= 1) return;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    };
    dedup_ids(exact_ids);
    dedup_ids(prefix_ids);
    if (!exact_ids.empty() && !prefix_ids.empty()) {
        std::vector<uint32_t> filtered;
        filtered.reserve(prefix_ids.size());
        size_t ei = 0;
        for (uint32_t pid : prefix_ids) {
            while (ei < exact_ids.size() && exact_ids[ei] < pid) ++ei;
            if (ei < exact_ids.size() && exact_ids[ei] == pid) continue;
            filtered.push_back(pid);
        }
        prefix_ids.swap(filtered);
    }

    const bool has_user_data = !impl_->user_unigrams.empty() || !impl_->user_bigrams.empty();
    std::vector<std::string> ctx_keys;
    if (has_user_data && !impl_->user_bigrams.empty() && !impl_->current_context.empty()) {
        ctx_keys = impl_->BuildRecentCtxKeys(impl_->current_context);
    }

    auto build_list = [&](const std::vector<uint32_t>& ids, bool is_exact) {
        std::vector<Candidate> list;
        list.reserve(ids.size());
        for (uint32_t eidx : ids) {
            const auto& entry = impl_->entries[eidx];
            std::string_view utf8 = impl_->GetString(entry.text_offset);
            if (utf8.empty()) continue;
            bool boosted = false;
            uint32_t uboost = has_user_data ? impl_->ComputeUserBoost(utf8, ctx_keys, boosted) : 0u;
            Candidate cand;
            cand.text = Utf8ToWide(utf8);
            cand.score = SaturatingAddU32(entry.base_score, uboost);
            cand.is_exact = is_exact;
            cand.is_prediction = false;
            cand.is_user_boosted = boosted;
            list.push_back(std::move(cand));
        }
        std::sort(list.begin(), list.end(), [](const Candidate& a, const Candidate& b) {
            if (a.score != b.score) return a.score > b.score;
            return a.text < b.text;
        });
        return list;
    };

    auto exact_list = build_list(exact_ids, true);
    auto prefix_list = !prefix_ids.empty() ? build_list(prefix_ids, false) : std::vector<Candidate>{};

    // Short codes (1..3 strokes): require score >= 2500 so radical/shape/Ext-B exact matches
    // never bury HK prefixes (唔, 呢, 嘅, 好, 心, 完, 快).
    // Longer codes (4+ strokes): keep all genuine non-Simplified Han exact matches (score >= 20)
    // ahead of prefix matches so everyday chars (功, 垃, 尤, 尺, 幻, 戶, 臣) always rank cleanly.
    const uint32_t kCommonExactScoreThreshold = (code.size() <= 3) ? 2500u : 20u;
    std::vector<Candidate> common_exact;
    std::vector<Candidate> rare_exact;
    common_exact.reserve(exact_list.size());
    for (auto& c : exact_list) {
        if (c.is_user_boosted || c.score >= kCommonExactScoreThreshold) {
            common_exact.push_back(std::move(c));
        } else {
            rare_exact.push_back(std::move(c));
        }
    }

    std::vector<Candidate> results;
    results.reserve(std::min(max_results, exact_list.size() + prefix_list.size()));

    for (auto& c : common_exact) {
        if (results.size() >= max_results) break;
        results.push_back(std::move(c));
    }
    for (auto& c : prefix_list) {
        if (results.size() >= max_results) break;
        results.push_back(std::move(c));
    }
    for (auto& c : rare_exact) {
        if (results.size() >= max_results) break;
        results.push_back(std::move(c));
    }

    return results;
}

std::vector<Candidate> StrokeEngine::QueryPredictions(const std::wstring& context_suffix,
                                                      size_t max_results) const {
    if (!IsLoaded() || context_suffix.empty() || max_results == 0) {
        return {};
    }

    auto cps = SplitCodePoints(context_suffix);
    if (cps.empty()) return {};

    struct MergedItem {
        uint32_t score = 0;
        bool user_boosted = false;
    };
    std::unordered_map<std::string, MergedItem> merged;

    auto merge_candidate = [&](std::string_view text_utf8, uint64_t score, bool user_boosted) {
        if (text_utf8.empty()) return;
        uint32_t clamped = ClampU32(score);
        std::string key(text_utf8);
        auto it = merged.find(key);
        if (it == merged.end()) {
            merged.emplace(std::move(key), MergedItem{ clamped, user_boosted });
        } else {
            if (clamped > it->second.score) it->second.score = clamped;
            if (user_boosted) it->second.user_boosted = true;
        }
    };

    // Check 3-char, 2-char, and 1-char suffixes (longer context gets priority multiplier)
    size_t max_n = std::min<size_t>(3, cps.size());
    for (size_t n = max_n; n >= 1; --n) {
        std::wstring ctx_wide = JoinTrailingCodePoints(cps, n);
        std::string ctx_utf8 = WideToUtf8(ctx_wide);
        if (ctx_utf8.empty()) continue;

        uint64_t mult = (n == 3) ? 6ULL : ((n == 2) ? 3ULL : 1ULL);

        // 1. Built-in prediction table (binary search by FNV-1a 64-bit hash + collision verification)
        if (impl_->pred_k_cnt > 0) {
            uint64_t h = dict::Fnv1a64(ctx_utf8.data(), static_cast<uint32_t>(ctx_utf8.size()));
            const auto* begin = impl_->pred_keys;
            const auto* end = impl_->pred_keys + impl_->pred_k_cnt;
            const auto* it = std::lower_bound(
                begin, end, h,
                [](const dict::PredKey& k, uint64_t hash) {
                    return k.ctx_hash < hash;
                });

            while (it != end && it->ctx_hash == h) {
                std::string_view key_str = impl_->GetString(it->ctx_offset);
                if (key_str == ctx_utf8) {
                    uint32_t item_end = std::min(
                        it->item_offset + static_cast<uint32_t>(it->item_count),
                        impl_->pred_i_cnt);
                    for (uint32_t i = it->item_offset; i < item_end; ++i) {
                        const auto& pi = impl_->pred_items[i];
                        std::string_view next_str = impl_->GetString(pi.text_offset);
                        merge_candidate(next_str, static_cast<uint64_t>(pi.score) * mult, false);
                    }
                    break;
                }
                ++it;
            }
        }

        // 2. Adaptive user-learned bigram/trigram transitions
        // Smooth curve: a single accidental occurrence won't override authentic HK slang
        // or 2/3-char phrase predictions; repeated choices (count >= 2) rise rapidly to #1.
        auto ubit = impl_->user_bigrams.find(ctx_utf8);
        if (ubit != impl_->user_bigrams.end()) {
            for (const auto& [nxt, count] : ubit->second) {
                uint64_t user_score = (count <= 1)
                    ? (static_cast<uint64_t>(count) * 120000ULL * mult)
                    : ((250000ULL + static_cast<uint64_t>(count) * 220000ULL) * mult);
                merge_candidate(nxt, user_score, true);
            }
        }
    }

    if (merged.empty()) return {};

    std::vector<Candidate> results;
    results.reserve(merged.size());
    for (const auto& [utf8, mi] : merged) {
        Candidate c;
        c.text = Utf8ToWide(utf8);
        c.score = mi.score;
        c.is_exact = false;
        c.is_prediction = true;
        c.is_user_boosted = mi.user_boosted;
        results.push_back(std::move(c));
    }

    std::sort(results.begin(), results.end(), [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.is_user_boosted != b.is_user_boosted) return a.is_user_boosted;
        return a.text < b.text;
    });

    if (results.size() > max_results) {
        results.resize(max_results);
    }
    return results;
}

std::wstring StrokeEngine::RecordCommit(const std::wstring& committed_text,
                                        const StrokeCode& /*used_stroke_code*/,
                                        bool enable_learning) {
    if (committed_text.empty()) {
        return impl_->current_context;
    }

    if (enable_learning) {
        std::string committed_utf8 = WideToUtf8(committed_text);
        if (!committed_utf8.empty()) {
            auto& ucnt = impl_->user_unigrams[committed_utf8];
            if (ucnt < kMaxUserCount) ++ucnt;

            if (!impl_->current_context.empty()) {
                auto cps = SplitCodePoints(impl_->current_context);
                size_t max_n = std::min<size_t>(3, cps.size());
                for (size_t n = 1; n <= max_n; ++n) {
                    std::string ctx_utf8 = WideToUtf8(JoinTrailingCodePoints(cps, n));
                    if (!ctx_utf8.empty()) {
                        auto& bcnt = impl_->user_bigrams[ctx_utf8][committed_utf8];
                        if (bcnt < kMaxUserCount) ++bcnt;
                    }
                }
            }
            impl_->user_dict_dirty = true;
        }
    }

    impl_->current_context.append(committed_text);
    impl_->current_context = TrimTrailingCodePoints(impl_->current_context, kMaxContextCodePoints);
    return impl_->current_context;
}

void StrokeEngine::ClearContext() noexcept {
    impl_->current_context.clear();
}

const std::wstring& StrokeEngine::CurrentContext() const noexcept {
    return impl_->current_context;
}

bool StrokeEngine::IsUserDictDirty() const noexcept {
    return impl_->user_dict_dirty;
}

EngineStats StrokeEngine::GetStats() const noexcept {
    EngineStats s;
    s.entry_count = impl_->entry_cnt;
    s.trie_node_count = impl_->node_cnt;
    s.pred_key_count = impl_->pred_k_cnt;
    s.pred_item_count = impl_->pred_i_cnt;
    s.user_unigrams = static_cast<uint32_t>(impl_->user_unigrams.size());
    uint64_t bsum = 0;
    for (const auto& [_, m] : impl_->user_bigrams) {
        bsum += m.size();
    }
    s.user_bigrams = ClampU32(bsum);
    return s;
}

} // namespace hkstroke
