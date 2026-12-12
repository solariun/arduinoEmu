// arduinoEmu - JSON value, parser and writer (json.h).
// SPDX-License-Identifier: MIT
#include "arduinoemu/json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace arduinoemu {
namespace json {

namespace {
const Value NULL_VALUE;
}

int64_t Value::as_int(int64_t def) const {
    if (t != NUMBER || !std::isfinite(n_) || n_ > 9.2e18 || n_ < -9.2e18) return def;
    return (int64_t)n_;
}

const Value &Value::get(const std::string &key) const {
    if (t != OBJECT) return NULL_VALUE;
    for (size_t i = 0; i < members.size(); i++) if (members[i].first == key) return members[i].second;
    return NULL_VALUE;
}

bool Value::has(const std::string &key) const {
    if (t != OBJECT) return false;
    for (size_t i = 0; i < members.size(); i++) if (members[i].first == key) return true;
    return false;
}

Value &Value::set(const std::string &key, const Value &v) {
    t = OBJECT;
    for (size_t i = 0; i < members.size(); i++) if (members[i].first == key) { members[i].second = v; return members[i].second; }
    members.push_back(std::make_pair(key, v));
    return members.back().second;
}

const Value &Value::at(size_t i) const { return t == ARRAY && i < items.size() ? items[i] : NULL_VALUE; }

std::string quote(const std::string &s) {
    std::string o = "\"";
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        case '\b': o += "\\b"; break;
        case '\f': o += "\\f"; break;
        default:
            if (c < 0x20 || c == 0x7F) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
            else o += (char)c;
        }
    }
    return o + "\"";
}

std::string Value::dump() const {
    switch (t) {
    case NUL: return "null";
    case BOOL: return b_ ? "true" : "false";
    case NUMBER: {
        if (!std::isfinite(n_)) return "0";
        char b[32];
        if (n_ == std::floor(n_) && std::fabs(n_) < 9e15) snprintf(b, sizeof b, "%.0f", n_);
        else snprintf(b, sizeof b, "%.17g", n_);
        return b;
    }
    case STRING: return quote(s_);
    case ARRAY: {
        std::string o = "[";
        for (size_t i = 0; i < items.size(); i++) o += (i ? "," : "") + items[i].dump();
        return o + "]";
    }
    case OBJECT: {
        std::string o = "{";
        for (size_t i = 0; i < members.size(); i++) o += (i ? "," : "") + quote(members[i].first) + ":" + members[i].second.dump();
        return o + "}";
    }
    }
    return "null";
}

class Parser {
public:
    explicit Parser(const std::string &s) : p(s.data()), end(s.data() + s.size()) {}
    bool value(Value &v, size_t depth) {
        ws();
        if (p >= end) return fail("unexpected end");
        if (depth > MAX_DEPTH) return fail("nested too deeply");
        char c = *p;
        if (c == '{') return object(v, depth);
        if (c == '[') return array(v, depth);
        if (c == '"') { v.t = Value::STRING; return string(v.s_); }
        if (c == 't') return word("true", v, Value(true));
        if (c == 'f') return word("false", v, Value(false));
        if (c == 'n') return word("null", v, Value());
        if (c == '-' || (c >= '0' && c <= '9')) return number(v);
        return fail("unexpected character");
    }
    bool done() { ws(); return p == end; }
    std::string err;

private:
    const char *p, *end;
    size_t nodes = 0;
    bool fail(const char *e) { err = e; return false; }
    void ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++; }
    bool word(const char *w, Value &v, const Value &val) {
        size_t n = strlen(w);
        if ((size_t)(end - p) < n || strncmp(p, w, n) != 0) return fail("bad literal");
        p += n;
        v = val;
        return true;
    }
    bool number(Value &v) {
        const char *s = p;
        if (p < end && *p == '-') p++;
        while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) p++;
        std::string t(s, p);
        char *e = 0;
        double d = strtod(t.c_str(), &e);
        if (!e || *e || t.empty()) return fail("bad number");
        v = Value(d);
        return true;
    }
    static void utf8(std::string &o, uint32_t cp) {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
        else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
    }
    bool hex4(uint32_t &v) {
        if (end - p < 4) return fail("bad \\u escape");
        v = 0;
        for (int i = 0; i < 4; i++) {
            char c = *p++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return fail("bad \\u escape");
        }
        return true;
    }
    bool string(std::string &o) {
        p++;   // the opening quote
        while (p < end && *p != '"') {
            char c = *p++;
            if ((unsigned char)c < 0x20) return fail("control character in a string");
            if (c != '\\') { o += c; continue; }
            if (p >= end) return fail("unterminated string");
            char e = *p++;
            switch (e) {
            case '"': o += '"'; break;
            case '\\': o += '\\'; break;
            case '/': o += '/'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'n': o += '\n'; break;
            case 'r': o += '\r'; break;
            case 't': o += '\t'; break;
            case 'u': {
                uint32_t cp;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    const char *back = p;
                    p += 2;
                    uint32_t lo;
                    if (!hex4(lo)) return false;
                    if (lo >= 0xDC00 && lo < 0xE000) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    else p = back;   // not a low surrogate: that escape is a character of its own
                }
                utf8(o, cp);
                break;
            }
            default: return fail("bad escape");
            }
        }
        if (p >= end) return fail("unterminated string");
        p++;
        return true;
    }
    bool array(Value &v, size_t depth) {
        p++;
        v = Value::array();
        ws();
        if (p < end && *p == ']') { p++; return true; }
        for (;;) {
            Value item;
            if (!value(item, depth + 1)) return false;
            if (++nodes > MAX_NODES) return fail("too many values");
            v.items.push_back(std::move(item));
            ws();
            if (p < end && *p == ',') { p++; continue; }
            if (p < end && *p == ']') { p++; return true; }
            return fail("expected , or ]");
        }
    }
    bool object(Value &v, size_t depth) {
        p++;
        v = Value::object();
        ws();
        if (p < end && *p == '}') { p++; return true; }
        for (;;) {
            ws();
            if (p >= end || *p != '"') return fail("expected a key");
            std::string key;
            if (!string(key)) return false;
            ws();
            if (p >= end || *p != ':') return fail("expected :");
            p++;
            Value item;
            if (!value(item, depth + 1)) return false;
            if (++nodes > MAX_NODES) return fail("too many values");
            v.members.push_back(std::make_pair(std::move(key), std::move(item)));
            ws();
            if (p < end && *p == ',') { p++; continue; }
            if (p < end && *p == '}') { p++; return true; }
            return fail("expected , or }");
        }
    }
};

bool parse(const std::string &text, Value &out, std::string &err) {
    if (text.size() > MAX_TEXT) { err = "message too large"; return false; }
    Parser P(text);
    Value v;
    if (!P.value(v, 0)) { err = P.err; return false; }
    if (!P.done()) { err = "text after the value"; return false; }
    out = std::move(v);
    return true;
}

} // namespace json
} // namespace arduinoemu
