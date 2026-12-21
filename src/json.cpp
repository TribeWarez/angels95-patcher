#include "json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace patcher {

const JsonValue* JsonValue::get(const std::string& key) const {
    if (type != Object) return nullptr;
    auto it = object.find(key);
    return it == object.end() ? nullptr : &it->second;
}

std::string JsonValue::getString(const std::string& key, const std::string& fallback) const {
    const JsonValue* v = get(key);
    return (v && v->isString()) ? v->string : fallback;
}

double JsonValue::getNumber(const std::string& key, double fallback) const {
    const JsonValue* v = get(key);
    return (v && v->isNumber()) ? v->number : fallback;
}

bool JsonValue::getBool(const std::string& key, bool fallback) const {
    const JsonValue* v = get(key);
    return (v && v->isBool()) ? v->boolean : fallback;
}

namespace {

class Parser {
public:
    Parser(const std::string& text) : m_s(text), m_i(0), m_depth(0) {}

    bool parse(JsonValue& out, std::string& err) {
        skipWs();
        if (!parseValue(out)) {
            err = m_err.empty() ? "invalid JSON" : m_err;
            return false;
        }
        skipWs();
        if (m_i != m_s.size()) {
            err = "trailing characters after JSON value at byte " + std::to_string(m_i);
            return false;
        }
        return true;
    }

private:
    const std::string& m_s;
    size_t m_i;
    int m_depth;
    std::string m_err;

    void skipWs() {
        while (m_i < m_s.size()) {
            char c = m_s[m_i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++m_i;
            else break;
        }
    }

    bool fail(const std::string& msg) {
        if (m_err.empty()) m_err = msg + " at byte " + std::to_string(m_i);
        return false;
    }

    static void appendUtf8(std::string& out, unsigned cp) {
        if (cp <= 0x7fu) {
            out.push_back((char)cp);
        } else if (cp <= 0x7ffu) {
            out.push_back((char)(0xc0u | (cp >> 6)));
            out.push_back((char)(0x80u | (cp & 0x3fu)));
        } else if (cp <= 0xffffu) {
            out.push_back((char)(0xe0u | (cp >> 12)));
            out.push_back((char)(0x80u | ((cp >> 6) & 0x3fu)));
            out.push_back((char)(0x80u | (cp & 0x3fu)));
        } else {
            out.push_back((char)(0xf0u | (cp >> 18)));
            out.push_back((char)(0x80u | ((cp >> 12) & 0x3fu)));
            out.push_back((char)(0x80u | ((cp >> 6) & 0x3fu)));
            out.push_back((char)(0x80u | (cp & 0x3fu)));
        }
    }

    bool parseHex4(unsigned& out) {
        if (m_i + 4 > m_s.size()) return fail("truncated \\u escape");
        out = 0;
        for (int k = 0; k < 4; ++k) {
            char c = m_s[m_i++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') out |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= (unsigned)(c - 'A' + 10);
            else return fail("invalid hex digit in \\u escape");
        }
        return true;
    }

    bool parseString(std::string& out) {
        if (m_i >= m_s.size() || m_s[m_i] != '"') return fail("expected string");
        ++m_i;
        out.clear();
        while (m_i < m_s.size()) {
            unsigned char c = (unsigned char)m_s[m_i++];
            if (c == '"') return true;
            if (c < 0x20) return fail("unescaped control character in string");
            if (c != '\\') {
                out.push_back((char)c);
                continue;
            }
            if (m_i >= m_s.size()) return fail("truncated escape");
            char e = m_s[m_i++];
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
                    unsigned cp = 0;
                    if (!parseHex4(cp)) return false;
                    if (cp >= 0xd800u && cp <= 0xdbffu) {
                        if (m_i + 2 <= m_s.size() && m_s[m_i] == '\\' && m_s[m_i + 1] == 'u') {
                            m_i += 2;
                            unsigned low = 0;
                            if (!parseHex4(low)) return false;
                            if (low >= 0xdc00u && low <= 0xdfffu) {
                                cp = 0x10000u + ((cp - 0xd800u) << 10) + (low - 0xdc00u);
                            } else {
                                cp = 0xfffdu;
                            }
                        } else {
                            cp = 0xfffdu;
                        }
                    } else if (cp >= 0xdc00u && cp <= 0xdfffu) {
                        cp = 0xfffdu;
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return fail("invalid escape character");
            }
        }
        return fail("unterminated string");
    }

    bool parseNumber(JsonValue& out) {
        size_t start = m_i;
        if (m_i < m_s.size() && m_s[m_i] == '-') ++m_i;
        if (m_i >= m_s.size() || !(m_s[m_i] >= '0' && m_s[m_i] <= '9')) return fail("invalid number");
        if (m_s[m_i] == '0') {
            ++m_i;
        } else {
            while (m_i < m_s.size() && m_s[m_i] >= '0' && m_s[m_i] <= '9') ++m_i;
        }
        if (m_i < m_s.size() && m_s[m_i] == '.') {
            ++m_i;
            if (m_i >= m_s.size() || !(m_s[m_i] >= '0' && m_s[m_i] <= '9')) return fail("invalid number fraction");
            while (m_i < m_s.size() && m_s[m_i] >= '0' && m_s[m_i] <= '9') ++m_i;
        }
        if (m_i < m_s.size() && (m_s[m_i] == 'e' || m_s[m_i] == 'E')) {
            ++m_i;
            if (m_i < m_s.size() && (m_s[m_i] == '+' || m_s[m_i] == '-')) ++m_i;
            if (m_i >= m_s.size() || !(m_s[m_i] >= '0' && m_s[m_i] <= '9')) return fail("invalid number exponent");
            while (m_i < m_s.size() && m_s[m_i] >= '0' && m_s[m_i] <= '9') ++m_i;
        }
        std::string num = m_s.substr(start, m_i - start);
        char* end = nullptr;
        double v = std::strtod(num.c_str(), &end);
        if (!end || *end != '\0' || !std::isfinite(v)) return fail("number out of range");
        out.type = JsonValue::Number;
        out.number = v;
        return true;
    }

    bool parseValue(JsonValue& out) {
        if (++m_depth > 100) return fail("JSON nesting too deep");
        bool ok = false;
        if (m_i >= m_s.size()) {
            --m_depth;
            return fail("unexpected end of JSON");
        }
        char c = m_s[m_i];
        if (c == '{') {
            ok = parseObject(out);
        } else if (c == '[') {
            ok = parseArray(out);
        } else if (c == '"') {
            out.type = JsonValue::String;
            ok = parseString(out.string);
        } else if (c == 't' && m_s.compare(m_i, 4, "true") == 0) {
            m_i += 4;
            out.type = JsonValue::Bool;
            out.boolean = true;
            ok = true;
        } else if (c == 'f' && m_s.compare(m_i, 5, "false") == 0) {
            m_i += 5;
            out.type = JsonValue::Bool;
            out.boolean = false;
            ok = true;
        } else if (c == 'n' && m_s.compare(m_i, 4, "null") == 0) {
            m_i += 4;
            out.type = JsonValue::Null;
            ok = true;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            ok = parseNumber(out);
        } else {
            ok = fail("unexpected character in JSON");
        }
        --m_depth;
        return ok;
    }

    bool parseObject(JsonValue& out) {
        ++m_i; // {
        out.type = JsonValue::Object;
        out.object.clear();
        skipWs();
        if (m_i < m_s.size() && m_s[m_i] == '}') {
            ++m_i;
            return true;
        }
        for (;;) {
            skipWs();
            if (m_i >= m_s.size() || m_s[m_i] != '"') return fail("expected object key");
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (m_i >= m_s.size() || m_s[m_i] != ':') return fail("expected ':'");
            ++m_i;
            skipWs();
            JsonValue val;
            if (!parseValue(val)) return false;
            out.object[key] = std::move(val);
            skipWs();
            if (m_i >= m_s.size()) return fail("unterminated object");
            if (m_s[m_i] == ',') {
                ++m_i;
                continue;
            }
            if (m_s[m_i] == '}') {
                ++m_i;
                return true;
            }
            return fail("expected ',' or '}'");
        }
    }

    bool parseArray(JsonValue& out) {
        ++m_i; // [
        out.type = JsonValue::Array;
        out.array.clear();
        skipWs();
        if (m_i < m_s.size() && m_s[m_i] == ']') {
            ++m_i;
            return true;
        }
        for (;;) {
            skipWs();
            JsonValue val;
            if (!parseValue(val)) return false;
            out.array.push_back(std::move(val));
            skipWs();
            if (m_i >= m_s.size()) return fail("unterminated array");
            if (m_s[m_i] == ',') {
                ++m_i;
                continue;
            }
            if (m_s[m_i] == ']') {
                ++m_i;
                return true;
            }
            return fail("expected ',' or ']'");
        }
    }
};

} // namespace

bool parseJson(const std::string& text, JsonValue& out, std::string& error) {
    Parser p(text);
    return p.parse(out, error);
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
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
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
        }
    }
    return out;
}

std::string jsonString(const std::string& s) {
    return "\"" + jsonEscape(s) + "\"";
}

} // namespace patcher
