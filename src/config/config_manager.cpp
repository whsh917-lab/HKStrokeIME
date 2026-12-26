#include "config_manager.h"
#include "../common/guids.h"
#include "../common/utf_util.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hkstroke {
namespace {

// ---------------------------------------------------------------------------
// Path & File Helpers (pure Win32 wide APIs, zero external dependencies)
// ---------------------------------------------------------------------------

std::wstring TrimWide(std::wstring_view s) {
    size_t start = 0;
    while (start < s.size() &&
           (s[start] == L' ' || s[start] == L'\t' || s[start] == L'\r' || s[start] == L'\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start &&
           (s[end - 1] == L' ' || s[end - 1] == L'\t' || s[end - 1] == L'\r' || s[end - 1] == L'\n')) {
        --end;
    }
    return std::wstring(s.substr(start, end - start));
}

std::wstring NormalizeDir(std::wstring path) {
    path = TrimWide(path);
    for (wchar_t& ch : path) {
        if (ch == L'/') ch = L'\\';
    }
    while (path.size() > 1 && path.back() == L'\\') {
        // Preserve root like "C:\"
        if (path.size() == 3 && path[1] == L':') break;
        path.pop_back();
    }
    return path;
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return leaf;
    if (dir.back() == L'\\') return dir + leaf;
    return dir + L"\\" + leaf;
}

std::wstring ParentDir(const std::wstring& path) {
    std::wstring norm = NormalizeDir(path);
    if (norm.empty()) return {};
    size_t pos = norm.find_last_of(L'\\');
    if (pos == std::wstring::npos) return {};
    if (pos == 2 && norm[1] == L':') return norm.substr(0, 3);
    if (pos == 0) return norm.substr(0, 1);
    return norm.substr(0, pos);
}

bool DirExists(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool FileExists(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool EnsureDirectoryRecursive(const std::wstring& raw_dir) {
    std::wstring dir = NormalizeDir(raw_dir);
    if (dir.empty()) return false;
    if (DirExists(dir)) return true;

    std::wstring parent = ParentDir(dir);
    if (!parent.empty() && parent != dir) {
        if (!EnsureDirectoryRecursive(parent)) {
            return false;
        }
    }
    if (CreateDirectoryW(dir.c_str(), nullptr)) {
        return true;
    }
    DWORD err = GetLastError();
    return err == ERROR_ALREADY_EXISTS && DirExists(dir);
}

bool IsAbsolutePath(const std::wstring& path) {
    if (path.size() >= 2 && path[1] == L':') return true;
    if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') return true;
    return false;
}

uint64_t QueryFileWriteTime(const std::wstring& path) {
    if (path.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return 0;
    }
    ULARGE_INTEGER ui{};
    ui.LowPart = data.ftLastWriteTime.dwLowDateTime;
    ui.HighPart = data.ftLastWriteTime.dwHighDateTime;
    return ui.QuadPart;
}

bool ReadFileUtf8(const std::wstring& path, std::string& out_utf8) {
    out_utf8.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER size_li{};
    if (!GetFileSizeEx(h, &size_li) || size_li.QuadPart < 0 || size_li.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }

    size_t total = static_cast<size_t>(size_li.QuadPart);
    out_utf8.resize(total);
    size_t offset = 0;
    while (offset < total) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(total - offset, 1024 * 1024));
        DWORD read_bytes = 0;
        if (!ReadFile(h, out_utf8.data() + offset, chunk, &read_bytes, nullptr)) {
            CloseHandle(h);
            out_utf8.clear();
            return false;
        }
        if (read_bytes == 0) break;
        offset += read_bytes;
    }
    CloseHandle(h);
    out_utf8.resize(offset);

    // Strip optional UTF-8 BOM.
    if (out_utf8.size() >= 3 &&
        static_cast<unsigned char>(out_utf8[0]) == 0xEF &&
        static_cast<unsigned char>(out_utf8[1]) == 0xBB &&
        static_cast<unsigned char>(out_utf8[2]) == 0xBF) {
        out_utf8.erase(0, 3);
    }
    return true;
}

bool WriteFileAtomicUtf8(const std::wstring& path, std::string_view utf8_content) {
    std::wstring dir = ParentDir(path);
    if (!dir.empty() && !EnsureDirectoryRecursive(dir)) {
        return false;
    }

    static volatile LONG s_counter = 0;
    LONG seq = InterlockedIncrement(&s_counter);
    wchar_t suffix[64]{};
    swprintf(suffix, 64, L".tmp.%lu.%llu.%ld",
             static_cast<unsigned long>(GetCurrentProcessId()),
             static_cast<unsigned long long>(GetTickCount64()),
             static_cast<long>(seq));
    std::wstring tmp_path = path + suffix;

    HANDLE h = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    size_t offset = 0;
    const size_t total = utf8_content.size();
    bool ok = true;
    while (offset < total) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(total - offset, 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(h, utf8_content.data() + offset, chunk, &written, nullptr) || written != chunk) {
            ok = false;
            break;
        }
        offset += written;
    }

    if (ok) {
        FlushFileBuffers(h);
    }
    CloseHandle(h);

    if (!ok) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }

    if (!MoveFileExW(tmp_path.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }
    return true;
}

bool CopyFileAtomic(const std::wstring& src_path, const std::wstring& dst_path) {
    std::string data;
    if (!ReadFileUtf8(src_path, data)) {
        return false;
    }
    return WriteFileAtomicUtf8(dst_path, data);
}

// ---------------------------------------------------------------------------
// Minimal, Robust, UTF-8 Safe JSON Parser & Serializer (Zero external libs)
// ---------------------------------------------------------------------------

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool bool_val = false;
    double num_val = 0.0;
    std::string str_val;
    std::vector<JsonValue> arr_val;
    std::vector<std::pair<std::string, JsonValue>> obj_val; // preserves insertion order

    bool IsNull() const noexcept { return type == Type::Null; }
    bool IsBool() const noexcept { return type == Type::Bool; }
    bool IsNumber() const noexcept { return type == Type::Number; }
    bool IsString() const noexcept { return type == Type::String; }
    bool IsArray() const noexcept { return type == Type::Array; }
    bool IsObject() const noexcept { return type == Type::Object; }

    const JsonValue* Find(std::string_view key) const noexcept {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : obj_val) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }
};

void AppendUtf8Codepoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : src_(input) {}

    bool Parse(JsonValue& out) {
        SkipWs();
        if (!ParseValue(out, 0)) return false;
        SkipWs();
        return pos_ == src_.size();
    }

private:
    static constexpr int kMaxDepth = 64;

    void SkipWs() {
        while (pos_ < src_.size()) {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool Match(std::string_view lit) {
        if (src_.substr(pos_, lit.size()) == lit) {
            pos_ += lit.size();
            return true;
        }
        return false;
    }

    bool ParseHex4(uint32_t& out) {
        if (pos_ + 4 > src_.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = src_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(10 + c - 'A');
            else return false;
        }
        out = v;
        return true;
    }

    bool ParseString(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            unsigned char ch = static_cast<unsigned char>(src_[pos_++]);
            if (ch == '"') {
                return true;
            }
            if (ch < 0x20) {
                return false; // unescaped control char
            }
            if (ch == '\\') {
                if (pos_ >= src_.size()) return false;
                char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!ParseHex4(cp)) return false;
                        // Handle UTF-16 surrogate pairs.
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') {
                                return false;
                            }
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!ParseHex4(low) || low < 0xDC00 || low > 0xDFFF) {
                                return false;
                            }
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                            return false;
                        }
                        AppendUtf8Codepoint(out, cp);
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(static_cast<char>(ch));
            }
        }
        return false;
    }

    bool ParseNumber(double& out) {
        size_t start = pos_;
        if (pos_ < src_.size() && src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) return false;

        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            return false;
        }

        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }

        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }

        std::string token(src_.substr(start, pos_ - start));
        char* end_ptr = nullptr;
        out = std::strtod(token.c_str(), &end_ptr);
        return end_ptr == token.c_str() + token.size() && std::isfinite(out);
    }

    bool ParseArray(JsonValue& out, int depth) {
        if (depth >= kMaxDepth) return false;
        ++pos_; // skip '['
        out.type = JsonValue::Type::Array;
        out.arr_val.clear();
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            JsonValue elem;
            SkipWs();
            if (!ParseValue(elem, depth + 1)) return false;
            out.arr_val.push_back(std::move(elem));
            SkipWs();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == ']') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    bool ParseObject(JsonValue& out, int depth) {
        if (depth >= kMaxDepth) return false;
        ++pos_; // skip '{'
        out.type = JsonValue::Type::Object;
        out.obj_val.clear();
        SkipWs();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < src_.size()) {
            SkipWs();
            std::string key;
            if (!ParseString(key)) return false;
            SkipWs();
            if (pos_ >= src_.size() || src_[pos_] != ':') return false;
            ++pos_;
            SkipWs();
            JsonValue val;
            if (!ParseValue(val, depth + 1)) return false;
            out.obj_val.emplace_back(std::move(key), std::move(val));
            SkipWs();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == '}') {
                ++pos_;
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    bool ParseValue(JsonValue& out, int depth) {
        if (pos_ >= src_.size()) return false;
        char c = src_[pos_];
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return ParseString(out.str_val);
        }
        if (c == '{') return ParseObject(out, depth);
        if (c == '[') return ParseArray(out, depth);
        if (c == 't' && Match("true")) {
            out.type = JsonValue::Type::Bool;
            out.bool_val = true;
            return true;
        }
        if (c == 'f' && Match("false")) {
            out.type = JsonValue::Type::Bool;
            out.bool_val = false;
            return true;
        }
        if (c == 'n' && Match("null")) {
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            out.type = JsonValue::Type::Number;
            return ParseNumber(out.num_val);
        }
        return false;
    }

    std::string_view src_;
    size_t pos_ = 0;
};

void AppendJsonEscapedString(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char ch : s) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (ch < 0x20) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(ch));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    out.push_back('"');
}

void AppendIndent(std::string& out, int level) {
    for (int i = 0; i < level; ++i) {
        out += "  ";
    }
}

void AppendJsonKey(std::string& out, std::string_view key, int indent) {
    AppendIndent(out, indent);
    AppendJsonEscapedString(out, key);
    out += ": ";
}

void AppendJsonBool(std::string& out, std::string_view key, bool val, int indent, bool comma = true) {
    AppendJsonKey(out, key, indent);
    out += (val ? "true" : "false");
    if (comma) out += ",";
    out += "\n";
}

void AppendJsonInt(std::string& out, std::string_view key, int64_t val, int indent, bool comma = true) {
    AppendJsonKey(out, key, indent);
    out += std::to_string(val);
    if (comma) out += ",";
    out += "\n";
}

void AppendJsonFloat(std::string& out, std::string_view key, float val, int indent, bool comma = true) {
    AppendJsonKey(out, key, indent);
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(val));
    // Strip trailing zeros for clean output (e.g. 16.00 -> 16.0)
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        while (s.size() > 2 && s.back() == '0' && s[s.size() - 2] != '.') {
            s.pop_back();
        }
    }
    out += s;
    if (comma) out += ",";
    out += "\n";
}

void AppendJsonStr(std::string& out, std::string_view key, std::string_view val, int indent, bool comma = true) {
    AppendJsonKey(out, key, indent);
    AppendJsonEscapedString(out, val);
    if (comma) out += ",";
    out += "\n";
}

// ---------------------------------------------------------------------------
// Enum <-> String Converters
// ---------------------------------------------------------------------------

std::string LowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

const char* ThemeToStr(UiTheme t) {
    switch (t) {
        case UiTheme::Dark:   return "dark";
        case UiTheme::Light:  return "light";
        case UiTheme::System:
        default:              return "system";
    }
}

UiTheme ParseTheme(const JsonValue& v, UiTheme fallback) {
    if (v.IsString()) {
        std::string s = LowerAscii(v.str_val);
        if (s == "dark") return UiTheme::Dark;
        if (s == "light") return UiTheme::Light;
        if (s == "system") return UiTheme::System;
    } else if (v.IsNumber()) {
        int n = static_cast<int>(std::llround(v.num_val));
        if (n >= 0 && n <= 2) return static_cast<UiTheme>(n);
    }
    return fallback;
}

const char* LayoutToStr(UiLayout l) {
    switch (l) {
        case UiLayout::Vertical:   return "vertical";
        case UiLayout::Horizontal:
        default:                   return "horizontal";
    }
}

UiLayout ParseLayout(const JsonValue& v, UiLayout fallback) {
    if (v.IsString()) {
        std::string s = LowerAscii(v.str_val);
        if (s == "vertical") return UiLayout::Vertical;
        if (s == "horizontal") return UiLayout::Horizontal;
    } else if (v.IsNumber()) {
        int n = static_cast<int>(std::llround(v.num_val));
        if (n == 0 || n == 1) return static_cast<UiLayout>(n);
    }
    return fallback;
}

const char* InputModeToStr(InputMode m) {
    switch (m) {
        case InputMode::English: return "english";
        case InputMode::Chinese:
        default:                 return "chinese";
    }
}

InputMode ParseInputMode(const JsonValue& v, InputMode fallback) {
    if (v.IsString()) {
        std::string s = LowerAscii(v.str_val);
        if (s == "english") return InputMode::English;
        if (s == "chinese") return InputMode::Chinese;
    } else if (v.IsNumber()) {
        int n = static_cast<int>(std::llround(v.num_val));
        if (n == 0 || n == 1) return static_cast<InputMode>(n);
    }
    return fallback;
}

const char* ToggleKeyToStr(ToggleKey tk) {
    switch (tk) {
        case ToggleKey::LeftShift:  return "LeftShift";
        case ToggleKey::RightShift: return "RightShift";
        case ToggleKey::CtrlSpace:  return "CtrlSpace";
        case ToggleKey::CapsLock:   return "CapsLock";
        case ToggleKey::Shift:
        default:                    return "Shift";
    }
}

ToggleKey ParseToggleKey(const JsonValue& v, ToggleKey fallback) {
    if (v.IsString()) {
        std::string s = LowerAscii(v.str_val);
        if (s == "leftshift" || s == "left_shift" || s == "lshift") return ToggleKey::LeftShift;
        if (s == "rightshift" || s == "right_shift" || s == "rshift") return ToggleKey::RightShift;
        if (s == "ctrlspace" || s == "ctrl_space" || s == "ctrl+space") return ToggleKey::CtrlSpace;
        if (s == "capslock" || s == "caps_lock" || s == "caps") return ToggleKey::CapsLock;
        if (s == "shift") return ToggleKey::Shift;
    } else if (v.IsNumber()) {
        int n = static_cast<int>(std::llround(v.num_val));
        if (n >= 0 && n <= 4) return static_cast<ToggleKey>(n);
    }
    return fallback;
}

bool ReadBool(const JsonValue& obj, std::string_view key, bool fallback) {
    const JsonValue* v = obj.Find(key);
    return (v && v->IsBool()) ? v->bool_val : fallback;
}

int ReadInt(const JsonValue& obj, std::string_view key, int fallback) {
    const JsonValue* v = obj.Find(key);
    if (!v || !v->IsNumber()) return fallback;
    double d = v->num_val;
    if (d < static_cast<double>(std::numeric_limits<int>::min()) ||
        d > static_cast<double>(std::numeric_limits<int>::max())) {
        return fallback;
    }
    return static_cast<int>(std::llround(d));
}

uint32_t ReadUint32(const JsonValue& obj, std::string_view key, uint32_t fallback) {
    const JsonValue* v = obj.Find(key);
    if (!v || !v->IsNumber()) return fallback;
    double d = v->num_val;
    if (d < 0.0 || d > static_cast<double>(std::numeric_limits<uint32_t>::max())) {
        return fallback;
    }
    return static_cast<uint32_t>(std::llround(d));
}

float ReadFloat(const JsonValue& obj, std::string_view key, float fallback) {
    const JsonValue* v = obj.Find(key);
    if (!v || !v->IsNumber()) return fallback;
    return static_cast<float>(v->num_val);
}

// ---------------------------------------------------------------------------
// AppSettings Serialization & Deserialization
// ---------------------------------------------------------------------------

std::string SerializeSettings(const AppSettings& s) {
    std::string out;
    out.reserve(4096);
    out += "{\n";
    AppendJsonInt(out, "schema_version", s.schema_version, 1);
    AppendJsonStr(out, "theme", ThemeToStr(s.theme), 1);
    AppendJsonStr(out, "layout", LayoutToStr(s.layout), 1);
    AppendJsonFloat(out, "font_size_pt", s.font_size_pt, 1);
    AppendJsonInt(out, "opacity_percent", s.opacity_percent, 1);
    AppendJsonBool(out, "use_acrylic", s.use_acrylic, 1);
    AppendJsonInt(out, "page_size", s.page_size, 1);
    AppendJsonBool(out, "enable_prediction", s.enable_prediction, 1);
    AppendJsonBool(out, "enable_user_learn", s.enable_user_learn, 1);
    AppendJsonBool(out, "full_width_punct", s.full_width_punct, 1);
    AppendJsonBool(out, "show_mode_toast", s.show_mode_toast, 1);
    AppendJsonStr(out, "default_mode", InputModeToStr(s.default_mode), 1);

    AppendJsonKey(out, "keys", 1);
    out += "{\n";
    const KeyBindings& k = s.keys;
    AppendJsonInt(out, "key_heng", k.key_heng, 2);
    AppendJsonInt(out, "key_shu", k.key_shu, 2);
    AppendJsonInt(out, "key_pie", k.key_pie, 2);
    AppendJsonInt(out, "key_dian", k.key_dian, 2);
    AppendJsonInt(out, "key_zhe", k.key_zhe, 2);
    AppendJsonInt(out, "key_wildcard", k.key_wildcard, 2);

    AppendJsonKey(out, "selection_keys", 2);
    out += "[";
    for (size_t i = 0; i < k.selection_keys.size(); ++i) {
        if (i > 0) out += ", ";
        out += std::to_string(k.selection_keys[i]);
    }
    out += "],\n";

    AppendJsonInt(out, "key_commit_first", k.key_commit_first, 2);
    AppendJsonInt(out, "key_commit_raw", k.key_commit_raw, 2);
    AppendJsonInt(out, "key_backspace", k.key_backspace, 2);
    AppendJsonInt(out, "key_cancel", k.key_cancel, 2);
    AppendJsonInt(out, "key_prev_page", k.key_prev_page, 2);
    AppendJsonInt(out, "key_next_page", k.key_next_page, 2);
    AppendJsonInt(out, "key_prev_page_alt", k.key_prev_page_alt, 2);
    AppendJsonInt(out, "key_next_page_alt", k.key_next_page_alt, 2);
    AppendJsonStr(out, "toggle_key", ToggleKeyToStr(k.toggle_key), 2);
    AppendJsonInt(out, "shift_tap_max_ms", k.shift_tap_max_ms, 2);

    AppendJsonKey(out, "punctuation_rules", 2);
    out += "[\n";
    for (size_t i = 0; i < k.punctuation_rules.size(); ++i) {
        const PunctuationRule& r = k.punctuation_rules[i];
        std::string ascii_s(1, r.ascii_key);
        AppendIndent(out, 3);
        out += "{ \"ascii_key\": ";
        AppendJsonEscapedString(out, ascii_s);
        out += ", \"output\": ";
        AppendJsonEscapedString(out, WideToUtf8(r.output));
        out += ", \"closing_output\": ";
        AppendJsonEscapedString(out, WideToUtf8(r.closing_output));
        out += ", \"is_paired\": ";
        out += (r.is_paired ? "true" : "false");
        out += " }";
        if (i + 1 < k.punctuation_rules.size()) out += ",";
        out += "\n";
    }
    AppendIndent(out, 2);
    out += "]\n";

    AppendIndent(out, 1);
    out += "}\n";
    out += "}\n";
    return out;
}

void SanitizeSettings(AppSettings& s) {
    if (s.schema_version <= 0) s.schema_version = 1;
    if (!std::isfinite(s.font_size_pt)) s.font_size_pt = 16.0f;
    s.font_size_pt = std::clamp(s.font_size_pt, 10.0f, 36.0f);
    s.opacity_percent = static_cast<uint8_t>(std::clamp<int>(s.opacity_percent, 50, 100));
    s.page_size = std::clamp(s.page_size, 5, 9);
    s.keys.shift_tap_max_ms = std::clamp<uint32_t>(s.keys.shift_tap_max_ms, 100, 2000);

    const AppSettings def = AppSettings::MakeDefaults();
    auto ensure_vk = [](uint32_t& vk, uint32_t fallback) {
        if (vk == 0 || vk > 0xFF) vk = fallback;
    };
    ensure_vk(s.keys.key_heng, def.keys.key_heng);
    ensure_vk(s.keys.key_shu, def.keys.key_shu);
    ensure_vk(s.keys.key_pie, def.keys.key_pie);
    ensure_vk(s.keys.key_dian, def.keys.key_dian);
    ensure_vk(s.keys.key_zhe, def.keys.key_zhe);
    ensure_vk(s.keys.key_wildcard, def.keys.key_wildcard);
    ensure_vk(s.keys.key_commit_first, def.keys.key_commit_first);
    ensure_vk(s.keys.key_commit_raw, def.keys.key_commit_raw);
    ensure_vk(s.keys.key_backspace, def.keys.key_backspace);
    ensure_vk(s.keys.key_cancel, def.keys.key_cancel);
    ensure_vk(s.keys.key_prev_page, def.keys.key_prev_page);
    ensure_vk(s.keys.key_next_page, def.keys.key_next_page);
    ensure_vk(s.keys.key_prev_page_alt, def.keys.key_prev_page_alt);
    ensure_vk(s.keys.key_next_page_alt, def.keys.key_next_page_alt);

    if (s.keys.selection_keys.empty()) {
        s.keys.selection_keys = def.keys.selection_keys;
    } else if (s.keys.selection_keys.size() > 9) {
        s.keys.selection_keys.resize(9);
    }
}

bool DeserializeSettings(std::string_view utf8, AppSettings& out) {
    JsonValue root;
    JsonParser parser(utf8);
    if (!parser.Parse(root) || !root.IsObject()) {
        return false;
    }

    AppSettings s = AppSettings::MakeDefaults();
    s.schema_version = ReadInt(root, "schema_version", s.schema_version);
    if (const JsonValue* v = root.Find("theme")) s.theme = ParseTheme(*v, s.theme);
    if (const JsonValue* v = root.Find("layout")) s.layout = ParseLayout(*v, s.layout);
    s.font_size_pt = ReadFloat(root, "font_size_pt", s.font_size_pt);
    s.opacity_percent = static_cast<uint8_t>(std::clamp(ReadInt(root, "opacity_percent", s.opacity_percent), 50, 100));
    s.use_acrylic = ReadBool(root, "use_acrylic", s.use_acrylic);
    s.page_size = ReadInt(root, "page_size", s.page_size);
    s.enable_prediction = ReadBool(root, "enable_prediction", s.enable_prediction);
    s.enable_user_learn = ReadBool(root, "enable_user_learn", s.enable_user_learn);
    s.full_width_punct = ReadBool(root, "full_width_punct", s.full_width_punct);
    s.show_mode_toast = ReadBool(root, "show_mode_toast", s.show_mode_toast);
    if (const JsonValue* v = root.Find("default_mode")) s.default_mode = ParseInputMode(*v, s.default_mode);

    if (const JsonValue* keys = root.Find("keys"); keys && keys->IsObject()) {
        KeyBindings& k = s.keys;
        k.key_heng = ReadUint32(*keys, "key_heng", k.key_heng);
        k.key_shu = ReadUint32(*keys, "key_shu", k.key_shu);
        k.key_pie = ReadUint32(*keys, "key_pie", k.key_pie);
        k.key_dian = ReadUint32(*keys, "key_dian", k.key_dian);
        k.key_zhe = ReadUint32(*keys, "key_zhe", k.key_zhe);
        k.key_wildcard = ReadUint32(*keys, "key_wildcard", k.key_wildcard);

        if (const JsonValue* sel = keys->Find("selection_keys"); sel && sel->IsArray()) {
            std::vector<uint32_t> parsed_sel;
            for (const JsonValue& elem : sel->arr_val) {
                if (elem.IsNumber()) {
                    double d = elem.num_val;
                    if (d >= 1.0 && d <= 255.0) {
                        parsed_sel.push_back(static_cast<uint32_t>(std::llround(d)));
                    }
                } else if (elem.IsString() && elem.str_val.size() == 1) {
                    unsigned char ch = static_cast<unsigned char>(elem.str_val[0]);
                    parsed_sel.push_back(static_cast<uint32_t>(ch >= 'a' && ch <= 'z' ? ch - 32 : ch));
                }
                if (parsed_sel.size() >= 9) break;
            }
            if (!parsed_sel.empty()) {
                k.selection_keys = std::move(parsed_sel);
            }
        }

        k.key_commit_first = ReadUint32(*keys, "key_commit_first", k.key_commit_first);
        k.key_commit_raw = ReadUint32(*keys, "key_commit_raw", k.key_commit_raw);
        k.key_backspace = ReadUint32(*keys, "key_backspace", k.key_backspace);
        k.key_cancel = ReadUint32(*keys, "key_cancel", k.key_cancel);
        k.key_prev_page = ReadUint32(*keys, "key_prev_page", k.key_prev_page);
        k.key_next_page = ReadUint32(*keys, "key_next_page", k.key_next_page);
        k.key_prev_page_alt = ReadUint32(*keys, "key_prev_page_alt", k.key_prev_page_alt);
        k.key_next_page_alt = ReadUint32(*keys, "key_next_page_alt", k.key_next_page_alt);
        if (const JsonValue* v = keys->Find("toggle_key")) {
            k.toggle_key = ParseToggleKey(*v, k.toggle_key);
        }
        k.shift_tap_max_ms = ReadUint32(*keys, "shift_tap_max_ms", k.shift_tap_max_ms);

        if (const JsonValue* rules = keys->Find("punctuation_rules"); rules && rules->IsArray()) {
            std::vector<PunctuationRule> parsed_rules;
            parsed_rules.reserve(rules->arr_val.size());
            for (const JsonValue& item : rules->arr_val) {
                if (!item.IsObject()) continue;
                PunctuationRule r;
                if (const JsonValue* ak = item.Find("ascii_key"); ak && ak->IsString() && !ak->str_val.empty()) {
                    r.ascii_key = ak->str_val[0];
                } else {
                    continue;
                }
                if (const JsonValue* ov = item.Find("output"); ov && ov->IsString()) {
                    r.output = Utf8ToWide(ov->str_val);
                }
                if (const JsonValue* cv = item.Find("closing_output"); cv && cv->IsString()) {
                    r.closing_output = Utf8ToWide(cv->str_val);
                }
                r.is_paired = ReadBool(item, "is_paired", !r.closing_output.empty());
                if (!r.output.empty()) {
                    parsed_rules.push_back(std::move(r));
                }
            }
            k.punctuation_rules = std::move(parsed_rules);
        }
    }

    SanitizeSettings(s);
    out = std::move(s);
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// ConfigManager Implementation
// ---------------------------------------------------------------------------

std::wstring ConfigManager::ResolvePortableDir(const std::wstring& module_dir) {
    const std::wstring base = NormalizeDir(module_dir);

    // 1. Check portable_path.txt redirect next to DLL/EXE (for Google Drive / USB sync).
    const std::wstring redirect_file = JoinPath(base, L"portable_path.txt");
    if (FileExists(redirect_file)) {
        std::string raw_utf8;
        if (ReadFileUtf8(redirect_file, raw_utf8)) {
            std::wstring redirected = TrimWide(Utf8ToWide(raw_utf8));
            if (!redirected.empty()) {
                if (!IsAbsolutePath(redirected) && !base.empty()) {
                    redirected = JoinPath(base, redirected);
                }
                redirected = NormalizeDir(redirected);
                if (DirExists(redirected)) {
                    return redirected;
                }
            }
        }
    }

    // 2. Check <module_dir>\portable_data
    const std::wstring local_dir = JoinPath(base, L"portable_data");
    if (DirExists(local_dir)) {
        return local_dir;
    }

    // 3. Check <parent_dir>\portable_data
    const std::wstring parent = ParentDir(base);
    if (!parent.empty() && parent != base) {
        const std::wstring parent_dir = JoinPath(parent, L"portable_data");
        if (DirExists(parent_dir)) {
            return parent_dir;
        }
    }

    // 4. Create/use <module_dir>\portable_data
    EnsureDirectoryRecursive(local_dir);
    return local_dir;
}

std::wstring ConfigManager::ResolveDictPath(const std::wstring& module_dir) {
    const std::wstring base = NormalizeDir(module_dir);
    const std::wstring local_dict = JoinPath(JoinPath(base, L"dict"), L"hk_stroke.bin");
    if (FileExists(local_dict)) {
        return local_dict;
    }
    const std::wstring parent = ParentDir(base);
    if (!parent.empty() && parent != base) {
        const std::wstring parent_dict = JoinPath(JoinPath(parent, L"dict"), L"hk_stroke.bin");
        if (FileExists(parent_dict)) {
            return parent_dict;
        }
    }
    return local_dict;
}

void ConfigManager::SetPortableDir(const std::wstring& portable_dir) {
    portable_dir_ = NormalizeDir(portable_dir);
    last_write_time_ = 0;
}

std::wstring ConfigManager::SettingsPath() const {
    return JoinPath(portable_dir_, L"settings.json");
}

std::wstring ConfigManager::UserDictPath() const {
    return JoinPath(portable_dir_, L"user_dict.json");
}

bool ConfigManager::Load() {
    if (portable_dir_.empty()) return false;
    EnsureDirectoryRecursive(portable_dir_);

    const std::wstring path = SettingsPath();
    std::string raw_utf8;
    if (!ReadFileUtf8(path, raw_utf8)) {
        settings_ = AppSettings::MakeDefaults();
        bool saved = Save();
        last_write_time_ = QueryFileWriteTime(path);
        return saved;
    }

    AppSettings parsed;
    if (!DeserializeSettings(raw_utf8, parsed)) {
        // Corrupt file: restore factory defaults cleanly.
        settings_ = AppSettings::MakeDefaults();
        bool saved = Save();
        last_write_time_ = QueryFileWriteTime(path);
        return saved;
    }

    settings_ = std::move(parsed);
    last_write_time_ = QueryFileWriteTime(path);
    return true;
}

bool ConfigManager::Save() const {
    if (portable_dir_.empty()) return false;
    if (!EnsureDirectoryRecursive(portable_dir_)) return false;
    std::string json = SerializeSettings(settings_);
    return WriteFileAtomicUtf8(SettingsPath(), json);
}

bool ConfigManager::ResetToDefaults(bool signal_reload) {
    settings_ = AppSettings::MakeDefaults();
    bool ok = Save();
    last_write_time_ = QueryFileWriteTime(SettingsPath());
    if (ok && signal_reload) {
        SignalReloadEvent();
    }
    return ok;
}

bool ConfigManager::ReloadIfChanged() {
    if (portable_dir_.empty()) return false;
    const uint64_t current = QueryFileWriteTime(SettingsPath());
    if (current == 0 || current == last_write_time_) {
        return false;
    }
    return Load();
}

void ConfigManager::SignalReloadEvent() {
    HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, kReloadMutexOrEventName);
    if (h != nullptr) {
        SetEvent(h);
        CloseHandle(h);
    }
}

bool ConfigManager::ExportPortableBundle(const std::wstring& dest_folder) const {
    if (portable_dir_.empty() || dest_folder.empty()) return false;
    const std::wstring dest = NormalizeDir(dest_folder);
    if (!EnsureDirectoryRecursive(dest)) return false;

    const std::wstring dst_settings = JoinPath(dest, L"settings.json");
    const std::wstring dst_user_dict = JoinPath(dest, L"user_dict.json");

    // Export settings.json (from file if present, else serialized current settings).
    bool settings_ok = false;
    const std::wstring src_settings = SettingsPath();
    if (FileExists(src_settings)) {
        settings_ok = CopyFileAtomic(src_settings, dst_settings);
    } else {
        settings_ok = WriteFileAtomicUtf8(dst_settings, SerializeSettings(settings_));
    }
    if (!settings_ok) return false;

    // Export user_dict.json (copy if present, else emit clean empty JSON object).
    const std::wstring src_user_dict = UserDictPath();
    bool dict_ok = false;
    if (FileExists(src_user_dict)) {
        dict_ok = CopyFileAtomic(src_user_dict, dst_user_dict);
    } else {
        dict_ok = WriteFileAtomicUtf8(dst_user_dict, "{\n  \"schema_version\": 1,\n  \"unigrams\": {},\n  \"bigrams\": {}\n}\n");
    }
    return dict_ok;
}

bool ConfigManager::ImportPortableBundle(const std::wstring& src_folder, bool signal_reload) {
    if (portable_dir_.empty() || src_folder.empty()) return false;
    const std::wstring src = NormalizeDir(src_folder);
    if (!DirExists(src)) return false;

    const std::wstring src_settings = JoinPath(src, L"settings.json");
    if (!FileExists(src_settings)) return false;

    // Validate settings.json parses cleanly before overwriting local config.
    std::string raw_settings;
    if (!ReadFileUtf8(src_settings, raw_settings)) return false;
    AppSettings parsed;
    if (!DeserializeSettings(raw_settings, parsed)) return false;

    if (!EnsureDirectoryRecursive(portable_dir_)) return false;
    if (!WriteFileAtomicUtf8(SettingsPath(), raw_settings)) return false;

    settings_ = std::move(parsed);
    last_write_time_ = QueryFileWriteTime(SettingsPath());

    // Copy user_dict.json if present in bundle.
    const std::wstring src_user_dict = JoinPath(src, L"user_dict.json");
    if (FileExists(src_user_dict)) {
        if (!CopyFileAtomic(src_user_dict, UserDictPath())) {
            return false;
        }
    }

    if (signal_reload) {
        SignalReloadEvent();
    }
    return true;
}

bool ConfigManager::WritePortableRedirect(const std::wstring& module_dir, const std::wstring& target_dir) {
    if (module_dir.empty()) return false;
    const std::wstring redirect_file = JoinPath(NormalizeDir(module_dir), L"portable_path.txt");
    const std::wstring trimmed = NormalizeDir(target_dir);
    if (trimmed.empty()) {
        if (!FileExists(redirect_file)) return true;
        return DeleteFileW(redirect_file.c_str()) != FALSE;
    }
    if (!EnsureDirectoryRecursive(trimmed)) {
        return false;
    }
    return WriteFileAtomicUtf8(redirect_file, WideToUtf8(trimmed) + "\n");
}

} // namespace hkstroke
