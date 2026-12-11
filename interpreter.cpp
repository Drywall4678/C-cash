#include "c-cash.hpp"
#include <iostream>
#include <fstream>
#include <unordered_set>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#ifdef _WIN32
  #define CCASH_POPEN  _popen
  #define CCASH_PCLOSE _pclose
#else
  #include <sys/wait.h>
  #define CCASH_POPEN  popen
  #define CCASH_PCLOSE pclose
#endif

struct ReturnSignal   { Value value; };
struct BreakSignal    { Token tok; };
struct ContinueSignal { Token tok; };

struct FuncDef {
    std::vector<std::string> params;
    size_t body_pos;
    int decl_line;
    int decl_col;
};

struct StructFieldSchema {
    std::string name;
    bool has_default = false;
    size_t default_pos = 0;
};

struct StructDef {
    std::string name;
    std::vector<StructFieldSchema> fields;
};

class Interpreter {
    std::vector<Token> tokens;
    std::vector<std::string> cli_args;
    size_t pos = 0;
    size_t exec_steps = 0;
    size_t call_depth = 0;
    int loop_depth = 0;
    int switch_depth = 0;
    std::unordered_map<std::string, FuncDef> functions;
    std::unordered_map<std::string, StructDef> structs;
    std::vector<size_t> top_level_stmts;
    std::vector<std::unordered_map<std::string, VarSlot>> scopes;
    std::unordered_set<std::string> mutated_this_stmt;

    const Token& peek(size_t offset = 0) const {
        size_t idx = std::min(pos + offset, tokens.size() - 1);
        return tokens[idx];
    }

    CError err(const std::string& msg, bool catchable = true) const {
        return CError(peek().line, peek().col, msg, catchable);
    }

    CError err_at(const Token& tok, const std::string& msg, bool catchable = true) const {
        return CError(tok.line, tok.col, msg, catchable);
    }

    void tick() {
        if (++exec_steps > MAX_EXEC_STEPS) {
            throw err("Security Sandbox Error: Execution step limit exceeded (infinite loop / CPU DoS blocked)", false);
        }
    }

    void mark_mutated(const std::string& name, const Token& tok) {
        if (!mutated_this_stmt.insert(name).second) {
            throw err_at(tok, "Undefined Behavior Blocked: Variable '" + name +
                              "' is modified multiple times within the same expression (unsequenced side effect)");
        }
    }

    std::string consume(const std::string& expected = "") {
        const Token& tok = peek();
        if (!expected.empty() && tok.val != expected) {
            std::string got = (tok.kind == TokKind::END) ? "end of file" : ("'" + tok.val + "'");
            throw err("Syntax Error: Expected '" + expected + "', got " + got, false);
        }
        pos++;
        return tok.val;
    }

    bool is_legacy_type_token(TokKind k) const {
        return k == TokKind::INT || k == TokKind::FLOAT ||
               k == TokKind::CHAR || k == TokKind::STRING_TYPE ||
               k == TokKind::MAP_TYPE || k == TokKind::VOID;
    }

    bool is_cast_call() const {
        TokKind k = peek().kind;
        return (k == TokKind::INT || k == TokKind::FLOAT ||
                k == TokKind::CHAR || k == TokKind::STRING_TYPE) &&
               peek(1).val == "(";
    }

    void validate_sandbox_path(const std::string& path, const Token& tok) const {
        if (path.empty()) {
            throw err_at(tok, "File Safety Error: Path cannot be empty");
        }
        if (path.find('\0') != std::string::npos) {
            throw err_at(tok, "Security Error: Null-byte injection blocked in file path");
        }
        if (path[0] == '/' || path[0] == '\\' || (path.size() >= 2 && path[1] == ':')) {
            throw err_at(tok, "Security Error: Absolute paths are blocked by file sandbox ('" + path + "')");
        }
        size_t start = 0;
        while (start <= path.size()) {
            size_t slash = path.find_first_of("/\\", start);
            std::string seg = (slash == std::string::npos) ? path.substr(start) : path.substr(start, slash - start);
            if (seg == "..") {
                throw err_at(tok, "Security Error: Path traversal ('..') blocked by file sandbox ('" + path + "')");
            }
            if (slash == std::string::npos) break;
            start = slash + 1;
        }
    }

    Value get_var(const std::string& name, const Token& ref_tok) {
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
            auto found = it->find(name);
            if (found != it->end()) {
                if (!found->second.initialized) {
                    throw err_at(ref_tok, "Undefined Behavior Blocked: Variable '" + name +
                                          "' is read before being initialized (assign a value to '" + name + "' first)");
                }
                return found->second.val;
            }
        }
        throw err_at(ref_tok, "Reference Error: Undefined variable '" + name + "'");
    }

    void set_var(const std::string& name, Value val, bool is_decl, bool is_init, const Token& tok) {
        if (is_decl) {
            scopes.back()[name] = VarSlot{std::move(val), is_init};
            return;
        }
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
            auto found = it->find(name);
            if (found != it->end()) {
                found->second.val = std::move(val);
                found->second.initialized = true;
                return;
            }
        }
        throw err_at(tok, "Reference Error: Undefined variable '" + name + "'");
    }

    void set_array_elem(const std::string& name, int64_t idx, Value val, const Token& tok) {
        Value arr_val = get_var(name, tok);
        if (!std::holds_alternative<ArrayPtr>(arr_val)) {
            throw err_at(tok, "Type Error: '" + name + "' is not an array");
        }
        auto& elems = std::get<ArrayPtr>(arr_val)->elements;
        if (idx < 0 || static_cast<size_t>(idx) >= elems.size()) {
            throw err_at(tok, "Undefined Behavior Blocked (Out-of-Bounds Write): Index " + std::to_string(idx) +
                              " is outside array '" + name + "' (valid indices: 0.." +
                              (elems.empty() ? "none - array is empty" : std::to_string(elems.size() - 1)) + ")");
        }
        elems[idx] = std::move(val);
    }

    void set_map_elem(const std::string& name, const Value& key, Value val, const Token& name_tok, const Token& key_tok) {
        Value m_val = get_var(name, name_tok);
        if (!std::holds_alternative<MapPtr>(m_val)) {
            throw err_at(name_tok, "Type Error: '" + name + "' is not a map");
        }
        auto& m = std::get<MapPtr>(m_val);
        std::string disp_key;
        std::string internal_key = make_map_key(key, key_tok.line, key_tok.col, disp_key);

        auto it = m->entries.find(internal_key);
        if (it == m->entries.end()) {
            if (m->entries.size() >= MAX_MAP_LEN) {
                throw err_at(key_tok, "Security Sandbox Error: Map '" + name + "' exceeded maximum capacity (" + std::to_string(MAX_MAP_LEN) + ")");
            }
            m->entries[internal_key] = std::move(val);
            m->key_order.push_back(key);
        } else {
            it->second = std::move(val);
        }
    }

    Value get_struct_field(const Value& obj, const std::string& field, const Token& dot_tok) {
        if (!std::holds_alternative<StructPtr>(obj)) {
            throw err_at(dot_tok, "Type Error: Cannot access field '." + field + "' on non-struct type " + type_name(obj));
        }
        const auto& st = *std::get<StructPtr>(obj);
        auto it = st.fields.find(field);
        if (it == st.fields.end()) {
            throw err_at(dot_tok, "Missing-Field Safety Error: Struct '" + st.type_name + "' has no field '" + field + "'");
        }
        if (!it->second.initialized) {
            throw err_at(dot_tok, "Uninitialized Field Safety Error: Read of uninitialized field '" + st.type_name + "." + field + "'");
        }
        return it->second.val;
    }

    void set_struct_field(const Value& obj, const std::string& field, Value val, const Token& dot_tok) {
        if (!std::holds_alternative<StructPtr>(obj)) {
            throw err_at(dot_tok, "Type Error: Cannot assign field '." + field + "' on non-struct type " + type_name(obj));
        }
        auto& st = *std::get<StructPtr>(obj);
        auto it = st.fields.find(field);
        if (it == st.fields.end()) {
            throw err_at(dot_tok, "Missing-Field Safety Error: Struct '" + st.type_name + "' has no field '" + field + "'");
        }
        it->second.val = std::move(val);
        it->second.initialized = true;
    }

    void skip_block() {
        Token open = peek();
        consume("{");
        int depth = 1;
        while (depth > 0) {
            if (peek().kind == TokKind::END) throw err_at(open, "Syntax Error: Unclosed '{' block", false);
            std::string t = consume();
            if (t == "{") depth++;
            else if (t == "}") depth--;
        }
    }

    void skip_block_or_stmt() {
        if (peek().val == "{") skip_block();
        else if (peek().kind == TokKind::IF) {
            consume("if");
            consume("(");
            int depth = 1;
            while (depth > 0 && peek().kind != TokKind::END) {
                std::string t = consume();
                if (t == "(") depth++;
                else if (t == ")") depth--;
            }
            skip_block_or_stmt();
            if (peek().kind == TokKind::ELSE) {
                consume("else");
                skip_block_or_stmt();
            }
        } else if (peek().kind == TokKind::TRY) {
            consume("try");
            skip_block();
            consume("catch");
            consume("(");
            consume();
            consume(")");
            skip_block();
        } else {
            int brace = 0, paren = 0, brack = 0;
            while (peek().kind != TokKind::END) {
                if (brace == 0 && paren == 0 && brack == 0 && peek().val == ";") {
                    consume(";");
                    break;
                }
                std::string t = consume();
                if (t == "{") brace++;
                else if (t == "}") brace--;
                else if (t == "(") paren++;
                else if (t == ")") paren--;
                else if (t == "[") brack++;
                else if (t == "]") brack--;
            }
        }
    }

    void exec_block() {
        consume("{");
        scopes.emplace_back();
        try {
            while (peek().val != "}" && peek().kind != TokKind::END) exec_stmt();
        } catch (...) {
            scopes.pop_back();
            throw;
        }
        scopes.pop_back();
        consume("}");
    }

    void exec_block_or_stmt() {
        if (peek().val == "{") exec_block();
        else exec_stmt();
    }

    ArrayPtr parse_array_literal(const Token& open_tok) {
        consume("[");
        auto arr = std::make_shared<CArray>();
        if (peek().val != "]") {
            while (true) {
                if (arr->elements.size() >= MAX_ARRAY_LEN) {
                    throw err_at(open_tok, "Security Sandbox Error: Array literal exceeds maximum capacity");
                }
                arr->elements.push_back(eval_expr());
                if (peek().val == ",") consume(",");
                else break;
            }
        }
        consume("]");
        return arr;
    }

    MapPtr parse_map_literal(const Token& open_tok) {
        consume("{");
        auto m = std::make_shared<CMap>();
        if (peek().val != "}") {
            while (true) {
                if (m->entries.size() >= MAX_MAP_LEN) {
                    throw err_at(open_tok, "Security Sandbox Error: Map literal exceeds maximum capacity");
                }
                Token k_tok = peek();
                Value key = eval_expr();
                std::string disp_key;
                std::string internal_key = make_map_key(key, k_tok.line, k_tok.col, disp_key);
                consume(":");
                Value val = eval_expr();

                if (m->entries.find(internal_key) == m->entries.end()) {
                    m->key_order.push_back(key);
                }
                m->entries[internal_key] = std::move(val);

                if (peek().val == ",") consume(",");
                else break;
            }
        }
        consume("}");
        return m;
    }

    StructPtr instantiate_struct(const std::string& struct_name, const Token& name_tok) {
        auto it = structs.find(struct_name);
        if (it == structs.end()) {
            throw err_at(name_tok, "Reference Error: Unknown struct '" + struct_name + "'");
        }
        const StructDef& def = it->second;
        auto instance = std::make_shared<CStruct>();
        instance->type_name = struct_name;

        size_t saved_pos = pos;
        for (const auto& f : def.fields) {
            instance->field_order.push_back(f.name);
            if (f.has_default) {
                pos = f.default_pos;
                Value def_val = eval_expr();
                instance->fields[f.name] = StructFieldSlot{std::move(def_val), true};
            } else {
                instance->fields[f.name] = StructFieldSlot{int64_t(0), false};
            }
        }
        pos = saved_pos;

        consume("{");
        if (peek().val != "}") {
            while (true) {
                Token f_tok = peek();
                if (f_tok.kind != TokKind::ID) {
                    throw err("Syntax Error: Expected field name in '" + struct_name + "' literal", false);
                }
                std::string fname = consume();
                auto f_it = instance->fields.find(fname);
                if (f_it == instance->fields.end()) {
                    throw err_at(f_tok, "Missing-Field Safety Error: Struct '" + struct_name + "' has no field '" + fname + "'");
                }
                consume(":");
                Value fval = eval_expr();
                f_it->second = StructFieldSlot{std::move(fval), true};

                if (peek().val == ",") consume(",");
                else break;
            }
        }
        consume("}");
        return instance;
    }

    Value parse_initializer_value() {
        if (peek().val == "{") return parse_map_literal(peek());
        if (peek().val == "[") return parse_array_literal(peek());
        return eval_expr();
    }

    void exec_let_decl(bool is_global = false) {
        consume("let");
        while (true) {
            Token name_tok = peek();
            if (name_tok.kind != TokKind::ID) {
                throw err("Syntax Error: Expected variable name after 'let', got '" + name_tok.val + "'", false);
            }
            std::string name = consume();
            if (peek().val == "=") {
                consume("=");
                Value val = parse_initializer_value();
                if (is_global) scopes[0][name] = VarSlot{std::move(val), true};
                else set_var(name, std::move(val), true, true, name_tok);
            } else {
                if (is_global) scopes[0][name] = VarSlot{int64_t(0), false};
                else set_var(name, 0, true, false, name_tok);
            }

            if (peek().val == ",") consume(",");
            else break;
        }
    }

    void exec_switch() {
        consume("switch");
        consume("(");
        Token expr_tok = peek();
        Value target = eval_expr();
        consume(")");

        if (std::holds_alternative<ArrayPtr>(target) || std::holds_alternative<MapPtr>(target) ||
            std::holds_alternative<StructPtr>(target) || std::holds_alternative<double>(target)) {
            throw err_at(expr_tok, "Type Error: switch() expression must be int, char, or string, got " + type_name(target));
        }

        Token open_tok = peek();
        consume("{");

        struct CaseEntry {
            Value val;
            size_t stmt_pos;
            Token tok;
        };
        std::vector<CaseEntry> cases;
        size_t default_pos = std::string::npos;

        int brace_depth = 1;
        while (brace_depth > 0) {
            if (peek().kind == TokKind::END) throw err_at(open_tok, "Syntax Error: Unclosed '{' in switch statement", false);
            if (peek().val == "{") {
                brace_depth++;
                consume();
            } else if (peek().val == "}") {
                brace_depth--;
                consume();
            } else if (brace_depth == 1 && peek().kind == TokKind::CASE) {
                Token case_tok = peek();
                consume("case");
                Token val_tok = peek();
                Value case_val = eval_expr();
                if (std::holds_alternative<ArrayPtr>(case_val) || std::holds_alternative<MapPtr>(case_val) ||
                    std::holds_alternative<StructPtr>(case_val) || std::holds_alternative<double>(case_val)) {
                    throw err_at(val_tok, "Type Error: case label must be int, char, or string, got " + type_name(case_val));
                }
                consume(":");
                cases.push_back({std::move(case_val), pos, case_tok});
            } else if (brace_depth == 1 && peek().kind == TokKind::DEFAULT) {
                if (default_pos != std::string::npos) {
                    throw err("Syntax Error: Multiple 'default' labels inside the same switch statement", false);
                }
                consume("default");
                consume(":");
                default_pos = pos;
            } else {
                consume();
            }
        }
        size_t switch_end_pos = pos;

        size_t exec_start = default_pos;
        for (const auto& c : cases) {
            bool matched = false;
            if (std::holds_alternative<std::string>(target) && std::holds_alternative<std::string>(c.val)) {
                matched = (std::get<std::string>(target) == std::get<std::string>(c.val));
            } else if (!std::holds_alternative<std::string>(target) && !std::holds_alternative<std::string>(c.val)) {
                matched = (to_int(target, expr_tok.line, expr_tok.col) == to_int(c.val, c.tok.line, c.tok.col));
            }
            if (matched) {
                exec_start = c.stmt_pos;
                break;
            }
        }

        if (exec_start == std::string::npos) {
            pos = switch_end_pos;
            return;
        }

        pos = exec_start;
        scopes.emplace_back();
        switch_depth++;
        try {
            while (peek().val != "}" && peek().kind != TokKind::END) {
                if (peek().kind == TokKind::CASE) {
                    consume("case");
                    eval_expr();
                    consume(":");
                    continue;
                }
                if (peek().kind == TokKind::DEFAULT) {
                    consume("default");
                    consume(":");
                    continue;
                }
                exec_stmt();
            }
        } catch (const BreakSignal&) {
        } catch (...) {
            switch_depth--;
            scopes.pop_back();
            throw;
        }
        switch_depth--;
        scopes.pop_back();
        pos = switch_end_pos;
    }

    void exec_try_catch() {
        consume("try");
        size_t try_pos = pos;
        size_t base_scope_depth = scopes.size();

        try {
            exec_block();
            consume("catch");
            consume("(");
            if (peek().kind != TokKind::ID) throw err("Syntax Error: Expected error variable name in catch(...)", false);
            consume();
            consume(")");
            skip_block();
        } catch (const CError& ce) {
            if (!ce.catchable) throw;

            while (scopes.size() > base_scope_depth) scopes.pop_back();

            pos = try_pos;
            skip_block();
            consume("catch");
            consume("(");
            Token err_var_tok = peek();
            if (err_var_tok.kind != TokKind::ID) {
                throw err("Syntax Error: Expected error variable name in catch(...)", false);
            }
            std::string err_var = consume();
            consume(")");

            consume("{");
            scopes.emplace_back();
            scopes.back()[err_var] = VarSlot{std::string(ce.what()), true};
            try {
                while (peek().val != "}" && peek().kind != TokKind::END) exec_stmt();
            } catch (...) {
                scopes.pop_back();
                throw;
            }
            scopes.pop_back();
            consume("}");
        }
    }

    void exec_print(bool newline) {
        consume();
        consume("(");
        if (peek().val != ")") {
            while (true) {
                Token arg_tok = peek();
                Value val = eval_expr();
                std::cout << to_str(val, 0, arg_tok.line, arg_tok.col);
                if (peek().val == ",") consume(",");
                else break;
            }
        }
        consume(")");
        if (newline) std::cout << "\n";
    }

    void exec_printf() {
        consume("printf");
        consume("(");
        Token fmt_tok = peek();
        if (fmt_tok.kind != TokKind::STR_LIT) {
            throw err("Security Error: Format string vulnerability blocked — printf() requires a constant string literal as its first argument");
        }
        std::string fmt = consume();
        std::vector<std::pair<Value, Token>> args;
        while (peek().val == ",") {
            consume(",");
            Token arg_tok = peek();
            args.push_back({eval_expr(), arg_tok});
        }
        consume(")");

        size_t arg_idx = 0;
        for (size_t i = 0; i < fmt.size(); ++i) {
            if (fmt[i] == '%' && i + 1 < fmt.size()) {
                char spec = fmt[i + 1];
                if (spec == '%') { std::cout << '%'; i++; continue; }
                if (spec == 'n' || spec == 'p') {
                    throw err_at(fmt_tok, std::string("Security Error: Dangerous format specifier %") + spec + " is forbidden in C$");
                }
                if (arg_idx >= args.size()) {
                    throw err_at(fmt_tok, "Format String Error: Too few arguments for printf() format string");
                }
                const Value& arg = args[arg_idx].first;
                const Token& arg_tok = args[arg_idx].second;
                arg_idx++;

                if (spec == 'd') std::cout << to_int(arg, arg_tok.line, arg_tok.col);
                else if (spec == 'f') std::cout << to_double(arg, arg_tok.line, arg_tok.col);
                else if (spec == 'c') std::cout << static_cast<char>(to_int(arg, arg_tok.line, arg_tok.col) & 0xFF);
                else if (spec == 's') std::cout << to_str(arg, 0, arg_tok.line, arg_tok.col);
                else throw err_at(fmt_tok, std::string("Format String Error: Unsupported printf specifier %") + spec);
                i++;
            } else {
                std::cout << fmt[i];
            }
        }
        if (arg_idx != args.size()) {
            throw err_at(fmt_tok, "Format String Error: Unused extra arguments passed to printf()");
        }
    }

    Value exec_scanf() {
        consume("scanf");
        consume("(");
        Token fmt_tok = peek();
        if (fmt_tok.kind != TokKind::STR_LIT) {
            throw err("Security Error: Format string vulnerability blocked — scanf() requires a constant string literal as its first argument");
        }
        std::string fmt = consume();

        if (peek().val == ")") {
            consume(")");
            std::cin >> std::ws;
            std::string buf;
            while (std::cin.peek() != EOF && !std::isspace(std::cin.peek())) {
                if (buf.size() >= MAX_SCANF_INPUT) {
                    throw err_at(fmt_tok, "Buffer Overflow Blocked: scanf() input exceeds maximum safe length");
                }
                char ch = static_cast<char>(std::cin.get());
                if (ch == '\0') throw err_at(fmt_tok, "Security Error: Null-byte injection blocked in scanf()");
                buf.push_back(ch);
            }
            if (fmt == "%d" || fmt == "%i") return to_int(buf, fmt_tok.line, fmt_tok.col);
            if (fmt == "%f") return to_double(buf, fmt_tok.line, fmt_tok.col);
            if (fmt == "%c") return buf.empty() ? '\0' : buf[0];
            if (fmt == "%s") return buf;
            throw err_at(fmt_tok, "Format String Error: Unsupported scanf() format '" + fmt + "'");
        }

        struct ScanTarget {
            std::string name;
            Token tok;
            bool has_subscript = false;
            Value subscript_val;
            Token subscript_tok;
        };
        std::vector<ScanTarget> targets;

        while (peek().val == ",") {
            consume(",");
            if (peek().val == "&") consume("&");
            Token t_tok = peek();
            if (t_tok.kind != TokKind::ID) {
                throw err("Syntax Error: scanf() expects variable targets (e.g., &x or x)", false);
            }
            ScanTarget target{consume(), t_tok, false, 0, t_tok};
            if (peek().val == "[") {
                consume("[");
                target.has_subscript = true;
                target.subscript_tok = peek();
                target.subscript_val = eval_expr();
                consume("]");
            }
            targets.push_back(target);
        }
        consume(")");

        size_t arg_idx = 0;
        int64_t items_read = 0;

        for (size_t i = 0; i < fmt.size(); ++i) {
            if (std::isspace(static_cast<unsigned char>(fmt[i]))) {
                std::cin >> std::ws;
                continue;
            }
            if (fmt[i] == '%') {
                i++;
                if (i >= fmt.size()) throw err_at(fmt_tok, "Format String Error: Trailing '%' in scanf()");
                if (fmt[i] == '%') {
                    char c;
                    if (!std::cin.get(c) || c != '%') return items_read;
                    continue;
                }
                char spec = fmt[i];
                if (arg_idx >= targets.size()) throw err_at(fmt_tok, "Format String Error: Too few target variables for scanf()");
                const ScanTarget& target = targets[arg_idx++];

                std::cin >> std::ws;
                if (std::cin.peek() == EOF) return items_read;
                std::string buf;
                while (std::cin.peek() != EOF && !std::isspace(std::cin.peek())) {
                    if (buf.size() >= MAX_SCANF_INPUT) return items_read;
                    buf.push_back(static_cast<char>(std::cin.get()));
                }
                if (buf.empty()) return items_read;

                Value parsed_val;
                if (spec == 'd') parsed_val = to_int(buf, target.tok.line, target.tok.col);
                else if (spec == 'f') parsed_val = to_double(buf, target.tok.line, target.tok.col);
                else if (spec == 'c') parsed_val = buf[0];
                else if (spec == 's') parsed_val = std::move(buf);
                else throw err_at(fmt_tok, std::string("Format String Error: Unsupported scanf specifier %") + spec);

                if (target.has_subscript) {
                    Value container = get_var(target.name, target.tok);
                    if (std::holds_alternative<MapPtr>(container)) {
                        set_map_elem(target.name, target.subscript_val, std::move(parsed_val), target.tok, target.subscript_tok);
                    } else {
                        int64_t idx = to_int(target.subscript_val, target.subscript_tok.line, target.subscript_tok.col);
                        set_array_elem(target.name, idx, std::move(parsed_val), target.tok);
                    }
                } else {
                    set_var(target.name, std::move(parsed_val), false, true, target.tok);
                }
                items_read++;
            }
        }
        return items_read;
    }

    void exec_for() {
        consume("for");
        consume("(");

        if (peek().kind == TokKind::ID && peek(1).kind == TokKind::IN) {
            std::string item_name = consume();
            consume("in");
            Token col_tok = peek();
            Value collection = eval_expr();
            consume(")");

            std::vector<Value> items;
            if (std::holds_alternative<ArrayPtr>(collection)) {
                items = std::get<ArrayPtr>(collection)->elements;
            } else if (std::holds_alternative<MapPtr>(collection)) {
                items = std::get<MapPtr>(collection)->key_order;
            } else if (std::holds_alternative<StructPtr>(collection)) {
                for (const auto& f : std::get<StructPtr>(collection)->field_order) {
                    items.emplace_back(f);
                }
            } else if (std::holds_alternative<std::string>(collection)) {
                for (char ch : std::get<std::string>(collection)) items.emplace_back(ch);
            } else {
                throw err_at(col_tok, "Type Error: Cannot iterate over type " + type_name(collection));
            }

            if (items.empty()) {
                skip_block_or_stmt();
                return;
            }

            size_t body_start = pos;
            skip_block_or_stmt();
            size_t end_pos = pos;

            scopes.emplace_back();
            loop_depth++;
            try {
                for (const auto& elem : items) {
                    tick();
                    scopes.back()[item_name] = VarSlot{elem, true};
                    pos = body_start;
                    try {
                        exec_block_or_stmt();
                    } catch (const ContinueSignal&) {
                        continue;
                    } catch (const BreakSignal&) {
                        break;
                    }
                }
            } catch (...) {
                loop_depth--;
                scopes.pop_back();
                throw;
            }
            loop_depth--;
            scopes.pop_back();
            pos = end_pos;
            return;
        }

        scopes.emplace_back();
        loop_depth++;
        try {
            mutated_this_stmt.clear();
            if (peek().kind == TokKind::LET) exec_let_decl();
            else if (peek().val != ";") eval_expr();
            consume(";");

            size_t cond_pos = pos;
            while (true) {
                tick();
                pos = cond_pos;
                mutated_this_stmt.clear();
                bool cond = (peek().val == ";") ? true : to_bool(eval_expr());
                consume(";");
                size_t step_pos = pos;

                int depth = 0;
                while (!(depth == 0 && peek().val == ")")) {
                    if (peek().kind == TokKind::END) throw err("Syntax Error: Unclosed '(' in for loop", false);
                    std::string t = consume();
                    if (t == "(") depth++;
                    else if (t == ")") depth--;
                }
                consume(")");

                if (!cond) {
                    skip_block_or_stmt();
                    break;
                }

                size_t body_start = pos;
                skip_block_or_stmt();
                size_t end_pos = pos;
                pos = body_start;

                try {
                    exec_block_or_stmt();
                } catch (const ContinueSignal&) {
                    pos = end_pos;
                } catch (const BreakSignal&) {
                    pos = end_pos;
                    break;
                }

                pos = step_pos;
                mutated_this_stmt.clear();
                if (peek().val != ")") eval_expr();
                pos = end_pos;
            }
        } catch (...) {
            loop_depth--;
            scopes.pop_back();
            throw;
        }
        loop_depth--;
        scopes.pop_back();
    }

    void exec_stmt() {
        tick();
        mutated_this_stmt.clear();
        TokKind k = peek().kind;

        if (is_legacy_type_token(k) && !is_cast_call()) {
            throw err("Syntax Error: Use 'let' to declare variables (e.g., 'let " + peek(1).val + " = ...;')", false);
        }
        if (k == TokKind::CHANGE) {
            throw err("Syntax Error: 'change' is no longer needed; reassign 'let' variables directly with '='", false);
        }

        if (k == TokKind::LET) {
            exec_let_decl(false);
            consume(";");
        } else if (k == TokKind::SWITCH) {
            exec_switch();
        } else if (k == TokKind::BREAK) {
            Token br_tok = peek();
            consume("break");
            consume(";");
            if (loop_depth == 0 && switch_depth == 0) {
                throw err_at(br_tok, "Syntax Error: 'break' statement not within a loop or switch", false);
            }
            throw BreakSignal{br_tok};
        } else if (k == TokKind::CONTINUE) {
            Token ct_tok = peek();
            consume("continue");
            consume(";");
            if (loop_depth == 0) {
                throw err_at(ct_tok, "Syntax Error: 'continue' statement not within a loop", false);
            }
            throw ContinueSignal{ct_tok};
        } else if (k == TokKind::TRY) {
            exec_try_catch();
        } else if (k == TokKind::PRINTF) {
            exec_printf();
            consume(";");
        } else if (k == TokKind::PRINT) {
            exec_print(false);
            consume(";");
        } else if (k == TokKind::PRINTLN) {
            exec_print(true);
            consume(";");
        } else if (k == TokKind::RETURN) {
            consume("return");
            Value val = (peek().val == ";") ? Value(int64_t(0)) : eval_expr();
            consume(";");
            throw ReturnSignal{val};
        } else if (k == TokKind::IF) {
            consume("if");
            consume("(");
            bool cond = to_bool(eval_expr());
            consume(")");
            if (cond) {
                exec_block_or_stmt();
                if (peek().kind == TokKind::ELSE) {
                    consume("else");
                    skip_block_or_stmt();
                }
            } else {
                skip_block_or_stmt();
                if (peek().kind == TokKind::ELSE) {
                    consume("else");
                    exec_block_or_stmt();
                }
            }
        } else if (k == TokKind::WHILE) {
            consume("while");
            size_t loop_start = pos;
            loop_depth++;
            try {
                while (true) {
                    tick();
                    mutated_this_stmt.clear();
                    pos = loop_start;
                    consume("(");
                    bool cond = to_bool(eval_expr());
                    consume(")");
                    if (!cond) {
                        skip_block_or_stmt();
                        break;
                    }
                    size_t body_start = pos;
                    skip_block_or_stmt();
                    size_t end_pos = pos;
                    pos = body_start;

                    try {
                        exec_block_or_stmt();
                    } catch (const ContinueSignal&) {
                        pos = end_pos;
                        continue;
                    } catch (const BreakSignal&) {
                        pos = end_pos;
                        break;
                    }
                }
            } catch (...) {
                loop_depth--;
                throw;
            }
            loop_depth--;
        } else if (k == TokKind::FOR) {
            exec_for();
        } else if (peek().val == ";") {
            consume(";");
        } else {
            eval_expr();
            consume(";");
        }
    }

    Value apply_binary(const Value& l, const Value& r, const Token& op_tok) {
        const std::string& op = op_tok.val;
        int line = op_tok.line, col = op_tok.col;

        if (op == "+" && (std::holds_alternative<std::string>(l) || std::holds_alternative<std::string>(r))) {
            std::string combined = to_str(l, 0, line, col) + to_str(r, 0, line, col);
            if (combined.size() > MAX_STRING_LEN) {
                throw err_at(op_tok, "Memory Safety Error: String concatenation exceeded max safe length");
            }
            return combined;
        }
        if (std::holds_alternative<std::string>(l) && std::holds_alternative<std::string>(r)) {
            const auto& ls = std::get<std::string>(l);
            const auto& rs = std::get<std::string>(r);
            if (op == "==") return int64_t(ls == rs);
            if (op == "!=") return int64_t(ls != rs);
            if (op == "<")  return int64_t(ls < rs);
            if (op == ">")  return int64_t(ls > rs);
            if (op == "<=") return int64_t(ls <= rs);
            if (op == ">=") return int64_t(ls >= rs);
        }

        if (op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>") {
            if (!std::holds_alternative<int64_t>(l) || !std::holds_alternative<int64_t>(r)) {
                throw err_at(op_tok, "Type Error: Bitwise operator '" + op + "' requires integer operands, got " +
                                     type_name(l) + " and " + type_name(r));
            }
            int64_t li = std::get<int64_t>(l), ri = std::get<int64_t>(r);
            if (op == "&")  return li & ri;
            if (op == "|")  return li | ri;
            if (op == "^")  return li ^ ri;
            if (op == "<<") return safe_shl(li, ri, line, col);
            if (op == ">>") return safe_shr(li, ri, line, col);
        }

        bool use_float = std::holds_alternative<double>(l) || std::holds_alternative<double>(r);
        if (use_float) {
            double ld = to_double(l, line, col), rd = to_double(r, line, col);
            double res = 0.0;
            if (op == "+")  res = ld + rd;
            else if (op == "-")  res = ld - rd;
            else if (op == "*")  res = ld * rd;
            else if (op == "/") {
                if (rd == 0.0) throw err_at(op_tok, "Undefined Behavior Blocked: Floating-point division by zero");
                res = ld / rd;
            }
            else if (op == "==") return int64_t(ld == rd);
            else if (op == "!=") return int64_t(ld != rd);
            else if (op == "<")  return int64_t(ld < rd);
            else if (op == ">")  return int64_t(ld > rd);
            else if (op == "<=") return int64_t(ld <= rd);
            else if (op == ">=") return int64_t(ld >= rd);
            else throw err_at(op_tok, "Type Error: Invalid operator '" + op + "' for float");

            if (!std::isfinite(res)) {
                throw err_at(op_tok, "Undefined Behavior Blocked: Floating-point overflow or NaN produced");
            }
            return res;
        } else {
            int64_t li = to_int(l, line, col), ri = to_int(r, line, col);
            if (op == "+")  return safe_add(li, ri, line, col);
            if (op == "-")  return safe_sub(li, ri, line, col);
            if (op == "*")  return safe_mul(li, ri, line, col);
            if (op == "/")  return safe_div(li, ri, line, col);
            if (op == "%")  return safe_mod(li, ri, line, col);
            if (op == "==") return int64_t(li == ri);
            if (op == "!=") return int64_t(li != ri);
            if (op == "<")  return int64_t(li < ri);
            if (op == ">")  return int64_t(li > ri);
            if (op == "<=") return int64_t(li <= ri);
            if (op == ">=") return int64_t(li >= ri);
        }
        throw err_at(op_tok, "Type Error: Invalid operator '" + op + "' for types " + type_name(l) + " and " + type_name(r));
    }

    bool is_assign_op(const std::string& op) const {
        return op == "=" || op == "+=" || op == "-=" || op == "*=" || op == "/=" || op == "%=";
    }

    Value eval_expr() {
        if (peek().kind == TokKind::ID) {
            std::string op = peek(1).val;
            if (is_assign_op(op)) {
                Token name_tok = peek();
                std::string name = consume();
                Token op_tok = peek();
                consume();
                mark_mutated(name, name_tok);
                Value rhs = (op == "=") ? parse_initializer_value() : eval_expr();
                Value res = (op == "=") ? rhs : apply_binary(get_var(name, name_tok), rhs, Token{TokKind::OP, op.substr(0, 1), op_tok.line, op_tok.col});
                set_var(name, res, false, true, name_tok);
                return get_var(name, name_tok);
            }

            if (peek(1).val == ".") {
                size_t saved = pos;
                Token root_tok = peek();
                std::string root_name = consume();
                std::vector<std::pair<std::string, Token>> chain;
                while (peek().val == ".") {
                    Token dot_tok = peek();
                    consume(".");
                    if (peek().kind != TokKind::ID) {
                        throw err("Syntax Error: Expected field name after '.'", false);
                    }
                    chain.push_back({consume(), dot_tok});
                }
                if (is_assign_op(peek().val)) {
                    Token op_tok = peek();
                    std::string sub_op = consume();
                    Value rhs = (sub_op == "=") ? parse_initializer_value() : eval_expr();
                    Value target = get_var(root_name, root_tok);
                    for (size_t i = 0; i + 1 < chain.size(); ++i) {
                        target = get_struct_field(target, chain[i].first, chain[i].second);
                    }
                    const auto& last_field = chain.back();
                    Value res = rhs;
                    if (sub_op != "=") {
                        Value cur_fval = get_struct_field(target, last_field.first, last_field.second);
                        res = apply_binary(cur_fval, rhs, Token{TokKind::OP, sub_op.substr(0, 1), op_tok.line, op_tok.col});
                    }
                    set_struct_field(target, last_field.first, res, last_field.second);
                    return res;
                }
                pos = saved;
            }

            if (peek(1).val == "[") {
                size_t saved = pos;
                Token name_tok = peek();
                std::string name = consume();
                consume("[");
                Token key_tok = peek();
                Value key_val = eval_expr();
                consume("]");
                std::string sub_op = peek().val;
                if (is_assign_op(sub_op)) {
                    Token op_tok = peek();
                    consume();
                    Value rhs = (sub_op == "=") ? parse_initializer_value() : eval_expr();
                    Value container = get_var(name, name_tok);

                    if (std::holds_alternative<ArrayPtr>(container)) {
                        int64_t idx = to_int(key_val, key_tok.line, key_tok.col);
                        const auto& elems = std::get<ArrayPtr>(container)->elements;
                        if (idx < 0 || static_cast<size_t>(idx) >= elems.size()) {
                            throw err_at(key_tok, "Undefined Behavior Blocked (Out-of-Bounds Write): Index " + std::to_string(idx) +
                                                  " is outside array '" + name + "' (valid indices: 0.." +
                                                  (elems.empty() ? "none - array is empty" : std::to_string(elems.size() - 1)) + ")");
                        }
                        Value res = (sub_op == "=") ? rhs : apply_binary(elems[idx], rhs, Token{TokKind::OP, sub_op.substr(0, 1), op_tok.line, op_tok.col});
                        set_array_elem(name, idx, res, name_tok);
                        return std::get<ArrayPtr>(get_var(name, name_tok))->elements[idx];
                    } else if (std::holds_alternative<MapPtr>(container)) {
                        auto& m = std::get<MapPtr>(container);
                        std::string disp_key;
                        std::string internal_key = make_map_key(key_val, key_tok.line, key_tok.col, disp_key);
                        Value res = rhs;
                        if (sub_op != "=") {
                            auto it = m->entries.find(internal_key);
                            if (it == m->entries.end()) {
                                throw err_at(key_tok, "Missing-Key Safety Error: Cannot apply '" + sub_op + "' to missing key " + disp_key + " in map '" + name + "'");
                            }
                            res = apply_binary(it->second, rhs, Token{TokKind::OP, sub_op.substr(0, 1), op_tok.line, op_tok.col});
                        }
                        set_map_elem(name, key_val, res, name_tok, key_tok);
                        return m->entries[internal_key];
                    } else {
                        throw err_at(name_tok, "Type Error: '" + name + "' is not an array or map");
                    }
                }
                pos = saved;
            }
        }
        return eval_or();
    }

    Value eval_or() {
        Value left = eval_and();
        while (peek().val == "||" || peek().kind == TokKind::OR) {
            consume();
            if (to_bool(left)) {
                left = int64_t(1);
                Value right = eval_and();
                (void)right;
            } else {
                Value right = eval_and();
                left = to_bool(right) ? int64_t(1) : int64_t(0);
            }
        }
        return left;
    }

    Value eval_and() {
        Value left = eval_bit_or();
        while (peek().val == "&&" || peek().kind == TokKind::AND) {
            consume();
            Value right = eval_bit_or();
            left = (to_bool(left) && to_bool(right)) ? int64_t(1) : int64_t(0);
        }
        return left;
    }

    Value eval_bit_or() {
        Value left = eval_bit_xor();
        while (peek().val == "|") {
            Token op_tok = peek();
            consume("|");
            left = apply_binary(left, eval_bit_xor(), op_tok);
        }
        return left;
    }

    Value eval_bit_xor() {
        Value left = eval_bit_and();
        while (peek().val == "^") {
            Token op_tok = peek();
            consume("^");
            left = apply_binary(left, eval_bit_and(), op_tok);
        }
        return left;
    }

    Value eval_bit_and() {
        Value left = eval_eq();
        while (peek().val == "&") {
            Token op_tok = peek();
            consume("&");
            left = apply_binary(left, eval_eq(), op_tok);
        }
        return left;
    }

    Value eval_eq() {
        Value left = eval_rel();
        while (peek().val == "==" || peek().val == "!=") {
            Token op_tok = peek();
            consume();
            left = apply_binary(left, eval_rel(), op_tok);
        }
        return left;
    }

    Value eval_rel() {
        Value left = eval_shift();
        while (peek().val == "<" || peek().val == ">" || peek().val == "<=" || peek().val == ">=" || peek().kind == TokKind::IN) {
            if (peek().kind == TokKind::IN) {
                Token in_tok = peek();
                consume("in");
                Token col_tok = peek();
                Value container = eval_shift();
                if (std::holds_alternative<MapPtr>(container)) {
                    std::string disp_key;
                    std::string internal_key = make_map_key(left, in_tok.line, in_tok.col, disp_key);
                    const auto& m = std::get<MapPtr>(container);
                    left = (m->entries.find(internal_key) != m->entries.end()) ? int64_t(1) : int64_t(0);
                } else if (std::holds_alternative<StructPtr>(container)) {
                    const auto& st = *std::get<StructPtr>(container);
                    std::string fname = to_str(left, 0, in_tok.line, in_tok.col);
                    left = (st.fields.find(fname) != st.fields.end()) ? int64_t(1) : int64_t(0);
                } else if (std::holds_alternative<ArrayPtr>(container)) {
                    const auto& elems = std::get<ArrayPtr>(container)->elements;
                    int64_t found = 0;
                    for (const auto& el : elems) {
                        if (el.index() == left.index() && to_str(el) == to_str(left)) {
                            found = 1;
                            break;
                        }
                    }
                    left = found;
                } else if (std::holds_alternative<std::string>(container)) {
                    const auto& haystack = std::get<std::string>(container);
                    std::string needle = to_str(left, 0, in_tok.line, in_tok.col);
                    left = (haystack.find(needle) != std::string::npos) ? int64_t(1) : int64_t(0);
                } else {
                    throw err_at(col_tok, "Type Error: 'in' requires a map, struct, array, or string, got " + type_name(container));
                }
            } else {
                Token op_tok = peek();
                consume();
                left = apply_binary(left, eval_shift(), op_tok);
            }
        }
        return left;
    }

    Value eval_shift() {
        Value left = eval_add();
        while (peek().val == "<<" || peek().val == ">>") {
            Token op_tok = peek();
            consume();
            left = apply_binary(left, eval_add(), op_tok);
        }
        return left;
    }

    Value eval_add() {
        Value left = eval_mul();
        while (peek().val == "+" || peek().val == "-") {
            Token op_tok = peek();
            consume();
            left = apply_binary(left, eval_mul(), op_tok);
        }
        return left;
    }

    Value eval_mul() {
        Value left = eval_unary();
        while (peek().val == "*" || peek().val == "/" || peek().val == "%") {
            Token op_tok = peek();
            consume();
            left = apply_binary(left, eval_unary(), op_tok);
        }
        return left;
    }

    Value eval_unary() {
        std::string v = peek().val;
        if (v == "-" || v == "!" || peek().kind == TokKind::NOT || v == "~" || v == "++" || v == "--") {
            Token op_tok = peek();
            std::string op = consume();
            if (op == "++" || op == "--") {
                Token name_tok = peek();
                if (name_tok.kind != TokKind::ID) throw err("Syntax Error: Expected variable name after '" + op + "'", false);
                std::string name = consume();
                mark_mutated(name, name_tok);
                Value nv = apply_binary(get_var(name, name_tok), 1, Token{TokKind::OP, op == "++" ? "+" : "-", op_tok.line, op_tok.col});
                set_var(name, nv, false, true, name_tok);
                return get_var(name, name_tok);
            }
            Value operand = eval_unary();
            if (op == "!" || op_tok.kind == TokKind::NOT) return to_bool(operand) ? 0 : 1;
            if (op == "~") {
                if (!std::holds_alternative<int64_t>(operand)) throw err_at(op_tok, "Type Error: Bitwise '~' requires an integer");
                return ~std::get<int64_t>(operand);
            }
            if (std::holds_alternative<double>(operand)) return -std::get<double>(operand);
            return safe_sub(0, to_int(operand, op_tok.line, op_tok.col), op_tok.line, op_tok.col);
        }
        return eval_postfix();
    }

    Value eval_postfix() {
        Value val = eval_primary();
        while (true) {
            if (peek().val == "[") {
                Token br_tok = peek();
                consume("[");
                Token key_tok = peek();
                Value key_val = eval_expr();
                consume("]");

                if (std::holds_alternative<ArrayPtr>(val)) {
                    int64_t idx = to_int(key_val, key_tok.line, key_tok.col);
                    const auto& elems = std::get<ArrayPtr>(val)->elements;
                    if (idx < 0 || static_cast<size_t>(idx) >= elems.size()) {
                        throw err_at(key_tok, "Undefined Behavior Blocked (Out-of-Bounds Read): Index " + std::to_string(idx) +
                                              " is outside array (valid indices: 0.." +
                                              (elems.empty() ? "none - array is empty" : std::to_string(elems.size() - 1)) + ")");
                    }
                    val = elems[idx];
                } else if (std::holds_alternative<MapPtr>(val)) {
                    std::string disp_key;
                    std::string internal_key = make_map_key(key_val, key_tok.line, key_tok.col, disp_key);
                    const auto& m = std::get<MapPtr>(val);
                    auto it = m->entries.find(internal_key);
                    if (it == m->entries.end()) {
                        throw err_at(key_tok, "Missing-Key Safety Error: Key " + disp_key + " does not exist in map");
                    }
                    val = it->second;
                } else if (std::holds_alternative<std::string>(val)) {
                    int64_t idx = to_int(key_val, key_tok.line, key_tok.col);
                    const auto& s = std::get<std::string>(val);
                    if (idx < 0 || static_cast<size_t>(idx) >= s.size()) {
                        throw err_at(key_tok, "Undefined Behavior Blocked (Out-of-Bounds Read): Index " + std::to_string(idx) +
                                              " is outside string (valid indices: 0.." +
                                              (s.empty() ? "none - string is empty" : std::to_string(s.size() - 1)) + ")");
                    }
                    val = s[idx];
                } else {
                    throw err_at(br_tok, "Type Error: Cannot index into type " + type_name(val));
                }
            } else if (peek().val == ".") {
                Token dot_tok = peek();
                consume(".");
                if (peek().kind != TokKind::ID) {
                    throw err("Syntax Error: Expected field name after '.'", false);
                }
                std::string fname = consume();
                val = get_struct_field(val, fname, dot_tok);
            } else {
                break;
            }
        }
        return val;
    }

    Value eval_primary() {
        Token tok = peek();
        if (tok.kind == TokKind::INT_LIT) {
            try { return static_cast<int64_t>(std::stoll(consume())); }
            catch (...) { throw err_at(tok, "Undefined Behavior Blocked: Integer literal '" + tok.val + "' overflows 64-bit int range"); }
        }
        if (tok.kind == TokKind::FLOAT_LIT) {
            try {
                double d = std::stod(consume());
                if (!std::isfinite(d)) throw std::out_of_range("inf");
                return d;
            } catch (...) {
                throw err_at(tok, "Undefined Behavior Blocked: Float literal '" + tok.val + "' out of range");
            }
        }
        if (tok.kind == TokKind::CHAR_LIT) return consume()[0];
        if (tok.kind == TokKind::STR_LIT) return consume();
        if (tok.kind == TokKind::TRUE_LIT) { consume(); return int64_t(1); }
        if (tok.kind == TokKind::FALSE_LIT) { consume(); return int64_t(0); }
        if (tok.val == "[") return parse_array_literal(tok);
        if (tok.val == "{") return parse_map_literal(tok);

        if (is_cast_call()) {
            TokKind ck = tok.kind;
            consume();
            consume("(");
            Token arg_tok = peek();
            Value arg = eval_expr();
            consume(")");
            VarType target = (ck == TokKind::INT) ? VarType::INT :
                             (ck == TokKind::FLOAT) ? VarType::FLOAT :
                             (ck == TokKind::CHAR) ? VarType::CHAR : VarType::STRING;
            return cast_value(arg, target, arg_tok.line, arg_tok.col);
        }

        if (tok.kind == TokKind::ARGS) {
            consume("args");
            consume("(");
            consume(")");
            auto arr = std::make_shared<CArray>();
            for (const auto& s : cli_args) arr->elements.emplace_back(s);
            return arr;
        }

        if (tok.kind == TokKind::READ_FILE) {
            consume("read_file");
            consume("(");
            Token path_tok = peek();
            Value path_val = eval_expr();
            consume(")");
            if (!std::holds_alternative<std::string>(path_val)) {
                throw err_at(path_tok, "Type Error: read_file() expects a string path, got " + type_name(path_val));
            }
            const std::string& path = std::get<std::string>(path_val);
            validate_sandbox_path(path, path_tok);

            std::ifstream in(path, std::ios::binary);
            if (!in) {
                throw err_at(path_tok, "File I/O Error: Could not open '" + path + "' for reading");
            }
            in.seekg(0, std::ios::end);
            std::streamsize sz = in.tellg();
            if (sz < 0 || static_cast<size_t>(sz) > MAX_FILE_BYTES) {
                throw err_at(path_tok, "Sandbox Limit Error: File '" + path + "' exceeds 1 MB read limit");
            }
            in.seekg(0, std::ios::beg);
            std::string content(static_cast<size_t>(sz), '\0');
            if (sz > 0 && !in.read(&content[0], sz)) {
                throw err_at(path_tok, "File I/O Error: Failed reading from '" + path + "'");
            }
            return content;
        }

        if (tok.kind == TokKind::WRITE_FILE) {
            consume("write_file");
            consume("(");
            Token path_tok = peek();
            Value path_val = eval_expr();
            consume(",");
            Token text_tok = peek();
            Value text_val = eval_expr();
            consume(")");

            if (!std::holds_alternative<std::string>(path_val)) {
                throw err_at(path_tok, "Type Error: write_file() expects a string path, got " + type_name(path_val));
            }
            const std::string& path = std::get<std::string>(path_val);
            validate_sandbox_path(path, path_tok);

            std::string payload = to_str(text_val, 0, text_tok.line, text_tok.col);
            if (payload.size() > MAX_FILE_BYTES) {
                throw err_at(text_tok, "Sandbox Limit Error: write_file() payload exceeds 1 MB write limit");
            }

            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (!out) {
                throw err_at(path_tok, "File I/O Error: Could not open '" + path + "' for writing");
            }
            out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            if (!out) {
                throw err_at(path_tok, "File I/O Error: Failed writing to '" + path + "'");
            }
            return static_cast<int64_t>(payload.size());
        }

        if (tok.kind == TokKind::REMOVE_FILE) {
            consume("remove_file");
            consume("(");
            Token path_tok = peek();
            Value path_val = eval_expr();
            consume(")");
            if (!std::holds_alternative<std::string>(path_val)) {
                throw err_at(path_tok, "Type Error: remove_file() expects a string path, got " + type_name(path_val));
            }
            const std::string& path = std::get<std::string>(path_val);
            validate_sandbox_path(path, path_tok);
            if (std::remove(path.c_str()) != 0) {
                throw err_at(path_tok, "File I/O Error: Could not remove '" + path + "'");
            }
            return int64_t(1);
        }

        if (tok.kind == TokKind::REMOVE_FILE) {
            consume("remove_file");
            consume("(");
            Token path_tok = peek();
            Value path_val = eval_expr();
            consume(")");

            if (!std::holds_alternative<std::string>(path_val)) {
                throw err_at(path_tok, "Type Error: remove_file() expects a string path, got " + type_name(path_val));
            }
            const std::string& path = std::get<std::string>(path_val);
            validate_sandbox_path(path, path_tok);

            if (std::remove(path.c_str()) != 0) {
                throw err_at(path_tok, "File I/O Error: Could not remove '" + path + "'");
            }
            return int64_t(1);
        }

        if (tok.kind == TokKind::EXEC) {
            consume("exec");
            consume("(");
            Token cmd_tok = peek();
            Value cmd_val = eval_expr();
            consume(")");

            if (!std::holds_alternative<std::string>(cmd_val)) {
                throw err_at(cmd_tok, "Type Error: exec() expects a string command, got " + type_name(cmd_val));
            }
            const std::string& cmd = std::get<std::string>(cmd_val);
            if (cmd.empty()) {
                throw err_at(cmd_tok, "Exec Safety Error: Command cannot be empty");
            }
            if (cmd.size() > MAX_EXEC_CMD_LEN) {
                throw err_at(cmd_tok, "Sandbox Limit Error: exec() command exceeds 512 characters");
            }
            if (cmd.find('\0') != std::string::npos) {
                throw err_at(cmd_tok, "Security Error: Null-byte injection blocked in exec()");
            }
            for (size_t i = 0; i < cmd.size(); ++i) {
                char c = cmd[i];
                if (c == ';' || c == '&' || c == '|' || c == '`' || c == '>' || c == '<' || c == '\n' || c == '\r' ||
                    (c == '$' && i + 1 < cmd.size() && cmd[i + 1] == '(')) {
                    throw err_at(cmd_tok, "Security Error: Shell chaining/redirection metacharacter blocked in exec()");
                }
            }

            FILE* pipe = CCASH_POPEN(cmd.c_str(), "r");
            if (!pipe) {
                throw err_at(cmd_tok, "Exec Error: Failed to spawn command '" + cmd + "'");
            }

            std::string output;
            char buf[1024];
            while (size_t n = std::fread(buf, 1, sizeof(buf), pipe)) {
                if (output.size() + n > MAX_EXEC_OUTPUT) {
                    CCASH_PCLOSE(pipe);
                    throw err_at(cmd_tok, "Sandbox Limit Error: exec() output exceeded 64 KB cap");
                }
                output.append(buf, n);
            }
            int status = CCASH_PCLOSE(pipe);
#ifdef _WIN32
            int exit_code = status;
#else
            int exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : status;
#endif

            auto m = std::make_shared<CMap>();
            m->key_order = {std::string("code"), std::string("out")};
            m->entries["string:code"] = static_cast<int64_t>(exit_code);
            m->entries["string:out"] = std::move(output);
            return m;
        }

        if (tok.kind == TokKind::SCANF) {
            return exec_scanf();
        }
        if (tok.kind == TokKind::PUSH) {
            consume("push");
            consume("(");
            Token arr_tok = peek();
            Value target = eval_expr();
            if (!std::holds_alternative<ArrayPtr>(target)) throw err_at(arr_tok, "Type Error: push() expects an array as first argument");
            consume(",");
            Value val = eval_expr();
            consume(")");
            auto& elems = std::get<ArrayPtr>(target)->elements;
            if (elems.size() >= MAX_ARRAY_LEN) {
                throw err_at(tok, "Buffer Overflow Blocked: Array exceeded maximum capacity (" + std::to_string(MAX_ARRAY_LEN) + ")");
            }
            elems.push_back(std::move(val));
            return static_cast<int64_t>(elems.size());
        }
        if (tok.kind == TokKind::POP) {
            consume("pop");
            consume("(");
            Token arr_tok = peek();
            Value target = eval_expr();
            consume(")");
            if (!std::holds_alternative<ArrayPtr>(target)) throw err_at(arr_tok, "Type Error: pop() expects an array");
            auto& elems = std::get<ArrayPtr>(target)->elements;
            if (elems.empty()) throw err_at(tok, "Undefined Behavior Blocked (Buffer Underflow): Cannot pop() from an empty array");
            Value last = std::move(elems.back());
            elems.pop_back();
            return last;
        }
        if (tok.kind == TokKind::LEN) {
            consume("len");
            consume("(");
            Token arg_tok = peek();
            Value target = eval_expr();
            consume(")");
            if (std::holds_alternative<ArrayPtr>(target)) return static_cast<int64_t>(std::get<ArrayPtr>(target)->elements.size());
            if (std::holds_alternative<MapPtr>(target))   return static_cast<int64_t>(std::get<MapPtr>(target)->entries.size());
            if (std::holds_alternative<StructPtr>(target)) return static_cast<int64_t>(std::get<StructPtr>(target)->field_order.size());
            if (std::holds_alternative<std::string>(target)) return static_cast<int64_t>(std::get<std::string>(target).size());
            throw err_at(arg_tok, "Type Error: len() expects an array, map, struct, or string, got " + type_name(target));
        }
        if (tok.kind == TokKind::HAS) {
            consume("has");
            consume("(");
            Token map_tok = peek();
            Value target = eval_expr();
            consume(",");
            Token key_tok = peek();
            Value key = eval_expr();
            consume(")");

            if (std::holds_alternative<MapPtr>(target)) {
                std::string disp_key;
                std::string internal_key = make_map_key(key, key_tok.line, key_tok.col, disp_key);
                const auto& m = std::get<MapPtr>(target);
                return (m->entries.find(internal_key) != m->entries.end()) ? int64_t(1) : int64_t(0);
            }
            if (std::holds_alternative<StructPtr>(target)) {
                const auto& st = *std::get<StructPtr>(target);
                std::string fname = to_str(key, 0, key_tok.line, key_tok.col);
                return (st.fields.find(fname) != st.fields.end()) ? int64_t(1) : int64_t(0);
            }
            throw err_at(map_tok, "Type Error: has() expects a map or struct as first argument, got " + type_name(target));
        }
        if (tok.kind == TokKind::DEL) {
            consume("del");
            consume("(");
            Token map_tok = peek();
            Value target = eval_expr();
            if (!std::holds_alternative<MapPtr>(target)) {
                throw err_at(map_tok, "Type Error: del() expects a map as first argument, got " + type_name(target));
            }
            consume(",");
            Token key_tok = peek();
            Value key = eval_expr();
            consume(")");

            std::string disp_key;
            std::string internal_key = make_map_key(key, key_tok.line, key_tok.col, disp_key);
            auto& m = std::get<MapPtr>(target);
            auto it = m->entries.find(internal_key);
            if (it == m->entries.end()) {
                throw err_at(key_tok, "Missing-Key Safety Error: Cannot delete missing key " + disp_key + " from map");
            }
            Value removed = std::move(it->second);
            m->entries.erase(it);
            for (size_t i = 0; i < m->key_order.size(); ++i) {
                std::string d;
                if (make_map_key(m->key_order[i], key_tok.line, key_tok.col, d) == internal_key) {
                    m->key_order.erase(m->key_order.begin() + static_cast<long>(i));
                    break;
                }
            }
            return removed;
        }
        if (tok.kind == TokKind::KEYS) {
            consume("keys");
            consume("(");
            Token map_tok = peek();
            Value target = eval_expr();
            consume(")");
            if (std::holds_alternative<MapPtr>(target)) {
                auto arr = std::make_shared<CArray>();
                arr->elements = std::get<MapPtr>(target)->key_order;
                return arr;
            }
            if (std::holds_alternative<StructPtr>(target)) {
                auto arr = std::make_shared<CArray>();
                for (const auto& f : std::get<StructPtr>(target)->field_order) {
                    arr->elements.emplace_back(f);
                }
                return arr;
            }
            throw err_at(map_tok, "Type Error: keys() expects a map or struct, got " + type_name(target));
        }

        if (tok.kind == TokKind::ID) {
            std::string name = consume();
            if (peek().val == "{" && structs.count(name)) {
                return instantiate_struct(name, tok);
            }
            if (peek().val == "(") return call_function(name, true, tok);
            if (peek().val == "++" || peek().val == "--") {
                Token op_tok = peek();
                std::string op = consume();
                mark_mutated(name, tok);
                Value cur = get_var(name, tok);
                Value nv = apply_binary(cur, 1, Token{TokKind::OP, op == "++" ? "+" : "-", op_tok.line, op_tok.col});
                set_var(name, nv, false, true, tok);
                return cur;
            }
            return get_var(name, tok);
        }
        if (tok.val == "(") {
            consume("(");
            Value res = eval_expr();
            consume(")");
            return res;
        }
        std::string got = (tok.kind == TokKind::END) ? "end of file" : ("'" + tok.val + "'");
        throw err("Syntax Error: Unexpected token " + got, false);
    }

    void parse_struct_def() {
        Token st_tok = peek();
        consume("struct");
        if (peek().kind != TokKind::ID) {
            throw err("Syntax Error: Expected struct name after 'struct'", false);
        }
        std::string name = consume();
        if (structs.count(name)) {
            throw err_at(st_tok, "Syntax Error: Duplicate struct definition '" + name + "'", false);
        }
        consume("{");
        StructDef def{name, {}};
        while (peek().val != "}" && peek().kind != TokKind::END) {
            if (peek().kind == TokKind::LET) consume("let");
            if (peek().kind != TokKind::ID) {
                throw err("Syntax Error: Expected field name in struct '" + name + "'", false);
            }
            std::string fname = consume();
            bool has_def = false;
            size_t def_pos = 0;
            if (peek().val == "=") {
                consume("=");
                has_def = true;
                def_pos = pos;
                int brace = 0, paren = 0, brack = 0;
                while (peek().kind != TokKind::END) {
                    if (brace == 0 && paren == 0 && brack == 0 && peek().val == ";") break;
                    std::string t = consume();
                    if (t == "{") brace++;
                    else if (t == "}") brace--;
                    else if (t == "(") paren++;
                    else if (t == ")") paren--;
                    else if (t == "[") brack++;
                    else if (t == "]") brack--;
                }
            }
            consume(";");
            def.fields.push_back({fname, has_def, def_pos});
        }
        consume("}");
        if (peek().val == ";") consume(";");
        structs[name] = std::move(def);
    }

    void parse_function_def() {
        Token ret_tok = peek();
        consume("fn");
        Token fn_tok = peek();
        if (fn_tok.kind != TokKind::ID) {
            throw err("Syntax Error: Expected function name, got '" + fn_tok.val + "'", false);
        }
        std::string name = consume();
        consume("(");
        std::vector<std::string> params;
        if (peek().val != ")") {
            while (true) {
                if (peek().kind == TokKind::LET) consume("let");
                if (peek().kind != TokKind::ID) throw err("Syntax Error: Expected parameter name", false);
                params.push_back(consume());
                if (peek().val == ",") consume(",");
                else break;
            }
        }
        consume(")");
        size_t body_pos = pos;
        skip_block();
        functions[name] = {params, body_pos, ret_tok.line, ret_tok.col};
    }

public:
    Interpreter(std::vector<Token> toks, std::vector<std::string> args = {})
        : tokens(std::move(toks)), cli_args(std::move(args)) {
        scopes.emplace_back();
    }

    void parse_program() {
        while (peek().kind != TokKind::END) {
            if (peek().kind == TokKind::STRUCT) {
                parse_struct_def();
                continue;
            }
            if (peek().kind == TokKind::FN) {
                parse_function_def();
                continue;
            }
            if (peek().kind == TokKind::LET) {
                exec_let_decl(true);
                consume(";");
                continue;
            }
            top_level_stmts.push_back(pos);
            skip_block_or_stmt();
        }
    }

    int run() {
        size_t saved_pos = pos;
        for (size_t stmt_pos : top_level_stmts) {
            pos = stmt_pos;
            exec_stmt();
        }
        pos = saved_pos;

        if (functions.find("main") != functions.end()) {
            Value res = call_function("main", false);
            return static_cast<int>(to_int(res));
        }
        return int64_t(0);
    }

    Value call_function(const std::string& name, bool parse_args = true, const Token& call_tok = {TokKind::ID, "main", 1, 1}) {
        auto it = functions.find(name);
        if (it == functions.end()) throw err_at(call_tok, "Reference Error: Undefined function '" + name + "'");

        if (++call_depth > MAX_CALL_DEPTH) {
            throw err_at(call_tok, "Security Sandbox Error: Maximum call stack depth (" + std::to_string(MAX_CALL_DEPTH) + ") exceeded", false);
        }

        std::vector<Value> args;
        if (parse_args) {
            consume("(");
            if (peek().val != ")") {
                while (true) {
                    args.push_back(eval_expr());
                    if (peek().val == ",") consume(",");
                    else break;
                }
            }
            consume(")");
        }

        const auto& fn = it->second;
        if (args.size() != fn.params.size()) {
            call_depth--;
            throw err_at(call_tok, "Type Error: Function '" + name + "' expects " + std::to_string(fn.params.size()) +
                                   " argument(s), got " + std::to_string(args.size()));
        }

        size_t saved_pos = pos;
        int saved_loop_depth = loop_depth;
        int saved_switch_depth = switch_depth;
        loop_depth = 0;
        switch_depth = 0;

        std::unordered_map<std::string, VarSlot> local_scope;
        for (size_t i = 0; i < fn.params.size(); ++i) {
            local_scope[fn.params[i]] = VarSlot{std::move(args[i]), true};
        }
        scopes.push_back(std::move(local_scope));
        pos = fn.body_pos;

        Value ret_val = int64_t(0);
        try {
            exec_block();
        } catch (const ReturnSignal& r) {
            ret_val = r.value;
        } catch (...) {
            scopes.pop_back();
            pos = saved_pos;
            loop_depth = saved_loop_depth;
            switch_depth = saved_switch_depth;
            call_depth--;
            throw;
        }
        scopes.pop_back();
        pos = saved_pos;
        loop_depth = saved_loop_depth;
        switch_depth = saved_switch_depth;
        call_depth--;
        return ret_val;
    }
};

int execute_cdollar(const std::string& code, const std::vector<std::string>& cli_args, const std::string& base_dir) {
    auto tokens = tokenize(code, base_dir);
    Interpreter interp(std::move(tokens), cli_args);
    interp.parse_program();
    return interp.run();
}
