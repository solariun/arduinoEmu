// arduinoEmu - a small JSON value with a parser and a writer, for the Debug Adapter Protocol. The parser takes
// untrusted input: its depth and the text it accepts are bounded, a malformed text is an error, never a crash.
// SPDX-License-Identifier: MIT
#ifndef ARDUINOEMU_JSON_H
#define ARDUINOEMU_JSON_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace arduinoemu {
namespace json {

class Value {
public:
    enum Type { NUL, BOOL, NUMBER, STRING, ARRAY, OBJECT };
    Value() {}
    Value(bool b) : t(BOOL), b_(b) {}
    Value(int n) : t(NUMBER), n_(n) {}
    Value(int64_t n) : t(NUMBER), n_((double)n) {}
    Value(uint32_t n) : t(NUMBER), n_(n) {}
    Value(double n) : t(NUMBER), n_(n) {}
    Value(const char *s) : t(STRING), s_(s) {}
    Value(const std::string &s) : t(STRING), s_(s) {}
    static Value array() { Value v; v.t = ARRAY; return v; }
    static Value object() { Value v; v.t = OBJECT; return v; }

    Type type() const { return t; }
    bool is_null() const { return t == NUL; }
    bool is_object() const { return t == OBJECT; }
    bool is_array() const { return t == ARRAY; }
    bool is_string() const { return t == STRING; }
    bool is_number() const { return t == NUMBER; }
    bool as_bool(bool def = false) const { return t == BOOL ? b_ : def; }
    double as_number(double def = 0) const { return t == NUMBER ? n_ : def; }
    int64_t as_int(int64_t def = 0) const;
    std::string as_string(const std::string &def = "") const { return t == STRING ? s_ : def; }

    // object access: get() returns a null value when the key is missing (or this is not an object)
    const Value &get(const std::string &key) const;
    bool has(const std::string &key) const;
    Value &set(const std::string &key, const Value &v);
    // array access
    size_t size() const { return t == ARRAY ? items.size() : t == OBJECT ? members.size() : 0; }
    const Value &at(size_t i) const;
    Value &push(const Value &v) { t = ARRAY; items.push_back(v); return items.back(); }
    const std::vector<std::pair<std::string, Value> > &object_members() const { return members; }

    std::string dump() const;

private:
    Type t = NUL;
    bool b_ = false;
    double n_ = 0;
    std::string s_;
    std::vector<Value> items;
    std::vector<std::pair<std::string, Value> > members;
    friend class Parser;
};

static const size_t MAX_DEPTH = 64;          // nesting of arrays / objects
static const size_t MAX_TEXT = 16u << 20;    // a message larger than this is refused
static const size_t MAX_NODES = 1u << 20;    // values in one message (a 16 MiB "[[],[],...]" would build gigabytes)

// false (with err) on malformed or oversized input
bool parse(const std::string &text, Value &out, std::string &err);
std::string quote(const std::string &s);     // a JSON string literal

} // namespace json
} // namespace arduinoemu

#endif
