// ============================================================================
//  JasonPark Bridge - BridgeConfig.cpp
// ============================================================================
#include "BridgeConfig.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <vector>

namespace jpb {
namespace {

std::string_view trimView(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::string lowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else out.push_back(c);
    }
    return out;
}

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

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Parses a double-quoted value; pos points just after the opening quote.
// Returns false on malformed escape / missing quote.
bool parseQuoted(std::string_view text, std::size_t& pos, std::string& out, std::string* error) {
    out.clear();
    while (pos < text.size()) {
        char c = text[pos++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (pos >= text.size()) {
            if (error) *error = "dangling backslash in quoted value";
            return false;
        }
        char e = text[pos++];
        switch (e) {
            case '\\': out.push_back('\\'); break;
            case '"': out.push_back('"'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case '0': out.push_back('\0'); break;
            case 'u': {
                if (pos + 4 > text.size()) {
                    if (error) *error = "short \\u escape";
                    return false;
                }
                uint32_t cp = 0;
                for (int i = 0; i < 4; ++i) {
                    int h = hexVal(text[pos + static_cast<std::size_t>(i)]);
                    if (h < 0) {
                        if (error) *error = "bad \\u escape";
                        return false;
                    }
                    cp = (cp << 4) | static_cast<uint32_t>(h);
                }
                pos += 4;
                // UTF-16 surrogate pair
                if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= text.size() && text[pos] == '\\' &&
                    text[pos + 1] == 'u') {
                    uint32_t lo = 0;
                    bool ok = true;
                    for (int i = 0; i < 4; ++i) {
                        int h = hexVal(text[pos + 2 + static_cast<std::size_t>(i)]);
                        if (h < 0) { ok = false; break; }
                        lo = (lo << 4) | static_cast<uint32_t>(h);
                    }
                    if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                        pos += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                }
                appendUtf8(out, cp);
                break;
            }
            default:
                // Unknown escape: keep the escaped character literally.
                out.push_back(e);
                break;
        }
    }
    if (error) *error = "unterminated quoted value";
    return false;
}

bool parseLongLong(std::string_view s, long long& out) {
    std::string tmp(s);
    if (tmp.empty()) return false;
    errno = 0;
    char* end = nullptr;
    long long v = std::strtoll(tmp.c_str(), &end, 0);
    if (errno != 0 || end == tmp.c_str() || *end != '\0') return false;
    out = v;
    return true;
}

}  // namespace

std::string iniEscape(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char c : value) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\0': out += "\\0"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

bool parseBoolValue(std::string_view text, bool& out) {
    std::string v = lowerAscii(trimView(text));
    if (v == "1" || v == "true" || v == "yes" || v == "on") { out = true; return true; }
    if (v == "0" || v == "false" || v == "no" || v == "off" || v.empty()) { out = false; return true; }
    return false;
}

bool isValidArch(std::string_view arch) {
    std::string v = lowerAscii(trimView(arch));
    return v == "x86" || v == "x64";
}

std::string normalizeArch(std::string_view arch) {
    std::string v = lowerAscii(trimView(arch));
    if (v == "x86" || v == "32" || v == "win32" || v == "i386") return "x86";
    if (v == "x64" || v == "64" || v == "win64" || v == "x86_64" || v == "amd64") return "x64";
    return v;
}

bool isValidUidHex(std::string_view uid) {
    if (uid.size() != 32) return false;
    for (char c : uid) {
        if (hexVal(c) < 0) return false;
    }
    return true;
}

std::string normalizeEditorMode(std::string_view mode) {
    std::string v = lowerAscii(trimView(mode));
    if (v == "embedded" || v == "embed" || v == "attached" || v == "inprocess" ||
        v == "in-process")
        return "embedded";
    // Anything else (including empty) falls back to the stable default.
    return "detached";
}

bool isDetachedEditorMode(const BridgeConfig& cfg) {
    return normalizeEditorMode(cfg.editorMode) == "detached";
}

bool parseBridgeIni(std::string_view text, BridgeConfig& out, std::string* error) {
    BridgeConfig cfg;
    // Strip UTF-8 BOM
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }

    std::size_t lineNo = 0;
    std::size_t pos = 0;
    auto setError = [&](const std::string& msg) {
        if (error) *error = "line " + std::to_string(lineNo) + ": " + msg;
        return false;
    };

    while (pos <= text.size()) {
        std::size_t nl = text.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? text.substr(pos)
                                                                : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() + 1 : nl + 1;
        ++lineNo;
        line = trimView(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[') {
            // Section header: accepted and ignored (all keys share one namespace).
            if (line.back() != ']') return setError("malformed section header");
            continue;
        }
        std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) return setError("expected key = value");
        std::string key = lowerAscii(trimView(line.substr(0, eq)));
        std::string_view raw = trimView(line.substr(eq + 1));
        std::string value;
        if (!raw.empty() && raw[0] == '"') {
            std::size_t qpos = 1;
            if (!parseQuoted(raw, qpos, value, error)) return false;
            // only whitespace or comment may follow the closing quote
            std::string_view rest = trimView(raw.substr(qpos));
            if (!rest.empty() && rest[0] != '#' && rest[0] != ';')
                return setError("trailing characters after quoted value");
        } else {
            // Unquoted: strip an inline comment introduced by whitespace + #/;
            for (std::size_t i = 0; i < raw.size(); ++i) {
                if ((raw[i] == '#' || raw[i] == ';') && i > 0 &&
                    (raw[i - 1] == ' ' || raw[i - 1] == '\t')) {
                    raw = trimView(raw.substr(0, i));
                    break;
                }
            }
            value.assign(raw);
        }

        auto parseIntField = [&](int& dst) {
            long long v = 0;
            if (!parseLongLong(value, v)) return setError("invalid integer for '" + key + "'");
            if (v < -2147483648LL || v > 4294967295LL)
                return setError("integer out of range for '" + key + "'");
            dst = static_cast<int>(v);
            return true;
        };
        auto parseBoolField = [&](bool& dst) {
            if (!parseBoolValue(value, dst)) return setError("invalid boolean for '" + key + "'");
            return true;
        };

        if (key == "dll_path") cfg.dllPath = value;
        else if (key == "arch") cfg.arch = normalizeArch(value);
        else if (key == "name") cfg.name = value;
        else if (key == "vendor") cfg.vendor = value;
        else if (key == "uid") {
            for (char& c : value) {
                if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
            }
            cfg.uid = value;
        }
        else if (key == "category") cfg.category = value;
        else if (key == "inputs") { if (!parseIntField(cfg.inputs)) return false; }
        else if (key == "outputs") { if (!parseIntField(cfg.outputs)) return false; }
        else if (key == "double_precision") { if (!parseBoolField(cfg.doublePrecision)) return false; }
        else if (key == "sandbox_x64") { if (!parseBoolField(cfg.sandboxX64)) return false; }
        else if (key == "editor_mode") cfg.editorMode = normalizeEditorMode(value);
        else if (key == "version") cfg.version = value;
        else if (key == "product") cfg.product = value;
        else if (key == "vst2_unique_id") { if (!parseIntField(cfg.vst2UniqueId)) return false; }
        else if (key == "num_params") { if (!parseIntField(cfg.numParams)) return false; }
        else if (key == "num_programs") { if (!parseIntField(cfg.numPrograms)) return false; }
        else if (key == "flags") {
            long long v = 0;
            if (!parseLongLong(value, v)) return setError("invalid integer for 'flags'");
            cfg.vst2Flags = static_cast<uint32_t>(v);
        }
        else if (key == "vendor_version") { if (!parseIntField(cfg.vendorVersion)) return false; }
        else if (key == "plug_category") { if (!parseIntField(cfg.plugCategory)) return false; }
        else if (key == "is_synth") { if (!parseBoolField(cfg.isSynth)) return false; }
        else if (key == "has_editor") { if (!parseBoolField(cfg.hasEditor)) return false; }
        else if (key == "initial_delay") { if (!parseIntField(cfg.initialDelay)) return false; }
        else if (key == "tail_size") { if (!parseIntField(cfg.tailSize)) return false; }
        else if (key == "editor_width") { if (!parseIntField(cfg.editorWidth)) return false; }
        else if (key == "editor_height") { if (!parseIntField(cfg.editorHeight)) return false; }
        else if (key == "rt_timeout_ms") { if (!parseIntField(cfg.rtTimeoutMs)) return false; }
        else if (key == "ctrl_timeout_ms") { if (!parseIntField(cfg.ctrlTimeoutMs)) return false; }
        else if (key == "helper_dir") cfg.helperDir = value;
        else {
            // Unknown keys are ignored for forward compatibility (do not fail).
        }
    }

    if (cfg.arch.empty()) cfg.arch = "x86";
    if (!isValidArch(cfg.arch)) return setError("arch must be 'x86' or 'x64'");
    if (cfg.inputs < 0 || cfg.inputs > 8) return setError("inputs must be 0..8");
    if (cfg.outputs < 0 || cfg.outputs > 8) return setError("outputs must be 0..8");
    if (cfg.rtTimeoutMs < 10 || cfg.rtTimeoutMs > 60000) cfg.rtTimeoutMs = 250;
    if (cfg.ctrlTimeoutMs < 100 || cfg.ctrlTimeoutMs > 120000) cfg.ctrlTimeoutMs = 5000;
    cfg.editorMode = normalizeEditorMode(cfg.editorMode);
    if (cfg.category.empty()) cfg.category = cfg.isSynth ? "Instrument|Synth" : "Fx";

    out = cfg;
    return true;
}

std::string serializeBridgeIni(const BridgeConfig& cfg) {
    std::string s;
    auto str = [&](const char* key, const std::string& v) {
        s += key;
        s += " = \"";
        s += iniEscape(v);
        s += "\"\r\n";
    };
    auto num = [&](const char* key, long long v) {
        s += key;
        s += " = ";
        s += std::to_string(v);
        s += "\r\n";
    };
    auto bl = [&](const char* key, bool v) {
        s += key;
        s += " = ";
        s += (v ? "1" : "0");
        s += "\r\n";
    };

    s += "# JasonPark Bridge configuration (UTF-8)\r\n";
    s += "# Generated by JasonPark Bridge Builder. Edit with care.\r\n";
    s += "[plugin]\r\n";
    str("dll_path", cfg.dllPath);
    str("arch", cfg.arch);
    str("name", cfg.name);
    str("vendor", cfg.vendor);
    str("uid", cfg.uid);
    str("category", cfg.category);
    num("inputs", cfg.inputs);
    num("outputs", cfg.outputs);
    bl("double_precision", cfg.doublePrecision);
    bl("sandbox_x64", cfg.sandboxX64);
    str("editor_mode", normalizeEditorMode(cfg.editorMode));
    s += "\r\n[metadata]\r\n";
    str("version", cfg.version);
    str("product", cfg.product);
    num("vst2_unique_id", cfg.vst2UniqueId);
    num("num_params", cfg.numParams);
    num("num_programs", cfg.numPrograms);
    num("flags", static_cast<long long>(cfg.vst2Flags));
    num("vendor_version", cfg.vendorVersion);
    num("plug_category", cfg.plugCategory);
    bl("is_synth", cfg.isSynth);
    bl("has_editor", cfg.hasEditor);
    num("initial_delay", cfg.initialDelay);
    num("tail_size", cfg.tailSize);
    num("editor_width", cfg.editorWidth);
    num("editor_height", cfg.editorHeight);
    s += "\r\n[timeouts]\r\n";
    num("rt_timeout_ms", cfg.rtTimeoutMs);
    num("ctrl_timeout_ms", cfg.ctrlTimeoutMs);
    str("helper_dir", cfg.helperDir);
    return s;
}

}  // namespace jpb
