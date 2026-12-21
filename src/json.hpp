#pragma once
// Minimal JSON parser/serializer helper for the patcher (GitHub releases API,
// forum API and the optional website manifest). Strict enough to reject
// malformed input instead of silently producing empty release info.

#include <map>
#include <string>
#include <vector>

namespace patcher {

struct JsonValue {
    enum Type { Null, Bool, Number, String, Array, Object };

    Type type = Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<JsonValue> array;
    std::map<std::string, JsonValue> object;

    bool isNull() const { return type == Null; }
    bool isBool() const { return type == Bool; }
    bool isNumber() const { return type == Number; }
    bool isString() const { return type == String; }
    bool isArray() const { return type == Array; }
    bool isObject() const { return type == Object; }

    const JsonValue* get(const std::string& key) const;
    std::string getString(const std::string& key, const std::string& fallback = "") const;
    double getNumber(const std::string& key, double fallback = 0.0) const;
    bool getBool(const std::string& key, bool fallback = false) const;
};

bool parseJson(const std::string& text, JsonValue& out, std::string& error);
std::string jsonEscape(const std::string& s);
std::string jsonString(const std::string& s);

} // namespace patcher
