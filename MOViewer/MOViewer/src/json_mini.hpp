// 極簡 JSON 解析器（只給 UI <-> 核心的小型指令訊息用）。
// 輸出的大型 JSON 由各處直接組字串，不經過這裡，避免多餘的記憶體副本。
#pragma once
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace mo {

class Json {
public:
    enum Type { Null, Bool, Num, Str, Arr, Obj };

    Type type = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    const Json& operator[](const std::string& key) const {
        static const Json kNull;
        for (const auto& kv : obj)
            if (kv.first == key) return kv.second;
        return kNull;
    }
    bool has(const std::string& key) const {
        for (const auto& kv : obj)
            if (kv.first == key) return true;
        return false;
    }
    int asInt(int def = 0) const { return type == Num ? static_cast<int>(num) : def; }
    std::string asString(const std::string& def = {}) const { return type == Str ? str : def; }

    static Json parse(const std::string& s) {
        size_t i = 0;
        Json v = parseValue(s, i);
        skipWs(s, i);
        if (i != s.size()) throw std::runtime_error("JSON: 多餘的結尾字元");
        return v;
    }

private:
    static void skipWs(const std::string& s, size_t& i) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }
    static void appendUtf8(std::string& out, unsigned cp) {
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    static unsigned hex4(const std::string& s, size_t& i) {
        if (i + 4 > s.size()) throw std::runtime_error("JSON: \\u 不完整");
        unsigned v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else throw std::runtime_error("JSON: 非法 \\u");
        }
        return v;
    }
    static std::string parseString(const std::string& s, size_t& i) {
        ++i;  // opening quote
        std::string out;
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (c != '\\') { out += c; continue; }
            if (i >= s.size()) break;
            char e = s[i++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    unsigned cp = hex4(s, i);
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                        i += 2;
                        unsigned lo = hex4(s, i);
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: out += e;  // " \ /
            }
        }
        if (i >= s.size()) throw std::runtime_error("JSON: 字串未結束");
        ++i;  // closing quote
        return out;
    }
    static Json parseValue(const std::string& s, size_t& i) {
        skipWs(s, i);
        if (i >= s.size()) throw std::runtime_error("JSON: 意外結束");
        Json v;
        char c = s[i];
        if (c == '{') {
            v.type = Obj;
            ++i;
            skipWs(s, i);
            if (i < s.size() && s[i] == '}') { ++i; return v; }
            while (true) {
                skipWs(s, i);
                if (i >= s.size() || s[i] != '"') throw std::runtime_error("JSON: 需要字串鍵");
                std::string k = parseString(s, i);
                skipWs(s, i);
                if (i >= s.size() || s[i] != ':') throw std::runtime_error("JSON: 需要 ':'");
                ++i;
                v.obj.emplace_back(std::move(k), parseValue(s, i));
                skipWs(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; break; }
                throw std::runtime_error("JSON: 物件格式錯誤");
            }
        } else if (c == '[') {
            v.type = Arr;
            ++i;
            skipWs(s, i);
            if (i < s.size() && s[i] == ']') { ++i; return v; }
            while (true) {
                v.arr.push_back(parseValue(s, i));
                skipWs(s, i);
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; break; }
                throw std::runtime_error("JSON: 陣列格式錯誤");
            }
        } else if (c == '"') {
            v.type = Str;
            v.str = parseString(s, i);
        } else if (s.compare(i, 4, "true") == 0) {
            v.type = Bool; v.b = true; i += 4;
        } else if (s.compare(i, 5, "false") == 0) {
            v.type = Bool; v.b = false; i += 5;
        } else if (s.compare(i, 4, "null") == 0) {
            i += 4;
        } else {
            const char* st = s.c_str() + i;
            char* en = nullptr;
            v.num = std::strtod(st, &en);
            if (en == st) throw std::runtime_error("JSON: 無法解析的值");
            v.type = Num;
            i += static_cast<size_t>(en - st);
        }
        return v;
    }
};

// 跳脫字串並附加到 out（含前後引號）
inline void jsonAppendString(std::string& out, const std::string& s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else out += static_cast<char>(c);
        }
    }
    out += '"';
}

}  // namespace mo
