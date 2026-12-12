#include "c-cash.hpp"
#include <sstream>
#include <fstream>
#include <filesystem>
#include <unordered_set>
#include <cctype>
#include <climits>
#include <cmath>
#include <algorithm>

// --- DIAGNOSTIC FORMATTER ---
std::string format_diagnostic(const std::string& src, int line, int col, const std::string& msg) {
    std::ostringstream out;
    out << "C$ Runtime/Safety Error [Line " << line << ", Col " << col << "]: " << msg << "\n";

    std::istringstream lines(src);
    std::string current_line;
    int cur = 1;
    while (std::getline(lines, current_line)) {
        if (cur == line) {
            out << "  " << line << " | " << current_line << "\n";
            out << "  " << std::string(std::to_string(line).size(), ' ') << " | ";
            int caret_pos = std::max(0, col - 1);
            for (int i = 0; i < caret_pos && i < static_cast<int>(current_line.size()); ++i) {
                out << (current_line[i] == '\t' ? '\t' : ' ');
            }
            out << "^\n";
            break;
        }
        cur++;
    }
    return out.str();
}

// --- VALUE CONVERSION & CHECKED ARITHMETIC ---
std::string type_name(const Value& v) {
    if (std::holds_alternative<int64_t>(v)) return "int";
    if (std::holds_alternative<double>(v)) return "float";
    if (std::holds_alternative<char>(v)) return "char";
    if (std::holds_alternative<std::string>(v)) return "string";
    if (std::holds_alternative<ArrayPtr>(v)) return "array";
    if (std::holds_alternative<MapPtr>(v)) return "map";
    return std::get<StructPtr>(v)->type_name;
}

bool to_bool(const Value& v) {
    if (std::holds_alternative<int64_t>(v)) return std::get<int64_t>(v) != 0;
    if (std::holds_alternative<double>(v)) return std::get<double>(v) != 0.0;
    if (std::holds_alternative<char>(v)) return std::get<char>(v) != '\0';
    if (std::holds_alternative<std::string>(v)) return !std::get<std::string>(v).empty();
    if (std::holds_alternative<ArrayPtr>(v)) return !std::get<ArrayPtr>(v)->elements.empty();
    if (std::holds_alternative<MapPtr>(v)) return !std::get<MapPtr>(v)->entries.empty();
    return true;
}

double to_double(const Value& v, int line, int col) {
    if (std::holds_alternative<int64_t>(v)) return static_cast<double>(std::get<int64_t>(v));
    if (std::holds_alternative<double>(v)) return std::get<double>(v);
    if (std::holds_alternative<char>(v)) return static_cast<double>(std::get<char>(v));
    if (std::holds_alternative<std::string>(v)) {
        try {
            size_t idx = 0;
            const auto& s = std::get<std::string>(v);
            double d = std::stod(s, &idx);
            if (idx != s.size() || !std::isfinite(d)) throw std::invalid_argument("bad float");
            return d;
        } catch (...) {
            throw CError(line, col, "Type Error: Cannot convert string '" + std::get<std::string>(v) + "' to float");
        }
    }
    throw CError(line, col, "Type Error: Cannot convert " + type_name(v) + " to float");
}

int64_t to_int(const Value& v, int line, int col) {
    if (std::holds_alternative<int64_t>(v)) return std::get<int64_t>(v);
    if (std::holds_alternative<double>(v)) {
        double d = std::get<double>(v);
        if (!std::isfinite(d) || d >= 9223372036854775808.0 || d < -9223372036854775808.0) {
            throw CError(line, col, "Undefined Behavior Blocked: Float-to-int conversion overflow (" + std::to_string(d) + ")");
        }
        return static_cast<int64_t>(d);
    }
    if (std::holds_alternative<char>(v)) return static_cast<int64_t>(std::get<char>(v));
    if (std::holds_alternative<std::string>(v)) {
        try {
            size_t idx = 0;
            const auto& s = std::get<std::string>(v);
            int64_t res = std::stoll(s, &idx);
            if (idx != s.size()) throw std::invalid_argument("bad int");
            return res;
        } catch (...) {
            throw CError(line, col, "Type Error: Cannot convert string '" + std::get<std::string>(v) + "' to int");
        }
    }
    throw CError(line, col, "Type Error: Cannot convert " + type_name(v) + " to int");
}

std::string to_str(const Value& v, int depth, int line, int col) {
    if (depth > 16) return "{...}";
    if (std::holds_alternative<int64_t>(v)) return std::to_string(std::get<int64_t>(v));
    if (std::holds_alternative<double>(v)) {
        std::ostringstream oss;
        oss << std::get<double>(v);
        return oss.str();
    }
    if (std::holds_alternative<char>(v)) return std::string(1, std::get<char>(v));
    if (std::holds_alternative<std::string>(v)) return std::get<std::string>(v);

    if (std::holds_alternative<ArrayPtr>(v)) {
        const auto& elems = std::get<ArrayPtr>(v)->elements;
        std::string out = "[";
        for (size_t i = 0; i < elems.size(); ++i) {
            if (std::holds_alternative<std::string>(elems[i])) out += "\"" + to_str(elems[i], depth + 1, line, col) + "\"";
            else out += to_str(elems[i], depth + 1, line, col);
            if (out.size() > MAX_STRING_LEN) {
                throw CError(line, col, "Memory Safety Error: String serialization exceeded maximum safe length");
            }
            if (i + 1 < elems.size()) out += ", ";
        }
        return out + "]";
    }

    if (std::holds_alternative<StructPtr>(v)) {
        const auto& st = *std::get<StructPtr>(v);
        std::string out = st.type_name + " { ";
        for (size_t i = 0; i < st.field_order.size(); ++i) {
            const std::string& fname = st.field_order[i];
            const auto& slot = st.fields.at(fname);
            out += fname + ": ";
            if (!slot.initialized) {
                out += "<uninit>";
            } else if (std::holds_alternative<std::string>(slot.val)) {
                out += "\"" + to_str(slot.val, depth + 1, line, col) + "\"";
            } else {
                out += to_str(slot.val, depth + 1, line, col);
            }
            if (out.size() > MAX_STRING_LEN) {
                throw CError(line, col, "Memory Safety Error: Struct serialization exceeded maximum safe length");
            }
            if (i + 1 < st.field_order.size()) out += ", ";
        }
        return out + " }";
    }

    const auto& m = std::get<MapPtr>(v);
    std::string out = "{";
    for (size_t i = 0; i < m->key_order.size(); ++i) {
        const Value& k = m->key_order[i];
        std::string k_str = to_str(k, depth + 1, line, col);
        std::string internal_key = type_name(k) + ":" + k_str;
        auto it = m->entries.find(internal_key);
        if (it != m->entries.end()) {
            if (std::holds_alternative<std::string>(k)) out += "\"" + k_str + "\"";
            else out += k_str;
            out += ": ";
            if (std::holds_alternative<std::string>(it->second)) out += "\"" + to_str(it->second, depth + 1, line, col) + "\"";
            else out += to_str(it->second, depth + 1, line, col);
            if (out.size() > MAX_STRING_LEN) {
                throw CError(line, col, "Memory Safety Error: Map serialization exceeded maximum safe length");
            }
            if (i + 1 < m->key_order.size()) out += ", ";
        }
    }
    return out + "}";
}

std::string make_map_key(const Value& key, int line, int col, std::string& display_key) {
    if (std::holds_alternative<std::string>(key)) {
        display_key = "\"" + std::get<std::string>(key) + "\"";
        return "string:" + std::get<std::string>(key);
    }
    if (std::holds_alternative<int64_t>(key)) {
        display_key = std::to_string(std::get<int64_t>(key));
        return "int:" + display_key;
    }
    if (std::holds_alternative<char>(key)) {
        display_key = std::string("'") + std::get<char>(key) + "'";
        return "char:" + std::string(1, std::get<char>(key));
    }
    throw CError(line, col, "Type Error: Map key must be string, int, or char (got " + type_name(key) + ")");
}

Value cast_value(const Value& v, VarType target, int line, int col) {
    switch (target) {
        case VarType::AUTO:   return v;
        case VarType::INT:    return to_int(v, line, col);
        case VarType::FLOAT:  return to_double(v, line, col);
        case VarType::CHAR:   return static_cast<char>(to_int(v, line, col) & 0xFF);
        case VarType::STRING: {
            std::string s = to_str(v, 0, line, col);
            if (s.size() > MAX_STRING_LEN) throw CError(line, col, "Memory Safety Error: String exceeds max buffer size");
            return s;
        }
        case VarType::MAP: {
            if (!std::holds_alternative<MapPtr>(v)) {
                throw CError(line, col, "Type Error: Cannot cast " + type_name(v) + " to map");
            }
            return v;
        }
        default: throw CError(line, col, "Type Error: Cannot cast value to void");
    }
}

int64_t safe_add(int64_t a, int64_t b, int l, int c) {
    int64_t res;
    if (__builtin_add_overflow(a, b, &res)) {
        throw CError(l, c, "Undefined Behavior Blocked: Signed integer overflow in (" + std::to_string(a) + " + " + std::to_string(b) + ")");
    }
    return res;
}
int64_t safe_sub(int64_t a, int64_t b, int l, int c) {
    int64_t res;
    if (__builtin_sub_overflow(a, b, &res)) {
        throw CError(l, c, "Undefined Behavior Blocked: Signed integer overflow in (" + std::to_string(a) + " - " + std::to_string(b) + ")");
    }
    return res;
}
int64_t safe_mul(int64_t a, int64_t b, int l, int c) {
    int64_t res;
    if (__builtin_mul_overflow(a, b, &res)) {
        throw CError(l, c, "Undefined Behavior Blocked: Signed integer overflow in (" + std::to_string(a) + " * " + std::to_string(b) + ")");
    }
    return res;
}
int64_t safe_div(int64_t a, int64_t b, int l, int c) {
    if (b == 0) throw CError(l, c, "Undefined Behavior Blocked: Division by zero (" + std::to_string(a) + " / 0)");
    if (a == INT64_MIN && b == -1) throw CError(l, c, "Undefined Behavior Blocked: Signed integer overflow in (INT64_MIN / -1)");
    return a / b;
}
int64_t safe_mod(int64_t a, int64_t b, int l, int c) {
    if (b == 0) throw CError(l, c, "Undefined Behavior Blocked: Modulo by zero (" + std::to_string(a) + " % 0)");
    if (a == INT64_MIN && b == -1) throw CError(l, c, "Undefined Behavior Blocked: Signed integer overflow in (INT64_MIN % -1)");
    return a % b;
}
int64_t safe_shl(int64_t a, int64_t b, int l, int c) {
    if (b < 0 || b >= 64) {
        throw CError(l, c, "Undefined Behavior Blocked: Invalid left-shift amount (" + std::to_string(b) + "); must be between 0 and 63");
    }
    if (a < 0) {
        throw CError(l, c, "Undefined Behavior Blocked: Left-shifting a negative integer (" + std::to_string(a) + " << " + std::to_string(b) + ")");
    }
    return static_cast<int64_t>(static_cast<uint64_t>(a) << b);
}
int64_t safe_shr(int64_t a, int64_t b, int l, int c) {
    if (b < 0 || b >= 64) {
        throw CError(l, c, "Undefined Behavior Blocked: Invalid right-shift amount (" + std::to_string(b) + "); must be between 0 and 63");
    }
    return a >> b;
}

namespace {

std::vector<Token> tokenize_internal(const std::string& src,
                                     const std::string& base_dir,
                                     std::unordered_set<std::string>& imported_files) {
    if (src.size() > MAX_SOURCE_BYTES) {
        throw CError(1, 1, "Security Error: Source code exceeds 16 MB limit", false);
    }
    if (src.find('\0') != std::string::npos) {
        throw CError(1, 1, "Security Error: Null-byte injection detected in source code", false);
    }

    std::vector<Token> tokens;
    size_t i = 0, n = src.size();
    int line = 1, col = 1;

    auto advance = [&]() -> char {
        char ch = src[i++];
        if (ch == '\n') { line++; col = 1; }
        else { col++; }
        return ch;
    };

    static const std::unordered_map<std::string, TokKind> keywords = {
        {"int", TokKind::INT},               {"float", TokKind::FLOAT},
        {"char", TokKind::CHAR},             {"string", TokKind::STRING_TYPE},
        {"map", TokKind::MAP_TYPE},          {"void", TokKind::VOID},
        {"let", TokKind::LET},               {"auto", TokKind::LET},
        {"fn", TokKind::FN},                 {"func", TokKind::FN},
        {"struct", TokKind::STRUCT},         {"import", TokKind::IMPORT},
        {"change", TokKind::CHANGE},
        {"if", TokKind::IF},                 {"else", TokKind::ELSE},
        {"while", TokKind::WHILE},           {"for", TokKind::FOR},
        {"in", TokKind::IN},                 {"return", TokKind::RETURN},
        {"printf", TokKind::PRINTF},         {"print", TokKind::PRINT},
        {"println", TokKind::PRINTLN},       {"scanf", TokKind::SCANF},
        {"switch", TokKind::SWITCH},         {"case", TokKind::CASE},
        {"default", TokKind::DEFAULT},       {"break", TokKind::BREAK},
        {"continue", TokKind::CONTINUE},     {"try", TokKind::TRY},
        {"catch", TokKind::CATCH},           {"and", TokKind::AND},
        {"or", TokKind::OR},                 {"not", TokKind::NOT},
        {"true", TokKind::TRUE_LIT},         {"false", TokKind::FALSE_LIT},
        {"push", TokKind::PUSH},             {"pop", TokKind::POP},
        {"len", TokKind::LEN},               {"has", TokKind::HAS},
        {"del", TokKind::DEL},               {"keys", TokKind::KEYS},
        {"read_file", TokKind::READ_FILE},   {"write_file", TokKind::WRITE_FILE},
        {"remove_file", TokKind::REMOVE_FILE}, {"args", TokKind::ARGS},
        {"exec", TokKind::EXEC}
    };

    while (i < n) {
        if (std::isspace(static_cast<unsigned char>(src[i]))) {
            advance();
            continue;
        }
        if (src[i] == '#') {
            int start_line = line, start_col = col;
            std::string directive;
            while (i < n && src[i] != '\n') directive += advance();
            if (directive.find("..") != std::string::npos || directive.find('/') != std::string::npos) {
                throw CError(start_line, start_col, "Security Error: Path traversal blocked in preprocessor directive", false);
            }
            continue;
        }
        if (src[i] == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i < n && src[i] != '\n') advance();
            continue;
        }
        if (src[i] == '/' && i + 1 < n && src[i + 1] == '*') {
            advance(); advance();
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) advance();
            if (i + 1 < n) { advance(); advance(); }
            continue;
        }
        if (src[i] == '"') {
            int start_line = line, start_col = col;
            advance();
            std::string str;
            while (i < n && src[i] != '"') {
                char c = advance();
                if (c == '\\' && i < n) {
                    char esc = advance();
                    if (esc == 'n') str += '\n';
                    else if (esc == 't') str += '\t';
                    else if (esc == 'r') str += '\r';
                    else if (esc == '0') str += '\0';
                    else if (esc == '\\') str += '\\';
                    else if (esc == '"') str += '"';
                    else str += esc;
                } else {
                    str += c;
                }
                if (str.size() > MAX_STRING_LEN) {
                    throw CError(start_line, start_col, "Security Error: String literal exceeds max length", false);
                }
            }
            if (i >= n) throw CError(start_line, start_col, "Syntax Error: Unterminated string literal", false);
            advance();
            tokens.push_back({TokKind::STR_LIT, str, start_line, start_col});
            continue;
        }
        if (src[i] == '\'') {
            int start_line = line, start_col = col;
            advance();
            if (i >= n) throw CError(start_line, start_col, "Syntax Error: Unterminated char literal", false);
            char c = advance();
            if (c == '\\' && i < n) {
                char esc = advance();
                if (esc == 'n') c = '\n';
                else if (esc == 't') c = '\t';
                else if (esc == 'r') c = '\r';
                else if (esc == '0') c = '\0';
                else c = esc;
            }
            if (i >= n || src[i] != '\'') throw CError(start_line, start_col, "Syntax Error: Unterminated char literal", false);
            advance();
            tokens.push_back({TokKind::CHAR_LIT, std::string(1, c), start_line, start_col});
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(src[i]))) {
            int start_line = line, start_col = col;
            std::string num;
            bool is_float = false;
            while (i < n && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '.')) {
                if (src[i] == '.') {
                    if (is_float) throw CError(start_line, start_col, "Syntax Error: Invalid float literal with multiple decimal points", false);
                    is_float = true;
                }
                num += advance();
            }
            tokens.push_back({is_float ? TokKind::FLOAT_LIT : TokKind::INT_LIT, num, start_line, start_col});
            continue;
        }
        if (std::isalpha(static_cast<unsigned char>(src[i])) || src[i] == '_') {
            int start_line = line, start_col = col;
            std::string id;
            while (i < n && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_')) {
                id += advance();
            }
            if (id.size() > 128) throw CError(start_line, start_col, "Security Error: Identifier exceeds 128 characters", false);
            auto it = keywords.find(id);
            if (it != keywords.end()) tokens.push_back({it->second, id, start_line, start_col});
            else tokens.push_back({TokKind::ID, id, start_line, start_col});
            continue;
        }
        if (i + 1 < n) {
            std::string two = src.substr(i, 2);
            if (two == "++" || two == "--" || two == "+=" || two == "-=" ||
                two == "*=" || two == "/=" || two == "%=" || two == "==" ||
                two == "!=" || two == "<=" || two == ">=" || two == "&&" ||
                two == "||" || two == "<<" || two == ">>" || two == "->") {
                int start_line = line, start_col = col;
                advance(); advance();
                tokens.push_back({TokKind::OP, two, start_line, start_col});
                continue;
            }
        }
        int start_line = line, start_col = col;
        std::string one(1, advance());
        if (std::string("+-*/%<>=!&|^~").find(one) != std::string::npos) {
            tokens.push_back({TokKind::OP, one, start_line, start_col});
        } else if (std::string("(){}[];,:.").find(one) != std::string::npos) {
            tokens.push_back({TokKind::PUNCT, one, start_line, start_col});
        } else {
            throw CError(start_line, start_col, "Syntax Error: Unexpected character '" + one + "'", false);
        }
    }

    // Expand `import "rel/path.cdol";` statements inline
    std::vector<Token> expanded;
    expanded.reserve(tokens.size());
    for (size_t idx = 0; idx < tokens.size(); ++idx) {
        if (tokens[idx].kind == TokKind::IMPORT) {
            int imp_line = tokens[idx].line, imp_col = tokens[idx].col;
            if (idx + 2 >= tokens.size() || tokens[idx + 1].kind != TokKind::STR_LIT || tokens[idx + 2].val != ";") {
                throw CError(imp_line, imp_col, "Syntax Error: Expected import \"path.cdol\";", false);
            }
            std::string rel_path = tokens[idx + 1].val;
            if (rel_path.empty() || rel_path[0] == '/' || rel_path[0] == '\\' || rel_path.find("..") != std::string::npos) {
                throw CError(imp_line, imp_col, "Security Error: Unsafe import path '" + rel_path + "'", false);
            }
            std::filesystem::path full_path = std::filesystem::path(base_dir) / rel_path;
            std::string canon = std::filesystem::weakly_canonical(full_path).string();
            if (imported_files.insert(canon).second) {
                std::ifstream in(full_path, std::ios::binary);
                if (!in) {
                    throw CError(imp_line, imp_col, "Import Error: Could not open '" + full_path.string() + "'", false);
                }
                std::ostringstream ss;
                ss << in.rdbuf();
                std::string sub_dir = full_path.parent_path().empty() ? "." : full_path.parent_path().string();
                auto sub_toks = tokenize_internal(ss.str(), sub_dir, imported_files);
                expanded.insert(expanded.end(), sub_toks.begin(), sub_toks.end());
            }
            idx += 2;
            continue;
        }
        expanded.push_back(std::move(tokens[idx]));
    }
    return expanded;
}

} // namespace

std::vector<Token> tokenize(const std::string& src, const std::string& base_dir) {
    std::unordered_set<std::string> imported_files;
    auto toks = tokenize_internal(src, base_dir, imported_files);
    toks.push_back({TokKind::END, "", toks.empty() ? 1 : toks.back().line, toks.empty() ? 1 : toks.back().col});
    return toks;
}
