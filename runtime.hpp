#pragma once
#include <iostream>
#include <vector>
#include <string>
#include <variant>
#include <memory>
#include <unordered_map>
#include <stdexcept>
#include <cmath>
#include <limits>
#include <cstdio>
#include <sstream>

namespace ccash {

// Sandbox limits (Zero-UB resource protection)
constexpr size_t MAX_STEPS       = 50'000'000;
constexpr size_t MAX_CONTAINER   = 1'000'000;
constexpr size_t MAX_STRING_LEN  = 10'000'000;

struct RuntimeError : public std::runtime_error {
    int line;
    RuntimeError(int ln, const std::string& msg)
        : std::runtime_error("[Line " + std::to_string(ln) + "] " + msg), line(ln) {}
};

struct Uninit {};
struct Value;
using CArray = std::vector<Value>;

struct CMap {
    std::vector<std::string> order;
    std::unordered_map<std::string, Value> data;
};

struct CStruct {
    std::string type_name;
    std::vector<std::string> field_order;
    std::unordered_map<std::string, Value> fields;
};

using ArrayPtr  = std::shared_ptr<CArray>;
using MapPtr    = std::shared_ptr<CMap>;
using StructPtr = std::shared_ptr<CStruct>;

struct Value {
    std::variant<Uninit, int64_t, double, char, std::string, ArrayPtr, MapPtr, StructPtr> v;

    Value() : v(Uninit{}) {}
    Value(int x) : v(static_cast<int64_t>(x)) {}
    Value(int64_t x) : v(x) {}
    Value(double x) : v(x) {}
    Value(bool x) : v(static_cast<int64_t>(x ? 1 : 0)) {}
    Value(char x) : v(x) {}
    Value(const char* x) : v(std::string(x)) {}
    Value(std::string x) : v(std::move(x)) {}
    Value(ArrayPtr x) : v(std::move(x)) {}
    Value(MapPtr x) : v(std::move(x)) {}
    Value(StructPtr x) : v(std::move(x)) {}

    bool is_uninit() const { return std::holds_alternative<Uninit>(v); }
    bool is_int()    const { return std::holds_alternative<int64_t>(v); }
    bool is_float()  const { return std::holds_alternative<double>(v); }
    bool is_char()   const { return std::holds_alternative<char>(v); }
    bool is_str()    const { return std::holds_alternative<std::string>(v); }
    bool is_arr()    const { return std::holds_alternative<ArrayPtr>(v); }
    bool is_map()    const { return std::holds_alternative<MapPtr>(v); }
    bool is_struct() const { return std::holds_alternative<StructPtr>(v); }

    void require_init(int ln, const char* name = "value") const {
        if (is_uninit()) {
            throw RuntimeError(ln, std::string("Uninitialized Variable Safety Error: Read of uninitialized ") + name);
        }
    }

    int64_t as_int(int ln) const {
        require_init(ln);
        if (is_int()) return std::get<int64_t>(v);
        if (is_float()) return static_cast<int64_t>(std::get<double>(v));
        if (is_char()) return static_cast<int64_t>(std::get<char>(v));
        throw RuntimeError(ln, "Type Error: Expected numeric value");
    }

    double as_float(int ln) const {
        require_init(ln);
        if (is_float()) return std::get<double>(v);
        if (is_int()) return static_cast<double>(std::get<int64_t>(v));
        throw RuntimeError(ln, "Type Error: Expected numeric value");
    }

    bool as_bool(int ln) const {
        require_init(ln);
        if (is_int()) return std::get<int64_t>(v) != 0;
        if (is_float()) return std::get<double>(v) != 0.0;
        if (is_char()) return std::get<char>(v) != '\0';
        if (is_str()) return !std::get<std::string>(v).empty();
        if (is_arr()) return !std::get<ArrayPtr>(v)->empty();
        if (is_map()) return !std::get<MapPtr>(v)->data.empty();
        if (is_struct()) return true;
        return false;
    }

    std::string to_string(int ln = 0, bool quote_str = false) const {
        if (is_uninit()) throw RuntimeError(ln, "Uninitialized Variable Safety Error");
        if (is_int()) return std::to_string(std::get<int64_t>(v));
        if (is_float()) {
            std::ostringstream oss;
            oss << std::get<double>(v);
            return oss.str();
        }
        if (is_char()) return std::string(1, std::get<char>(v));
        if (is_str()) {
            const auto& s = std::get<std::string>(v);
            return quote_str ? ("\"" + s + "\"") : s;
        }
        if (is_arr()) {
            const auto& arr = *std::get<ArrayPtr>(v);
            std::string out = "[";
            for (size_t i = 0; i < arr.size(); ++i) {
                if (i > 0) out += ", ";
                out += arr[i].to_string(ln, true);
            }
            return out + "]";
        }
        if (is_map()) {
            const auto& m = *std::get<MapPtr>(v);
            std::string out = "{";
            for (size_t i = 0; i < m.order.size(); ++i) {
                if (i > 0) out += ", ";
                const auto& k = m.order[i];
                out += "\"" + k + "\": " + m.data.at(k).to_string(ln, true);
            }
            return out + "}";
        }
        if (is_struct()) {
            const auto& st = *std::get<StructPtr>(v);
            std::string out = st.type_name + " { ";
            for (size_t i = 0; i < st.field_order.size(); ++i) {
                if (i > 0) out += ", ";
                const auto& k = st.field_order[i];
                const auto& fv = st.fields.at(k);
                out += k + ": " + (fv.is_uninit() ? "<uninit>" : fv.to_string(ln, true));
            }
            return out + " }";
        }
        return "";
    }
};

// Execution step guard
inline void tick(int ln) {
    static size_t steps = 0;
    if (++steps > MAX_STEPS) {
        throw RuntimeError(ln, "Sandbox Limit Error: Maximum execution steps exceeded");
    }
}

// Checked Arithmetic (Zero-UB)
inline Value add(int ln, const Value& a, const Value& b) {
    a.require_init(ln); b.require_init(ln);
    if (a.is_str() || b.is_str()) {
        std::string res = a.to_string(ln) + b.to_string(ln);
        if (res.size() > MAX_STRING_LEN) throw RuntimeError(ln, "Sandbox Limit Error: String too large");
        return res;
    }
    if (a.is_float() || b.is_float()) return a.as_float(ln) + b.as_float(ln);
    int64_t x = a.as_int(ln), y = b.as_int(ln), out = 0;
    if (__builtin_add_overflow(x, y, &out)) {
        throw RuntimeError(ln, "Arithmetic Overflow Error: Signed integer addition overflow");
    }
    return out;
}

inline Value sub(int ln, const Value& a, const Value& b) {
    a.require_init(ln); b.require_init(ln);
    if (a.is_float() || b.is_float()) return a.as_float(ln) - b.as_float(ln);
    int64_t x = a.as_int(ln), y = b.as_int(ln), out = 0;
    if (__builtin_sub_overflow(x, y, &out)) {
        throw RuntimeError(ln, "Arithmetic Overflow Error: Signed integer subtraction overflow");
    }
    return out;
}

inline Value mul(int ln, const Value& a, const Value& b) {
    a.require_init(ln); b.require_init(ln);
    if (a.is_float() || b.is_float()) return a.as_float(ln) * b.as_float(ln);
    int64_t x = a.as_int(ln), y = b.as_int(ln), out = 0;
    if (__builtin_mul_overflow(x, y, &out)) {
        throw RuntimeError(ln, "Arithmetic Overflow Error: Signed integer multiplication overflow");
    }
    return out;
}

inline Value div(int ln, const Value& a, const Value& b) {
    a.require_init(ln); b.require_init(ln);
    if (a.is_float() || b.is_float()) {
        double denom = b.as_float(ln);
        if (denom == 0.0) throw RuntimeError(ln, "Division by Zero Error");
        return a.as_float(ln) / denom;
    }
    int64_t x = a.as_int(ln), y = b.as_int(ln);
    if (y == 0) throw RuntimeError(ln, "Division by Zero Error");
    if (x == std::numeric_limits<int64_t>::min() && y == -1) {
        throw RuntimeError(ln, "Arithmetic Overflow Error: INT64_MIN / -1 overflow");
    }
    return x / y;
}

inline Value mod(int ln, const Value& a, const Value& b) {
    a.require_init(ln); b.require_init(ln);
    int64_t x = a.as_int(ln), y = b.as_int(ln);
    if (y == 0) throw RuntimeError(ln, "Modulo by Zero Error");
    if (x == std::numeric_limits<int64_t>::min() && y == -1) {
        throw RuntimeError(ln, "Arithmetic Overflow Error: INT64_MIN % -1 overflow");
    }
    return x % y;
}

// Bitwise & Shift Operators (Zero-UB)
inline Value bit_and(int ln, const Value& a, const Value& b) { return a.as_int(ln) & b.as_int(ln); }
inline Value bit_or(int ln, const Value& a, const Value& b)  { return a.as_int(ln) | b.as_int(ln); }
inline Value bit_xor(int ln, const Value& a, const Value& b) { return a.as_int(ln) ^ b.as_int(ln); }
inline Value bit_not(int ln, const Value& a)                 { return ~a.as_int(ln); }

inline Value shl(int ln, const Value& a, const Value& b) {
    int64_t x = a.as_int(ln), s = b.as_int(ln);
    if (s < 0 || s >= 64) throw RuntimeError(ln, "Bitwise Shift Safety Error: Shift amount out of range [0, 63]");
    if (x < 0) throw RuntimeError(ln, "Bitwise Shift Safety Error: Left-shift of negative integer");
    return static_cast<int64_t>(static_cast<uint64_t>(x) << s);
}

inline Value shr(int ln, const Value& a, const Value& b) {
    int64_t x = a.as_int(ln), s = b.as_int(ln);
    if (s < 0 || s >= 64) throw RuntimeError(ln, "Bitwise Shift Safety Error: Shift amount out of range [0, 63]");
    return x >> s;
}

// Comparisons
inline Value eq(int ln, const Value& a, const Value& b) {
    a.require_init(ln); b.require_init(ln);
    if (a.is_str() && b.is_str()) return std::get<std::string>(a.v) == std::get<std::string>(b.v);
    if (a.is_float() || b.is_float()) return a.as_float(ln) == b.as_float(ln);
    return a.as_int(ln) == b.as_int(ln);
}
inline Value neq(int ln, const Value& a, const Value& b) { return !eq(ln, a, b).as_bool(ln); }
inline Value lt(int ln, const Value& a, const Value& b) {
    a.require_init(ln); b.require_init(ln);
    if (a.is_str() && b.is_str()) return std::get<std::string>(a.v) < std::get<std::string>(b.v);
    if (a.is_float() || b.is_float()) return a.as_float(ln) < b.as_float(ln);
    return a.as_int(ln) < b.as_int(ln);
}
inline Value le(int ln, const Value& a, const Value& b) { return lt(ln, a, b).as_bool(ln) || eq(ln, a, b).as_bool(ln); }
inline Value gt(int ln, const Value& a, const Value& b) { return !le(ln, a, b).as_bool(ln); }
inline Value ge(int ln, const Value& a, const Value& b) { return !lt(ln, a, b).as_bool(ln); }

// Containers & Safe Indexing
inline Value make_array(int ln, std::initializer_list<Value> items) {
    if (items.size() > MAX_CONTAINER) throw RuntimeError(ln, "Sandbox Limit Error: Array too large");
    return std::make_shared<CArray>(items);
}

inline Value make_map(int ln, std::initializer_list<std::pair<Value, Value>> pairs) {
    auto m = std::make_shared<CMap>();
    for (const auto& kv : pairs) {
        std::string key = kv.first.to_string(ln);
        if (m->data.find(key) == m->data.end()) m->order.push_back(key);
        m->data[key] = kv.second;
    }
    return m;
}

inline Value index_get(int ln, const Value& container, const Value& idx) {
    container.require_init(ln); idx.require_init(ln);
    if (container.is_arr()) {
        const auto& arr = *std::get<ArrayPtr>(container.v);
        int64_t i = idx.as_int(ln);
        if (i < 0 || static_cast<size_t>(i) >= arr.size()) {
            throw RuntimeError(ln, "Bounds Safety Error: Array index " + std::to_string(i) +
                                   " out of bounds for length " + std::to_string(arr.size()));
        }
        return arr[static_cast<size_t>(i)];
    }
    if (container.is_str()) {
        const auto& s = std::get<std::string>(container.v);
        int64_t i = idx.as_int(ln);
        if (i < 0 || static_cast<size_t>(i) >= s.size()) {
            throw RuntimeError(ln, "Bounds Safety Error: String index " + std::to_string(i) + " out of bounds");
        }
        return s[static_cast<size_t>(i)];
    }
    if (container.is_map()) {
        const auto& m = *std::get<MapPtr>(container.v);
        std::string k = idx.to_string(ln);
        auto it = m.data.find(k);
        if (it == m.data.end()) {
            throw RuntimeError(ln, "Missing-Key Safety Error: Key \"" + k + "\" does not exist in map");
        }
        return it->second;
    }
    throw RuntimeError(ln, "Type Error: Value is not indexable");
}

inline void index_set(int ln, Value& container, const Value& idx, const Value& val) {
    container.require_init(ln); idx.require_init(ln); val.require_init(ln);
    if (container.is_arr()) {
        auto& arr = *std::get<ArrayPtr>(container.v);
        int64_t i = idx.as_int(ln);
        if (i < 0 || static_cast<size_t>(i) >= arr.size()) {
            throw RuntimeError(ln, "Bounds Safety Error: Array assignment index out of bounds");
        }
        arr[static_cast<size_t>(i)] = val;
        return;
    }
    if (container.is_map()) {
        auto& m = *std::get<MapPtr>(container.v);
        std::string k = idx.to_string(ln);
        if (m.data.find(k) == m.data.end()) {
            if (m.order.size() >= MAX_CONTAINER) throw RuntimeError(ln, "Sandbox Limit Error: Map full");
            m.order.push_back(k);
        }
        m.data[k] = val;
        return;
    }
    throw RuntimeError(ln, "Type Error: Target does not support index assignment");
}

// Zero-UB Struct Helpers
inline Value make_struct(int ln,
                         const std::string& type_name,
                         std::initializer_list<std::pair<std::string, Value>> schema,
                         std::initializer_list<std::pair<std::string, Value>> init_fields) {
    auto st = std::make_shared<CStruct>();
    st->type_name = type_name;
    for (const auto& f : schema) {
        st->field_order.push_back(f.first);
        st->fields[f.first] = f.second;
    }
    for (const auto& kv : init_fields) {
        auto it = st->fields.find(kv.first);
        if (it == st->fields.end()) {
            throw RuntimeError(ln, "Missing-Field Safety Error: Struct '" + type_name +
                                   "' has no field '" + kv.first + "'");
        }
        kv.second.require_init(ln, kv.first.c_str());
        it->second = kv.second;
    }
    return st;
}

inline Value field_get(int ln, const Value& obj, const std::string& field) {
    obj.require_init(ln);
    if (!obj.is_struct()) {
        throw RuntimeError(ln, "Type Error: Cannot access field '." + field + "' on non-struct value");
    }
    const auto& st = *std::get<StructPtr>(obj.v);
    auto it = st.fields.find(field);
    if (it == st.fields.end()) {
        throw RuntimeError(ln, "Missing-Field Safety Error: Struct '" + st.type_name +
                               "' has no field '" + field + "'");
    }
    if (it->second.is_uninit()) {
        throw RuntimeError(ln, "Uninitialized Field Safety Error: Read of uninitialized field '" +
                               st.type_name + "." + field + "'");
    }
    return it->second;
}

inline Value field_set(int ln, Value& obj, const std::string& field, const Value& val) {
    obj.require_init(ln);
    val.require_init(ln);
    if (!obj.is_struct()) {
        throw RuntimeError(ln, "Type Error: Cannot assign field '." + field + "' on non-struct value");
    }
    auto& st = *std::get<StructPtr>(obj.v);
    auto it = st.fields.find(field);
    if (it == st.fields.end()) {
        throw RuntimeError(ln, "Missing-Field Safety Error: Struct '" + st.type_name +
                               "' has no field '" + field + "'");
    }
    it->second = val;
    return val;
}

// Built-in Helpers
template <typename... Args>
inline void print(int ln, const Args&... args) {
    (std::cout << ... << args.to_string(ln, false));
}

template <typename... Args>
inline void println(int ln, const Args&... args) {
    print(ln, args...);
    std::cout << '\n';
}

inline Value push(int ln, Value& container, const Value& item) {
    if (!container.is_arr()) throw RuntimeError(ln, "Type Error: push() expects an array");
    auto& arr = *std::get<ArrayPtr>(container.v);
    if (arr.size() >= MAX_CONTAINER) throw RuntimeError(ln, "Sandbox Limit Error: Array capacity exceeded");
    arr.push_back(item);
    return static_cast<int64_t>(arr.size());
}

inline Value pop(int ln, Value& container) {
    if (!container.is_arr()) throw RuntimeError(ln, "Type Error: pop() expects an array");
    auto& arr = *std::get<ArrayPtr>(container.v);
    if (arr.empty()) throw RuntimeError(ln, "Bounds Safety Error: Cannot pop() from empty array");
    Value back = arr.back();
    arr.pop_back();
    return back;
}

inline Value len(int ln, const Value& container) {
    container.require_init(ln);
    if (container.is_arr()) return static_cast<int64_t>(std::get<ArrayPtr>(container.v)->size());
    if (container.is_str()) return static_cast<int64_t>(std::get<std::string>(container.v).size());
    if (container.is_map()) return static_cast<int64_t>(std::get<MapPtr>(container.v)->data.size());
    if (container.is_struct()) return static_cast<int64_t>(std::get<StructPtr>(container.v)->field_order.size());
    throw RuntimeError(ln, "Type Error: len() requires array, string, map, or struct");
}

inline Value has(int ln, const Value& container, const Value& key) {
    if (container.is_map()) {
        const auto& m = *std::get<MapPtr>(container.v);
        return m.data.find(key.to_string(ln)) != m.data.end();
    }
    if (container.is_struct()) {
        const auto& st = *std::get<StructPtr>(container.v);
        return st.fields.find(key.to_string(ln)) != st.fields.end();
    }
    throw RuntimeError(ln, "Type Error: has() expects a map or struct");
}

inline Value del(int ln, Value& container, const Value& key) {
    if (!container.is_map()) throw RuntimeError(ln, "Type Error: del() expects a map");
    auto& m = *std::get<MapPtr>(container.v);
    std::string k = key.to_string(ln);
    auto it = m.data.find(k);
    if (it == m.data.end()) {
        throw RuntimeError(ln, "Missing-Key Safety Error: Cannot delete nonexistent key \"" + k + "\"");
    }
    m.data.erase(it);
    for (size_t i = 0; i < m.order.size(); ++i) {
        if (m.order[i] == k) { m.order.erase(m.order.begin() + i); break; }
    }
    return Value(1);
}

inline Value keys(int ln, const Value& container) {
    if (container.is_map()) {
        const auto& m = *std::get<MapPtr>(container.v);
        auto arr = std::make_shared<CArray>();
        arr->reserve(m.order.size());
        for (const auto& k : m.order) arr->emplace_back(k);
        return arr;
    }
    if (container.is_struct()) {
        const auto& st = *std::get<StructPtr>(container.v);
        auto arr = std::make_shared<CArray>();
        arr->reserve(st.field_order.size());
        for (const auto& k : st.field_order) arr->emplace_back(k);
        return arr;
    }
    throw RuntimeError(ln, "Type Error: keys() expects a map or struct");
}

inline std::vector<Value> iterate(int ln, const Value& container) {
    container.require_init(ln);
    if (container.is_arr()) return *std::get<ArrayPtr>(container.v);
    if (container.is_map()) {
        std::vector<Value> out;
        for (const auto& k : std::get<MapPtr>(container.v)->order) out.emplace_back(k);
        return out;
    }
    if (container.is_struct()) {
        std::vector<Value> out;
        for (const auto& k : std::get<StructPtr>(container.v)->field_order) out.emplace_back(k);
        return out;
    }
    if (container.is_str()) {
        std::vector<Value> chars;
        for (char c : std::get<std::string>(container.v)) chars.emplace_back(c);
        return chars;
    }
    throw RuntimeError(ln, "Type Error: Object is not iterable");
}

// Explicit Casts
inline Value cast_int(int ln, const Value& v) {
    v.require_init(ln);
    if (v.is_str()) {
        try { return static_cast<int64_t>(std::stoll(std::get<std::string>(v.v))); }
        catch (...) { throw RuntimeError(ln, "Cast Error: Invalid integer string"); }
    }
    return v.as_int(ln);
}
inline Value cast_float(int ln, const Value& v) {
    v.require_init(ln);
    if (v.is_str()) {
        try { return std::stod(std::get<std::string>(v.v)); }
        catch (...) { throw RuntimeError(ln, "Cast Error: Invalid float string"); }
    }
    return v.as_float(ln);
}
inline Value cast_char(int ln, const Value& v) {
    v.require_init(ln);
    if (v.is_char()) return v;
    if (v.is_str() && !std::get<std::string>(v.v).empty()) return std::get<std::string>(v.v)[0];
    return static_cast<char>(v.as_int(ln));
}
inline Value cast_string(int ln, const Value& v) {
    return v.to_string(ln, false);
}

// Safe printf & scanf
inline void c_printf(int ln, const Value& fmt_val, std::initializer_list<Value> args_list) {
    fmt_val.require_init(ln);
    if (!fmt_val.is_str()) throw RuntimeError(ln, "Format Error: printf() first argument must be a string");
    const std::string& fmt = std::get<std::string>(fmt_val.v);
    std::vector<Value> args(args_list);
    size_t arg_idx = 0;

    for (size_t i = 0; i < fmt.size(); ++i) {
        if (fmt[i] != '%') {
            std::cout << fmt[i];
            continue;
        }
        if (i + 1 >= fmt.size()) throw RuntimeError(ln, "Format Safety Error: Trailing '%' in printf()");
        char spec = fmt[++i];
        if (spec == '%') { std::cout << '%'; continue; }
        if (arg_idx >= args.size()) throw RuntimeError(ln, "Format Safety Error: Too few arguments for printf()");
        const Value& a = args[arg_idx++];
        switch (spec) {
            case 'd': case 'i': std::cout << a.as_int(ln); break;
            case 'f': std::cout << a.as_float(ln); break;
            case 'c': std::cout << static_cast<char>(a.as_int(ln)); break;
            case 's': std::cout << a.to_string(ln, false); break;
            default: throw RuntimeError(ln, std::string("Format Safety Error: Unsupported specifier '%") + spec + "'");
        }
    }
    if (arg_idx != args.size()) throw RuntimeError(ln, "Format Safety Error: Unused extra arguments in printf()");
}

inline Value c_scanf(int ln, const Value& fmt_val) {
    fmt_val.require_init(ln);
    if (!fmt_val.is_str()) throw RuntimeError(ln, "Format Error: scanf() expects a format string");
    const std::string& fmt = std::get<std::string>(fmt_val.v);
    std::string token;
    if (!(std::cin >> token)) throw RuntimeError(ln, "Input Error: Unexpected EOF in scanf()");
    if (token.size() > 4096) throw RuntimeError(ln, "Sandbox Limit Error: scanf() input exceeds 4096 bytes");

    if (fmt == "%d" || fmt == "%i") return cast_int(ln, Value(token));
    if (fmt == "%f") return cast_float(ln, Value(token));
    if (fmt == "%c") return Value(token[0]);
    if (fmt == "%s") return Value(token);
    throw RuntimeError(ln, "Format Safety Error: Unsupported scanf() format '" + fmt + "'");
}

} // namespace ccash