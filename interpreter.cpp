#include "cdollar.hpp"
#include <iostream>
#include <unordered_set>
#include <algorithm>
#include <cctype>
#include <cmath>

struct ReturnSignal   { Value value; };
struct BreakSignal    { Token tok; };
struct ContinueSignal { Token tok; };

struct FuncDef {
    VarType ret_type;
    std::vector<std::pair<VarType, std::string>> params;
    size_t body_pos;
    int decl_line;
    int decl_col;
};

class Interpreter {
    std::vector<Token> tokens;
    size_t pos = 0;
    size_t exec_steps = 0;
    size_t call_depth = 0;
    int loop_depth = 0;
    int switch_depth = 0;
    std::unordered_map<std::string, FuncDef> functions;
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

    bool is_type_token(TokKind k) const {
        return k == TokKind::INT || k == TokKind::FLOAT ||
               k == TokKind::CHAR || k == TokKind::STRING_TYPE ||
               k == TokKind::MAP_TYPE || k == TokKind::LET;
    }

    VarType parse_type() {
        TokKind k = peek().kind;
        if (k == TokKind::INT)         { consume(); return VarType::INT; }
        if (k == TokKind::FLOAT)       { consume(); return VarType::FLOAT; }
        if (k == TokKind::CHAR)        { consume(); return VarType::CHAR; }
        if (k == TokKind::STRING_TYPE) { consume(); return VarType::STRING; }
        if (k == TokKind::MAP_TYPE)    { consume(); return VarType::MAP; }
        if (k == TokKind::LET)         { consume(); return VarType::AUTO; }
        if (k == TokKind::VOID)        { consume(); return VarType::VOID; }
        std::string got = (k == TokKind::END) ? "end of file" : ("'" + peek().val + "'");
        throw err("Syntax Error: Expected type name (int, float, char, string, map, let, void), got " + got, false);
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

    void assign_value(Value& target, Value val, const std::string& name, bool allow_type_change, const Token& tok) {
        if (!allow_type_change && target.index() != val.index()) {
            if (std::holds_alternative<std::string>(target) || std::holds_alternative<std::string>(val) ||
                std::holds_alternative<ArrayPtr>(target) || std::holds_alternative<ArrayPtr>(val) ||
                std::holds_alternative<MapPtr>(target) || std::holds_alternative<MapPtr>(val)) {
                throw err_at(tok, "Type Error: Cannot assign " + type_name(val) + " to " + type_name(target) +
                                  " '" + name + "' (use 'change " + name + " = ...' to switch types)");
            }
            VarType existing_type = std::holds_alternative<int>(target) ? VarType::INT :
                                    std::holds_alternative<double>(target) ? VarType::FLOAT : VarType::CHAR;
            target = cast_value(val, existing_type, tok.line, tok.col);
        } else {
            target = std::move(val);
        }
    }

    void set_var(const std::string& name, Value val, bool is_decl, bool is_init, bool allow_type_change, const Token& tok) {
        if (is_decl) {
            scopes.back()[name] = VarSlot{std::move(val), is_init};
            return;
        }
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
            auto found = it->find(name);
            if (found != it->end()) {
                assign_value(found->second.val, std::move(val), name, allow_type_change, tok);
                found->second.initialized = true;
                return;
            }
        }
        throw err_at(tok, "Reference Error: Undefined variable '" + name + "'");
    }

    void set_array_elem(const std::string& name, int idx, Value val, bool allow_type_change, const Token& tok) {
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
        assign_value(elems[idx], std::move(val), name + "[" + std::to_string(idx) + "]", allow_type_change, tok);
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

    ArrayPtr parse_array_literal(const Token& open_tok, VarType elem_type = VarType::AUTO) {
        consume("[");
        auto arr = std::make_shared<CArray>();
        if (peek().val != "]") {
            while (true) {
                if (arr->elements.size() >= MAX_ARRAY_LEN) {
                    throw err_at(open_tok, "Security Sandbox Error: Array literal exceeds maximum capacity");
                }
                Token elem_tok = peek();
                Value val = eval_expr();
                arr->elements.push_back(elem_type == VarType::AUTO ? std::move(val) : cast_value(val, elem_type, elem_tok.line, elem_tok.col));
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

    Value parse_initializer_value(VarType target_type, const Token& name_tok) {
        if (peek().val == "{") return parse_map_literal(peek());
        if (peek().val == "[") return parse_array_literal(peek(), target_type);
        Token val_tok = peek();
        Value raw = eval_expr();
        if (target_type == VarType::AUTO) return raw;
        return cast_value(raw, target_type, val_tok.line, val_tok.col);
        (void)name_tok;
    }

    void exec_decl(bool is_global = false) {
        VarType t = parse_type();
        if (t == VarType::VOID) throw err("Type Error: Variable cannot have type 'void'", false);
        while (true) {
            Token name_tok = peek();
            if (name_tok.kind != TokKind::ID) throw err("Syntax Error: Expected variable name, got '" + name_tok.val + "'", false);
            std::string name = consume();

            if (t == VarType::AUTO) {
                if (peek().val != "=") {
                    throw err_at(name_tok, "Syntax Error: Type-inferred 'let " + name + "' requires an initial value (e.g., let " + name + " = 0;)", false);
                }
                consume("=");
                Value val = parse_initializer_value(VarType::AUTO, name_tok);
                if (is_global) scopes[0][name] = VarSlot{std::move(val), true};
                else set_var(name, std::move(val), true, true, false, name_tok);
            } else if (t == VarType::MAP) {
                if (peek().val == "[") {
                    throw err_at(name_tok, "Syntax Error: Use 'map " + name + ";' instead of bracket size syntax for hash maps", false);
                }
                MapPtr m = std::make_shared<CMap>();
                if (peek().val == "=") {
                    consume("=");
                    if (peek().val == "{") {
                        m = parse_map_literal(peek());
                    } else {
                        Token rhs_tok = peek();
                        Value rhs = eval_expr();
                        if (!std::holds_alternative<MapPtr>(rhs)) {
                            throw err_at(rhs_tok, "Type Error: Cannot initialize map '" + name + "' with " + type_name(rhs));
                        }
                        m = std::get<MapPtr>(rhs);
                    }
                }
                if (is_global) scopes[0][name] = VarSlot{m, true};
                else set_var(name, m, true, true, false, name_tok);
            } else if (peek().val == "[") {
                consume("[");
                int size = -1;
                if (peek().val != "]") {
                    Token sz_tok = peek();
                    size = to_int(eval_expr(), sz_tok.line, sz_tok.col);
                    if (size < 0) throw err_at(sz_tok, "Undefined Behavior Blocked: Array size cannot be negative (" + std::to_string(size) + ")");
                    if (static_cast<size_t>(size) > MAX_ARRAY_LEN) {
                        throw err_at(sz_tok, "Security Sandbox Error: Array size " + std::to_string(size) + " exceeds maximum safe capacity (" + std::to_string(MAX_ARRAY_LEN) + ")");
                    }
                }
                consume("]");

                auto arr = std::make_shared<CArray>();
                if (peek().val == "=") {
                    consume("=");
                    std::string open_b = peek().val;
                    if (open_b != "{" && open_b != "[") {
                        throw err("Syntax Error: Expected '{' or '[' for array initializer", false);
                    }
                    std::string close_b = (open_b == "{") ? "}" : "]";
                    consume(open_b);
                    if (peek().val != close_b) {
                        while (true) {
                            if (arr->elements.size() >= MAX_ARRAY_LEN) {
                                throw err("Security Sandbox Error: Array initializer exceeds maximum capacity");
                            }
                            Token elem_tok = peek();
                            arr->elements.push_back(cast_value(eval_expr(), t, elem_tok.line, elem_tok.col));
                            if (peek().val == ",") consume(",");
                            else break;
                        }
                    }
                    consume(close_b);
                    if (size >= 0) {
                        if (static_cast<int>(arr->elements.size()) > size) {
                            throw err_at(name_tok, "Undefined Behavior Blocked (Buffer Overflow): Too many initializers (" +
                                                   std::to_string(arr->elements.size()) + ") for array '" + name + "[" + std::to_string(size) + "]'");
                        }
                        while (static_cast<int>(arr->elements.size()) < size) {
                            arr->elements.push_back(cast_value(0, t, name_tok.line, name_tok.col));
                        }
                    }
                } else {
                    if (size < 0) throw err_at(name_tok, "Syntax Error: Array '" + name + "' requires either a size or an initializer list", false);
                    arr->elements.assign(size, cast_value(0, t, name_tok.line, name_tok.col));
                }

                if (is_global) scopes[0][name] = VarSlot{arr, true};
                else set_var(name, arr, true, true, false, name_tok);
            } else {
                Value val = cast_value(0, t, name_tok.line, name_tok.col);
                bool has_init = false;
                if (peek().val == "=") {
                    consume("=");
                    Token val_tok = peek();
                    val = cast_value(eval_expr(), t, val_tok.line, val_tok.col);
                    has_init = true;
                }
                if (is_global) scopes[0][name] = VarSlot{std::move(val), true};
                else set_var(name, std::move(val), true, has_init, false, name_tok);
            }

            if (peek().val == ",") consume(",");
            else break;
        }
    }

    void exec_change() {
        consume("change");
        Token name_tok = peek();
        if (name_tok.kind != TokKind::ID) throw err("Syntax Error: Expected variable name after 'change'", false);
        std::string name = consume();
        mark_mutated(name, name_tok);

        if (peek().val == "[") {
            consume("[");
            Token idx_tok = peek();
            Value idx_val = eval_expr();
            consume("]");
            consume("=");
            Value new_val = parse_initializer_value(VarType::AUTO, name_tok);

            Value target_container = get_var(name, name_tok);
            if (std::holds_alternative<MapPtr>(target_container)) {
                set_map_elem(name, idx_val, std::move(new_val), name_tok, idx_tok);
            } else {
                int idx = to_int(idx_val, idx_tok.line, idx_tok.col);
                set_array_elem(name, idx, std::move(new_val), true, name_tok);
            }
        } else {
            bool found_var = false;
            for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
                if (it->find(name) != it->end()) { found_var = true; break; }
            }
            if (!found_var) throw err_at(name_tok, "Reference Error: Undefined variable '" + name + "'");

            consume("=");
            Value new_val = parse_initializer_value(VarType::AUTO, name_tok);
            set_var(name, std::move(new_val), false, true, true, name_tok);
        }
    }

    void exec_switch() {
        consume("switch");
        consume("(");
        Token expr_tok = peek();
        Value target = eval_expr();
        consume(")");

        if (std::holds_alternative<ArrayPtr>(target) || std::holds_alternative<MapPtr>(target) || std::holds_alternative<double>(target)) {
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
        Token default_tok = open_tok;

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
                if (std::holds_alternative<ArrayPtr>(case_val) || std::holds_alternative<MapPtr>(case_val) || std::holds_alternative<double>(case_val)) {
                    throw err_at(val_tok, "Type Error: case label must be int, char, or string, got " + type_name(case_val));
                }
                consume(":");
                cases.push_back({std::move(case_val), pos, case_tok});
            } else if (brace_depth == 1 && peek().kind == TokKind::DEFAULT) {
                if (default_pos != std::string::npos) {
                    throw err("Syntax Error: Multiple 'default' labels inside the same switch statement", false);
                }
                default_tok = peek();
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

    int exec_scanf() {
        consume("scanf");
        consume("(");
        Token fmt_tok = peek();
        if (fmt_tok.kind != TokKind::STR_LIT) {
            throw err("Security Error: Format string vulnerability blocked — scanf() requires a constant string literal as its first argument");
        }
        std::string fmt = consume();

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
        int items_read = 0;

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

                size_t max_len = MAX_SCANF_INPUT;
                if (std::isdigit(static_cast<unsigned char>(fmt[i]))) {
                    size_t custom_width = 0;
                    while (i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) {
                        custom_width = custom_width * 10 + (fmt[i] - '0');
                        if (custom_width > MAX_SCANF_INPUT) {
                            throw err_at(fmt_tok, "Buffer Overflow Blocked: scanf() width limit exceeds maximum safe input size (" + std::to_string(MAX_SCANF_INPUT) + ")");
                        }
                        i++;
                    }
                    if (custom_width == 0) throw err_at(fmt_tok, "Format String Error: Width specifier in scanf() cannot be 0");
                    max_len = custom_width;
                }

                if (i >= fmt.size()) throw err_at(fmt_tok, "Format String Error: Incomplete format specifier in scanf()");
                char spec = fmt[i];
                if (spec == 'n' || spec == 'p') {
                    throw err_at(fmt_tok, std::string("Security Error: Dangerous format specifier %") + spec + " is forbidden in scanf()");
                }
                if (arg_idx >= targets.size()) {
                    throw err_at(fmt_tok, "Format String Error: Too few target variables for scanf()");
                }

                const ScanTarget& target = targets[arg_idx++];
                VarSlot* slot_ptr = nullptr;
                for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
                    auto found = it->find(target.name);
                    if (found != it->end()) { slot_ptr = &found->second; break; }
                }
                if (!slot_ptr) throw err_at(target.tok, "Reference Error: Undefined variable '" + target.name + "'");

                Value current_val = slot_ptr->val;
                bool is_map_target = false;
                if (target.has_subscript) {
                    if (std::holds_alternative<ArrayPtr>(current_val)) {
                        int idx = to_int(target.subscript_val, target.subscript_tok.line, target.subscript_tok.col);
                        const auto& elems = std::get<ArrayPtr>(current_val)->elements;
                        if (idx < 0 || static_cast<size_t>(idx) >= elems.size()) {
                            throw err_at(target.tok, "Undefined Behavior Blocked (Out-of-Bounds Write): Index " + std::to_string(idx) +
                                                     " is outside array '" + target.name + "'");
                        }
                        current_val = elems[idx];
                    } else if (std::holds_alternative<MapPtr>(current_val)) {
                        is_map_target = true;
                        if (spec == 'd') current_val = 0;
                        else if (spec == 'f') current_val = 0.0;
                        else if (spec == 'c') current_val = '\0';
                        else if (spec == 's') current_val = std::string("");
                    } else {
                        throw err_at(target.tok, "Type Error: '" + target.name + "' is not an array or map");
                    }
                }

                Value parsed_val;
                if (spec == 'c') {
                    if (!std::holds_alternative<char>(current_val) && !std::holds_alternative<int>(current_val)) {
                        throw err_at(target.tok, "Type Error: %c requires a char or int variable, got " + type_name(current_val));
                    }
                    char ch;
                    if (!std::cin.get(ch)) return items_read;
                    parsed_val = std::holds_alternative<char>(current_val) ? Value(ch) : Value(static_cast<int>(ch));
                } else {
                    std::cin >> std::ws;
                    if (std::cin.peek() == EOF) return items_read;

                    std::string buf;
                    buf.reserve(std::min<size_t>(max_len, 256));
                    while (std::cin.peek() != EOF && !std::isspace(std::cin.peek())) {
                        if (buf.size() >= max_len) {
                            while (std::cin.peek() != EOF && !std::isspace(std::cin.peek())) std::cin.get();
                            return items_read;
                        }
                        char ch = static_cast<char>(std::cin.get());
                        if (ch == '\0') {
                            throw err_at(target.tok, "Security Error: Null-byte injection blocked in scanf() input");
                        }
                        buf.push_back(ch);
                    }
                    if (buf.empty()) return items_read;

                    if (spec == 'd') {
                        if (!std::holds_alternative<int>(current_val)) {
                            throw err_at(target.tok, "Type Error: %d requires an int variable, got " + type_name(current_val));
                        }
                        try {
                            size_t idx = 0;
                            int v = std::stoi(buf, &idx);
                            if (idx != buf.size()) return items_read;
                            parsed_val = v;
                        } catch (...) {
                            return items_read;
                        }
                    } else if (spec == 'f') {
                        if (!std::holds_alternative<double>(current_val)) {
                            throw err_at(target.tok, "Type Error: %f requires a float variable, got " + type_name(current_val));
                        }
                        try {
                            size_t idx = 0;
                            double d = std::stod(buf, &idx);
                            if (idx != buf.size() || !std::isfinite(d)) return items_read;
                            parsed_val = d;
                        } catch (...) {
                            return items_read;
                        }
                    } else if (spec == 's') {
                        if (!std::holds_alternative<std::string>(current_val)) {
                            throw err_at(target.tok, "Type Error: %s requires a string variable, got " + type_name(current_val));
                        }
                        parsed_val = std::move(buf);
                    } else {
                        throw err_at(fmt_tok, std::string("Format String Error: Unsupported scanf specifier %") + spec);
                    }
                }

                if (target.has_subscript) {
                    if (is_map_target) {
                        set_map_elem(target.name, target.subscript_val, std::move(parsed_val), target.tok, target.subscript_tok);
                    } else {
                        int idx = to_int(target.subscript_val, target.subscript_tok.line, target.subscript_tok.col);
                        set_array_elem(target.name, idx, std::move(parsed_val), false, target.tok);
                    }
                } else {
                    set_var(target.name, std::move(parsed_val), false, true, false, target.tok);
                }
                items_read++;
            } else {
                char c;
                if (!std::cin.get(c) || c != fmt[i]) return items_read;
            }
        }

        if (arg_idx != targets.size()) {
            throw err_at(fmt_tok, "Format String Error: Unused extra arguments passed to scanf()");
        }
        return items_read;
    }

    void exec_for() {
        consume("for");
        consume("(");

        if (peek().kind == TokKind::ID && peek(1).kind == TokKind::IN) {
            Token item_tok = peek();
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
            (void)item_tok;
            return;
        }

        scopes.emplace_back();
        loop_depth++;
        try {
            mutated_this_stmt.clear();
            if (is_type_token(peek().kind)) exec_decl();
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
        if (is_type_token(k)) {
            exec_decl(false);
            consume(";");
        } else if (k == TokKind::CHANGE) {
            exec_change();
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
            Value val = (peek().val == ";") ? Value(0) : eval_expr();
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
            if (op == "==") return int(ls == rs);
            if (op == "!=") return int(ls != rs);
            if (op == "<")  return int(ls < rs);
            if (op == ">")  return int(ls > rs);
            if (op == "<=") return int(ls <= rs);
            if (op == ">=") return int(ls >= rs);
        }

        if (op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>") {
            if (!std::holds_alternative<int>(l) || !std::holds_alternative<int>(r)) {
                throw err_at(op_tok, "Type Error: Bitwise operator '" + op + "' requires integer operands, got " +
                                     type_name(l) + " and " + type_name(r));
            }
            int li = std::get<int>(l), ri = std::get<int>(r);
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
            else if (op == "==") return int(ld == rd);
            else if (op == "!=") return int(ld != rd);
            else if (op == "<")  return int(ld < rd);
            else if (op == ">")  return int(ld > rd);
            else if (op == "<=") return int(ld <= rd);
            else if (op == ">=") return int(ld >= rd);
            else throw err_at(op_tok, "Type Error: Invalid operator '" + op + "' for float");

            if (!std::isfinite(res)) {
                throw err_at(op_tok, "Undefined Behavior Blocked: Floating-point overflow or NaN produced");
            }
            return res;
        } else {
            int li = to_int(l, line, col), ri = to_int(r, line, col);
            if (op == "+")  return safe_add(li, ri, line, col);
            if (op == "-")  return safe_sub(li, ri, line, col);
            if (op == "*")  return safe_mul(li, ri, line, col);
            if (op == "/")  return safe_div(li, ri, line, col);
            if (op == "%")  return safe_mod(li, ri, line, col);
            if (op == "==") return int(li == ri);
            if (op == "!=") return int(li != ri);
            if (op == "<")  return int(li < ri);
            if (op == ">")  return int(li > ri);
            if (op == "<=") return int(li <= ri);
            if (op == ">=") return int(li >= ri);
        }
        throw err_at(op_tok, "Type Error: Invalid operator '" + op + "' for types " + type_name(l) + " and " + type_name(r));
    }

    Value eval_expr() {
        if (peek().kind == TokKind::ID) {
            std::string op = peek(1).val;
            if (op == "=" || op == "+=" || op == "-=" || op == "*=" || op == "/=") {
                Token name_tok = peek();
                std::string name = consume();
                Token op_tok = peek();
                consume();
                mark_mutated(name, name_tok);
                Value rhs = (op == "=") ? parse_initializer_value(VarType::AUTO, name_tok) : eval_expr();
                Value res = (op == "=") ? rhs : apply_binary(get_var(name, name_tok), rhs, Token{TokKind::OP, op.substr(0, 1), op_tok.line, op_tok.col});
                set_var(name, res, false, true, false, name_tok);
                return get_var(name, name_tok);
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
                if (sub_op == "=" || sub_op == "+=" || sub_op == "-=" || sub_op == "*=" || sub_op == "/=") {
                    Token op_tok = peek();
                    consume();
                    Value rhs = (sub_op == "=") ? parse_initializer_value(VarType::AUTO, name_tok) : eval_expr();
                    Value container = get_var(name, name_tok);

                    if (std::holds_alternative<ArrayPtr>(container)) {
                        int idx = to_int(key_val, key_tok.line, key_tok.col);
                        const auto& elems = std::get<ArrayPtr>(container)->elements;
                        if (idx < 0 || static_cast<size_t>(idx) >= elems.size()) {
                            throw err_at(key_tok, "Undefined Behavior Blocked (Out-of-Bounds Write): Index " + std::to_string(idx) +
                                                  " is outside array '" + name + "' (valid indices: 0.." +
                                                  (elems.empty() ? "none - array is empty" : std::to_string(elems.size() - 1)) + ")");
                        }
                        Value res = (sub_op == "=") ? rhs : apply_binary(elems[idx], rhs, Token{TokKind::OP, sub_op.substr(0, 1), op_tok.line, op_tok.col});
                        set_array_elem(name, idx, res, false, name_tok);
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
                left = 1;
                Value right = eval_and();
                (void)right;
            } else {
                Value right = eval_and();
                left = to_bool(right) ? 1 : 0;
            }
        }
        return left;
    }

    Value eval_and() {
        Value left = eval_bit_or();
        while (peek().val == "&&" || peek().kind == TokKind::AND) {
            consume();
            Value right = eval_bit_or();
            left = (to_bool(left) && to_bool(right)) ? 1 : 0;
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
                    left = (m->entries.find(internal_key) != m->entries.end()) ? 1 : 0;
                } else if (std::holds_alternative<ArrayPtr>(container)) {
                    const auto& elems = std::get<ArrayPtr>(container)->elements;
                    int found = 0;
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
                    left = (haystack.find(needle) != std::string::npos) ? 1 : 0;
                } else {
                    throw err_at(col_tok, "Type Error: 'in' requires a map, array, or string, got " + type_name(container));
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
        if (peek().val == "(" && is_type_token(peek(1).kind) && peek(2).val == ")") {
            Token cast_tok = peek();
            consume("(");
            VarType target = parse_type();
            consume(")");
            return cast_value(eval_unary(), target, cast_tok.line, cast_tok.col);
        }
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
                set_var(name, nv, false, true, false, name_tok);
                return get_var(name, name_tok);
            }
            Value operand = eval_unary();
            if (op == "!" || op_tok.kind == TokKind::NOT) return to_bool(operand) ? 0 : 1;
            if (op == "~") {
                if (!std::holds_alternative<int>(operand)) throw err_at(op_tok, "Type Error: Bitwise '~' requires an integer");
                return ~std::get<int>(operand);
            }
            if (std::holds_alternative<double>(operand)) return -std::get<double>(operand);
            return safe_sub(0, to_int(operand, op_tok.line, op_tok.col), op_tok.line, op_tok.col);
        }
        return eval_primary();
    }

    Value eval_primary() {
        Token tok = peek();
        if (tok.kind == TokKind::INT_LIT) {
            try { return std::stoi(consume()); }
            catch (...) { throw err_at(tok, "Undefined Behavior Blocked: Integer literal '" + tok.val + "' overflows 32-bit int range"); }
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
        if (tok.kind == TokKind::TRUE_LIT) { consume(); return 1; }
        if (tok.kind == TokKind::FALSE_LIT) { consume(); return 0; }
        if (tok.val == "[") return parse_array_literal(tok);
        if (tok.val == "{") return parse_map_literal(tok);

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
            return static_cast<int>(elems.size());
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
            if (std::holds_alternative<ArrayPtr>(target)) return static_cast<int>(std::get<ArrayPtr>(target)->elements.size());
            if (std::holds_alternative<MapPtr>(target))   return static_cast<int>(std::get<MapPtr>(target)->entries.size());
            if (std::holds_alternative<std::string>(target)) return static_cast<int>(std::get<std::string>(target).size());
            throw err_at(arg_tok, "Type Error: len() expects an array, map, or string, got " + type_name(target));
        }
        if (tok.kind == TokKind::HAS) {
            consume("has");
            consume("(");
            Token map_tok = peek();
            Value target = eval_expr();
            if (!std::holds_alternative<MapPtr>(target)) {
                throw err_at(map_tok, "Type Error: has() expects a map as first argument, got " + type_name(target));
            }
            consume(",");
            Token key_tok = peek();
            Value key = eval_expr();
            consume(")");

            std::string disp_key;
            std::string internal_key = make_map_key(key, key_tok.line, key_tok.col, disp_key);
            const auto& m = std::get<MapPtr>(target);
            return (m->entries.find(internal_key) != m->entries.end()) ? 1 : 0;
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
            if (!std::holds_alternative<MapPtr>(target)) {
                throw err_at(map_tok, "Type Error: keys() expects a map, got " + type_name(target));
            }
            auto arr = std::make_shared<CArray>();
            arr->elements = std::get<MapPtr>(target)->key_order;
            return arr;
        }

        if (tok.kind == TokKind::ID) {
            std::string name = consume();
            if (peek().val == "(") return call_function(name, true, tok);
            if (peek().val == "[") {
                consume("[");
                Token key_tok = peek();
                Value key_val = eval_expr();
                consume("]");
                Value v = get_var(name, tok);

                if (std::holds_alternative<ArrayPtr>(v)) {
                    int idx = to_int(key_val, key_tok.line, key_tok.col);
                    const auto& elems = std::get<ArrayPtr>(v)->elements;
                    if (idx < 0 || static_cast<size_t>(idx) >= elems.size()) {
                        throw err_at(key_tok, "Undefined Behavior Blocked (Out-of-Bounds Read): Index " + std::to_string(idx) +
                                              " is outside array '" + name + "' (valid indices: 0.." +
                                              (elems.empty() ? "none - array is empty" : std::to_string(elems.size() - 1)) + ")");
                    }
                    return elems[idx];
                }
                if (std::holds_alternative<MapPtr>(v)) {
                    std::string disp_key;
                    std::string internal_key = make_map_key(key_val, key_tok.line, key_tok.col, disp_key);
                    const auto& m = std::get<MapPtr>(v);
                    auto it = m->entries.find(internal_key);
                    if (it == m->entries.end()) {
                        throw err_at(key_tok, "Missing-Key Safety Error: Key " + disp_key + " does not exist in map '" + name + "'");
                    }
                    return it->second;
                }
                if (std::holds_alternative<std::string>(v)) {
                    int idx = to_int(key_val, key_tok.line, key_tok.col);
                    const auto& s = std::get<std::string>(v);
                    if (idx < 0 || static_cast<size_t>(idx) >= s.size()) {
                        throw err_at(key_tok, "Undefined Behavior Blocked (Out-of-Bounds Read): Index " + std::to_string(idx) +
                                              " is outside string '" + name + "' (valid indices: 0.." +
                                              (s.empty() ? "none - string is empty" : std::to_string(s.size() - 1)) + ")");
                    }
                    return s[idx];
                }
                throw err_at(tok, "Type Error: Cannot index into type " + type_name(v));
            }
            if (peek().val == "++" || peek().val == "--") {
                Token op_tok = peek();
                std::string op = consume();
                mark_mutated(name, tok);
                Value cur = get_var(name, tok);
                Value nv = apply_binary(cur, 1, Token{TokKind::OP, op == "++" ? "+" : "-", op_tok.line, op_tok.col});
                set_var(name, nv, false, true, false, tok);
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

    void parse_function_def() {
        Token ret_tok = peek();
        VarType t = VarType::AUTO;
        if (peek().kind == TokKind::FN) {
            consume("fn");
        } else {
            t = parse_type();
        }

        Token fn_tok = peek();
        if (fn_tok.kind != TokKind::ID) {
            throw err("Syntax Error: Expected function name, got '" + fn_tok.val + "'", false);
        }
        std::string name = consume();
        consume("(");
        std::vector<std::pair<VarType, std::string>> params;
        if (peek().val != ")") {
            if (peek().kind == TokKind::VOID && peek(1).val == ")") {
                consume("void");
            } else {
                while (true) {
                    VarType pt = VarType::AUTO;
                    if (is_type_token(peek().kind)) {
                        pt = parse_type();
                        if (pt == VarType::VOID) throw err("Type Error: Parameter cannot have type 'void'", false);
                    }
                    if (peek().kind != TokKind::ID) throw err("Syntax Error: Expected parameter name", false);
                    std::string pname = consume();
                    if (peek().val == "[") { consume("["); consume("]"); }
                    params.push_back({pt, pname});
                    if (peek().val == ",") consume(",");
                    else break;
                }
            }
        }
        consume(")");
        if (peek().val == "->") {
            consume("->");
            t = parse_type();
        }
        size_t body_pos = pos;
        skip_block();
        functions[name] = {t, params, body_pos, ret_tok.line, ret_tok.col};
    }

public:
    Interpreter(std::vector<Token> toks) : tokens(std::move(toks)) {
        scopes.emplace_back();
    }

    void parse_program() {
        while (peek().kind != TokKind::END) {
            if (peek().kind == TokKind::FN) {
                parse_function_def();
                continue;
            }
            if ((is_type_token(peek().kind) || peek().kind == TokKind::VOID) &&
                peek(1).kind == TokKind::ID && peek(2).val == "(") {
                parse_function_def();
                continue;
            }
            if (is_type_token(peek().kind)) {
                exec_decl(true);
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
            return to_int(res);
        }
        return 0;
    }

    Value call_function(const std::string& name, bool parse_args = true, const Token& call_tok = {TokKind::ID, "main", 1, 1}) {
        auto it = functions.find(name);
        if (it == functions.end()) throw err_at(call_tok, "Reference Error: Undefined function '" + name + "'");

        if (++call_depth > MAX_CALL_DEPTH) {
            throw err_at(call_tok, "Security Sandbox Error: Maximum call stack depth (" + std::to_string(MAX_CALL_DEPTH) + ") exceeded", false);
        }

        std::vector<std::pair<Value, Token>> args;
        if (parse_args) {
            consume("(");
            if (peek().val != ")") {
                while (true) {
                    Token arg_tok = peek();
                    args.push_back({eval_expr(), arg_tok});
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
            if (fn.params[i].first == VarType::AUTO ||
                std::holds_alternative<ArrayPtr>(args[i].first) ||
                std::holds_alternative<MapPtr>(args[i].first)) {
                local_scope[fn.params[i].second] = VarSlot{args[i].first, true};
            } else {
                local_scope[fn.params[i].second] = VarSlot{
                    cast_value(args[i].first, fn.params[i].first, args[i].second.line, args[i].second.col),
                    true
                };
            }
        }
        scopes.push_back(std::move(local_scope));
        pos = fn.body_pos;

        Value ret_val = 0;
        bool returned_explicitly = false;
        try {
            exec_block();
        } catch (const ReturnSignal& r) {
            returned_explicitly = true;
            if (fn.ret_type == VarType::VOID) ret_val = Value(0);
            else if (fn.ret_type == VarType::AUTO) ret_val = r.value;
            else ret_val = cast_value(r.value, fn.ret_type, fn.decl_line, fn.decl_col);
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

        if (!returned_explicitly && fn.ret_type != VarType::VOID && fn.ret_type != VarType::AUTO && name != "main") {
            throw CError(fn.decl_line, fn.decl_col,
                         "Undefined Behavior Blocked: Non-void function '" + name + "' reached closing '}' without a 'return' statement");
        }
        return ret_val;
    }
};

int execute_cdollar(const std::string& code) {
    auto tokens = tokenize(code);
    Interpreter interp(std::move(tokens));
    interp.parse_program();
    return interp.run();
}