// ============================================================================
//  JasonPark Bridge - JsonUtil.cpp
// ============================================================================
#include "JsonUtil.h"

#include <cerrno>
#include <cstdlib>

namespace jpb {
namespace {

void appendUtf8(std::string& out, uint32_t cp) {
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

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct Reader {
    std::string_view s;
    std::size_t p = 0;

    void ws() {
        while (p < s.size()) {
            char c = s[p];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++p;
            else break;
        }
    }
    bool consume(char c) {
        ws();
        if (p < s.size() && s[p] == c) { ++p; return true; }
        return false;
    }
    bool parseString(std::string& out) {
        ws();
        if (p >= s.size() || s[p] != '"') return false;
        ++p;
        out.clear();
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') return true;
            if (c != '\\') { out.push_back(c); continue; }
            if (p >= s.size()) return false;
            char e = s[p++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (p + 4 > s.size()) return false;
                    uint32_t cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        int h = hexDigit(s[p + static_cast<std::size_t>(i)]);
                        if (h < 0) return false;
                        cp = (cp << 4) | static_cast<uint32_t>(h);
                    }
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= s.size() && s[p] == '\\' &&
                        s[p + 1] == 'u') {
                        uint32_t lo = 0;
                        bool ok = true;
                        for (int i = 0; i < 4; ++i) {
                            int h = hexDigit(s[p + 2 + static_cast<std::size_t>(i)]);
                            if (h < 0) { ok = false; break; }
                            lo = (lo << 4) | static_cast<uint32_t>(h);
                        }
                        if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                            p += 6;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool skipValue() {
        ws();
        if (p >= s.size()) return false;
        char c = s[p];
        if (c == '"') {
            std::string discard;
            return parseString(discard);
        }
        if (c == '{' || c == '[') {
            char open = c;
            char close = (c == '{') ? '}' : ']';
            int depth = 0;
            while (p < s.size()) {
                char d = s[p];
                if (d == '"') {
                    std::string discard;
                    if (!parseString(discard)) return false;
                    continue;
                }
                if (d == open) ++depth;
                else if (d == close) {
                    --depth;
                    ++p;
                    if (depth == 0) return true;
                    continue;
                }
                ++p;
            }
            return false;
        }
        std::size_t start = p;
        while (p < s.size()) {
            char d = s[p];
            if (d == ',' || d == '}' || d == ']' || d == ' ' || d == '\t' || d == '\r' || d == '\n')
                break;
            ++p;
        }
        return p > start;
    }
};

}  // namespace

std::string jsonEscape(std::string_view utf8) {
    std::string out;
    out.reserve(utf8.size() + 8);
    static const char* kHex = "0123456789abcdef";
    for (unsigned char c : utf8) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0x0F]);
                    out.push_back(kHex[c & 0x0F]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

bool jsonGetRaw(std::string_view json, std::string_view key, std::string_view& rawOut) {
    Reader r{json, 0};
    if (!r.consume('{')) return false;
    r.ws();
    if (r.p < r.s.size() && r.s[r.p] == '}') return false;
    while (r.p < r.s.size()) {
        std::string k;
        if (!r.parseString(k)) return false;
        if (!r.consume(':')) return false;
        r.ws();
        std::size_t start = r.p;
        std::size_t before = r.p;
        if (!r.skipValue()) return false;
        (void)before;
        std::size_t end = r.p;
        if (k == key) {
            rawOut = json.substr(start, end - start);
            return true;
        }
        r.ws();
        if (r.p < r.s.size() && r.s[r.p] == ',') { ++r.p; continue; }
        if (r.p < r.s.size() && r.s[r.p] == '}') break;
        // tolerate missing comma
    }
    return false;
}

bool jsonGetString(std::string_view json, std::string_view key, std::string& out) {
    std::string_view raw;
    if (!jsonGetRaw(json, key, raw)) return false;
    Reader r{raw, 0};
    return r.parseString(out);
}

bool jsonGetInt(std::string_view json, std::string_view key, int64_t& out) {
    std::string_view raw;
    if (!jsonGetRaw(json, key, raw)) return false;
    std::string tmp(raw);
    if (tmp.empty()) return false;
    errno = 0;
    char* end = nullptr;
    long long v = std::strtoll(tmp.c_str(), &end, 10);
    if (errno != 0 || end == tmp.c_str() || *end != '\0') return false;
    out = static_cast<int64_t>(v);
    return true;
}

bool jsonGetBool(std::string_view json, std::string_view key, bool& out) {
    std::string_view raw;
    if (!jsonGetRaw(json, key, raw)) return false;
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\n' || raw.back() == '\r')) raw.remove_suffix(1);
    if (raw == "true") { out = true; return true; }
    if (raw == "false") { out = false; return true; }
    return false;
}

bool jsonGetStringArray(std::string_view json, std::string_view key,
                        std::vector<std::string>& out) {
    std::string_view raw;
    if (!jsonGetRaw(json, key, raw)) return false;
    Reader r{raw, 0};
    if (!r.consume('[')) return false;
    out.clear();
    r.ws();
    if (r.p < r.s.size() && r.s[r.p] == ']') return true;
    while (r.p < r.s.size()) {
        std::string item;
        if (!r.parseString(item)) return false;
        out.push_back(std::move(item));
        r.ws();
        if (r.p < r.s.size() && r.s[r.p] == ',') { ++r.p; continue; }
        if (r.p < r.s.size() && r.s[r.p] == ']') return true;
        return false;
    }
    return false;
}

}  // namespace jpb
