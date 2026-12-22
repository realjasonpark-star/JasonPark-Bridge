// ============================================================================
//  JasonPark Bridge - JsonUtil.h
//  Minimal JSON escape + flat-object reader used for probe output and tests.
// ============================================================================
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace jpb {

// Escapes a UTF-8 string for inclusion inside JSON double quotes. Valid UTF-8
// multibyte sequences are passed through unchanged.
std::string jsonEscape(std::string_view utf8);

// Reads a value of a top-level key from a JSON object. `rawOut` is the raw
// JSON text of the value (for strings it includes the surrounding quotes).
bool jsonGetRaw(std::string_view json, std::string_view key, std::string_view& rawOut);
bool jsonGetString(std::string_view json, std::string_view key, std::string& out);
bool jsonGetInt(std::string_view json, std::string_view key, int64_t& out);
bool jsonGetBool(std::string_view json, std::string_view key, bool& out);
bool jsonGetStringArray(std::string_view json, std::string_view key,
                        std::vector<std::string>& out);

}  // namespace jpb
