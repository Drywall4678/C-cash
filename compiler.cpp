#include "c-cash.hpp"
#include <fstream>
#include <sstream>
#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace {

class CppCodegen {
    const std::vector<Token>& tokens;
    size_t pos = 0;
    std::ostringstream top_funcs;
    std::ostringstream main_body;
    int indent_level = 2;
    int switch_counter = 0;

    const Token& cur() const { return pos < tokens.size() ? tokens[pos] : tokens.back(); }
    const Token& peek(size_t offset = 1) const {
        return (pos + offset) < tokens.size() ? tokens[pos + offset] : tokens.back();
    }
    bool check(TokKind k) const { return cur().kind == k; }
    bool check_op(const std::string& v) const { return cur().kind == TokKind::OP && cur().val == v; }
    bool check_punct(const std::string& v) const { return cur().kind == TokKind::PUNCT && cur().val == v; }

    bool match(TokKind k) { if (check(k)) { ++pos; return true; } return false; }
    bool match_op(const std::string& v) { if (check_op(v)) { ++pos; return true; } return false; }
    bool match_punct(const std::string& v) { if (check_punct(v)) { ++pos; return true; } return false; }

    Token consume(TokKind k, const std::string& msg) {
        if (!check(k)) throw CError(cur().line, cur().col, msg, false);
        return tokens[pos++];
    }
    Token consume_punct(const std::string& v, const std::string& msg) {
        if (!check_punct(v)) throw CError(cur().line, cur().col, msg, false);
        return tokens[pos++];
    }
    Token consume_op(const std::string& v, const std::string& msg) {
        if (!check_op(v)) throw CError(cur().line, cur().col, msg, false);
        return tokens[pos++];
    }

    std::string ind() const { return std::string(indent_level * 4, ' '); }
    static std::string safe_ident(const std::string& name) { return "v_" + name; }
    static std::string safe_fn(const std::string& name) { return "fn_" + name; }

    static std::string escape_cpp_str(const std::string& s) {
        std::string out = "\"";
        for (char c : s) {
            switch (c) {
                case '\\': out += "\\\\"; break;
                case '"':  out += "\\\""; break;
                case '\n': out += "\\n"; break;
                case '\t': out += "\\t"; break;
                case '\r': out += "\\r"; break;
                default:   out += c; break;
            }
        }
        return out + "\"";
    }

    bool is_type_decl(TokKind k) const {
        return k == TokKind::LET || k == TokKind::INT || k == TokKind::FLOAT ||
               k == TokKind::CHAR || k == TokKind::STRING_TYPE ||
               k == TokKind::MAP_TYPE || k == TokKind::VOID;
    }

public:
    explicit CppCodegen(const std::vector<Token>& toks) : tokens(toks) {}

    std::string generate() {
        while (!check(TokKind::END)) {
            if (check(TokKind::FN)) compile_function();
            else compile_stmt(main_body);
        }

        std::ostringstream full;
        full << "#include \"runtime.hpp\"\n\n"
             << "using namespace ccash;\n\n"
             << top_funcs.str() << "\n"
             << "int main() {\n"
             << "    try {\n"
             << main_body.str()
             << "    } catch (const RuntimeError& e) {\n"
             << "        std::cerr << \"C$ Runtime Error: \" << e.what() << '\\n';\n"
             << "        return 1;\n"
             << "    }\n"
             << "    return 0;\n"
             << "}\n";
        return full.str();
    }

private:
    void compile_function() {
        int ln = cur().line;
        consume(TokKind::FN, "Expected 'fn'");
        std::string name = consume(TokKind::ID, "Expected function name").val;
        consume_punct("(", "Expected '(' after function name");

        std::vector<std::string> params;
        if (!check_punct(")")) {
            do {
                if (is_type_decl(cur().kind)) ++pos;
                params.push_back(consume(TokKind::ID, "Expected parameter name").val);
            } while (match_punct(","));
        }
        consume_punct(")", "Expected ')' after parameters");

        top_funcs << "Value " << safe_fn(name) << "(";
        for (size_t i = 0; i < params.size(); ++i) {
            if (i > 0) top_funcs << ", ";
            top_funcs << "Value " << safe_ident(params[i]);
        }
        top_funcs << ") {\n"
                  << "    tick(" << ln << ");\n";

        int saved_indent = indent_level;
        indent_level = 1;
        compile_block(top_funcs, false);
        top_funcs << "    return Value{};\n}\n\n";
        indent_level = saved_indent;
    }

    void compile_block(std::ostringstream& out, bool emit_braces = true) {
        consume_punct("{", "Expected '{'");
        if (emit_braces) out << "{\n";
        ++indent_level;
        while (!check_punct("}") && !check(TokKind::END)) compile_stmt(out);
        --indent_level;
        consume_punct("}", "Expected '}'");
        if (emit_braces) out << ind() << "}\n";
    }

    void compile_stmt(std::ostringstream& out) {
        int ln = cur().line;
        if (match_punct(";")) return;

        // Variable declaration (only if not a cast like `int(x)`)
        if (is_type_decl(cur().kind) && !(peek().kind == TokKind::PUNCT && peek().val == "(")) {
            ++pos;
            std::string name = consume(TokKind::ID, "Expected variable name").val;
            if (match_op("=")) {
                std::string rhs = compile_expr();
                consume_punct(";", "Expected ';'");
                out << ind() << "Value " << safe_ident(name) << " = " << rhs << ";\n";
            } else {
                consume_punct(";", "Expected ';'");
                out << ind() << "Value " << safe_ident(name) << ";\n";
            }
            return;
        }

        if (match(TokKind::CHANGE)) {
            std::string name = consume(TokKind::ID, "Expected variable name after 'change'").val;
            consume_op("=", "Expected '='");
            std::string rhs = compile_expr();
            consume_punct(";", "Expected ';'");
            out << ind() << safe_ident(name) << " = " << rhs << ";\n";
            return;
        }

        if (match(TokKind::IF)) {
            consume_punct("(", "Expected '(' after 'if'");
            std::string cond = compile_expr();
            consume_punct(")", "Expected ')'");
            out << ind() << "if ((" << cond << ").as_bool(" << ln << ")) ";
            if (check_punct("{")) compile_block(out, true);
            else { out << "{\n"; ++indent_level; compile_stmt(out); --indent_level; out << ind() << "}\n"; }

            if (match(TokKind::ELSE)) {
                out << ind() << "else ";
                if (check_punct("{")) compile_block(out, true);
                else { out << "{\n"; ++indent_level; compile_stmt(out); --indent_level; out << ind() << "}\n"; }
            }
            return;
        }

        if (match(TokKind::WHILE)) {
            consume_punct("(", "Expected '(' after 'while'");
            std::string cond = compile_expr();
            consume_punct(")", "Expected ')'");
            out << ind() << "while ((" << cond << ").as_bool(" << ln << ")) {\n"
                << ind() << "    tick(" << ln << ");\n";
            if (check_punct("{")) {
                consume_punct("{", "");
                ++indent_level;
                while (!check_punct("}") && !check(TokKind::END)) compile_stmt(out);
                --indent_level;
                consume_punct("}", "Expected '}'");
            } else {
                ++indent_level; compile_stmt(out); --indent_level;
            }
            out << ind() << "}\n";
            return;
        }

        if (match(TokKind::FOR)) {
            consume_punct("(", "Expected '(' after 'for'");
            if (check(TokKind::ID) && peek().kind == TokKind::IN) {
                std::string var = consume(TokKind::ID, "").val;
                consume(TokKind::IN, "Expected 'in'");
                std::string iterable = compile_expr();
                consume_punct(")", "Expected ')'");
                out << ind() << "for (Value " << safe_ident(var) << " : iterate(" << ln << ", " << iterable << ")) {\n"
                    << ind() << "    tick(" << ln << ");\n";
                if (check_punct("{")) {
                    consume_punct("{", "");
                    ++indent_level;
                    while (!check_punct("}") && !check(TokKind::END)) compile_stmt(out);
                    --indent_level;
                    consume_punct("}", "Expected '}'");
                }
                out << ind() << "}\n";
            } else {
                out << ind() << "{\n";
                ++indent_level;
                if (!match_punct(";")) compile_stmt(out);
                std::string cond = !check_punct(";") ? compile_expr() : "Value(1)";
                consume_punct(";", "Expected ';'");
                std::string step = !check_punct(")") ? compile_expr() : "";
                consume_punct(")", "Expected ')'");
                out << ind() << "while ((" << cond << ").as_bool(" << ln << ")) {\n"
                    << ind() << "    tick(" << ln << ");\n";
                if (check_punct("{")) {
                    consume_punct("{", "");
                    ++indent_level;
                    while (!check_punct("}") && !check(TokKind::END)) compile_stmt(out);
                    --indent_level;
                    consume_punct("}", "Expected '}'");
                }
                if (!step.empty()) out << ind() << "    " << step << ";\n";
                out << ind() << "}\n";
                --indent_level;
                out << ind() << "}\n";
            }
            return;
        }

        // switch (expr) { case v1: ... default: ... }
        if (match(TokKind::SWITCH)) {
            int sw_id = ++switch_counter;
            consume_punct("(", "Expected '(' after 'switch'");
            std::string target = compile_expr();
            consume_punct(")", "Expected ')'");
            consume_punct("{", "Expected '{' after switch(...)");

            out << ind() << "{\n";
            ++indent_level;
            out << ind() << "Value ccash_sw_" << sw_id << " = " << target << ";\n"
                << ind() << "bool ccash_matched_" << sw_id << " = false;\n"
                << ind() << "do {\n";
            ++indent_level;

            while (!check_punct("}") && !check(TokKind::END)) {
                int cln = cur().line;
                if (match(TokKind::CASE)) {
                    std::string val = compile_expr();
                    consume_punct(":", "Expected ':' after case value");
                    out << ind() << "if (ccash_matched_" << sw_id << " || eq(" << cln << ", ccash_sw_" << sw_id << ", " << val << ").as_bool(" << cln << ")) {\n";
                    ++indent_level;
                    out << ind() << "ccash_matched_" << sw_id << " = true;\n";
                    while (!check(TokKind::CASE) && !check(TokKind::DEFAULT) && !check_punct("}") && !check(TokKind::END)) {
                        compile_stmt(out);
                    }
                    --indent_level;
                    out << ind() << "}\n";
                } else if (match(TokKind::DEFAULT)) {
                    consume_punct(":", "Expected ':' after default");
                    out << ind() << "{\n";
                    ++indent_level;
                    while (!check(TokKind::CASE) && !check(TokKind::DEFAULT) && !check_punct("}") && !check(TokKind::END)) {
                        compile_stmt(out);
                    }
                    --indent_level;
                    out << ind() << "}\n";
                } else {
                    throw CError(cur().line, cur().col, "Expected 'case' or 'default' inside switch", false);
                }
            }
            consume_punct("}", "Expected '}' closing switch");
            --indent_level;
            out << ind() << "} while (false);\n";
            --indent_level;
            out << ind() << "}\n";
            return;
        }

        if (match(TokKind::TRY)) {
            out << ind() << "try ";
            compile_block(out, true);
            consume(TokKind::CATCH, "Expected 'catch'");
            consume_punct("(", "Expected '('");
            std::string err_var = consume(TokKind::ID, "Expected error variable").val;
            consume_punct(")", "Expected ')'");
            out << ind() << "catch (const RuntimeError& ccash_err_" << ln << ") {\n"
                << ind() << "    Value " << safe_ident(err_var) << "(std::string(ccash_err_" << ln << ".what()));\n";
            consume_punct("{", "Expected '{'");
            ++indent_level;
            while (!check_punct("}") && !check(TokKind::END)) compile_stmt(out);
            --indent_level;
            consume_punct("}", "Expected '}'");
            out << ind() << "}\n";
            return;
        }

        if (match(TokKind::RETURN)) {
            if (match_punct(";")) out << ind() << "return Value{};\n";
            else {
                std::string val = compile_expr();
                consume_punct(";", "Expected ';'");
                out << ind() << "return " << val << ";\n";
            }
            return;
        }
        if (match(TokKind::BREAK)) { consume_punct(";", "Expected ';'"); out << ind() << "break;\n"; return; }
        if (match(TokKind::CONTINUE)) { consume_punct(";", "Expected ';'"); out << ind() << "continue;\n"; return; }

        std::string expr = compile_expr();
        consume_punct(";", "Expected ';'");
        out << ind() << expr << ";\n";
    }

    std::string compile_expr() { return compile_assign(); }

    std::string compile_assign() {
        int ln = cur().line, col = cur().col;
        if (check(TokKind::ID) && peek().kind == TokKind::OP) {
            const std::string& op = peek().val;
            if (op == "=" || op == "+=" || op == "-=" || op == "*=" || op == "/=" || op == "%=") {
                std::string name = consume(TokKind::ID, "").val;
                ++pos;
                std::string rhs = compile_assign();
                std::string id = safe_ident(name);
                if (op == "=")  return "(" + id + " = " + rhs + ")";
                std::string fn = (op == "+=") ? "add" : (op == "-=") ? "sub" :
                                 (op == "*=") ? "mul" : (op == "/=") ? "div" : "mod";
                return "(" + id + " = " + fn + "(" + std::to_string(ln) + ", " + id + ", " + rhs + "))";
            }
        }
        std::string lhs = compile_or();
        if (match_op("=")) {
            std::string rhs = compile_assign();
            const std::string prefix = "index_get(";
            if (lhs.rfind(prefix, 0) == 0 && lhs.back() == ')') {
                std::string inner = lhs.substr(prefix.size(), lhs.size() - prefix.size() - 1);
                return "index_set(" + inner + ", " + rhs + ")";
            }
            throw CError(ln, col, "Invalid assignment target", false);
        }
        return lhs;
    }

    std::string compile_or() {
        int ln = cur().line;
        std::string lhs = compile_and();
        while (check(TokKind::OR) || check_op("||")) {
            ++pos;
            std::string rhs = compile_and();
            lhs = "Value((" + lhs + ").as_bool(" + std::to_string(ln) + ") || (" + rhs + ").as_bool(" + std::to_string(ln) + "))";
        }
        return lhs;
    }

    std::string compile_and() {
        int ln = cur().line;
        std::string lhs = compile_bit_or();
        while (check(TokKind::AND) || check_op("&&")) {
            ++pos;
            std::string rhs = compile_bit_or();
            lhs = "Value((" + lhs + ").as_bool(" + std::to_string(ln) + ") && (" + rhs + ").as_bool(" + std::to_string(ln) + "))";
        }
        return lhs;
    }

    std::string compile_bit_or() {
        int ln = cur().line;
        std::string lhs = compile_bit_xor();
        while (match_op("|")) {
            lhs = "bit_or(" + std::to_string(ln) + ", " + lhs + ", " + compile_bit_xor() + ")";
        }
        return lhs;
    }

    std::string compile_bit_xor() {
        int ln = cur().line;
        std::string lhs = compile_bit_and();
        while (match_op("^")) {
            lhs = "bit_xor(" + std::to_string(ln) + ", " + lhs + ", " + compile_bit_and() + ")";
        }
        return lhs;
    }

    std::string compile_bit_and() {
        int ln = cur().line;
        std::string lhs = compile_eq();
        while (match_op("&")) {
            lhs = "bit_and(" + std::to_string(ln) + ", " + lhs + ", " + compile_eq() + ")";
        }
        return lhs;
    }

    std::string compile_eq() {
        int ln = cur().line;
        std::string lhs = compile_rel();
        while (check_op("==") || check_op("!=")) {
            std::string op = tokens[pos++].val;
            std::string rhs = compile_rel();
            std::string fn = (op == "==") ? "eq" : "neq";
            lhs = fn + "(" + std::to_string(ln) + ", " + lhs + ", " + rhs + ")";
        }
        return lhs;
    }

    std::string compile_rel() {
        int ln = cur().line;
        std::string lhs = compile_shift();
        while (check_op("<") || check_op("<=") || check_op(">") || check_op(">=") || check(TokKind::IN)) {
            Token op = tokens[pos++];
            std::string rhs = compile_shift();
            if (op.kind == TokKind::IN) {
                lhs = "has(" + std::to_string(ln) + ", " + rhs + ", " + lhs + ")";
            } else {
                std::string fn = (op.val == "<") ? "lt" : (op.val == "<=") ? "le" : (op.val == ">") ? "gt" : "ge";
                lhs = fn + "(" + std::to_string(ln) + ", " + lhs + ", " + rhs + ")";
            }
        }
        return lhs;
    }

    std::string compile_shift() {
        int ln = cur().line;
        std::string lhs = compile_add();
        while (check_op("<<") || check_op(">>")) {
            std::string op = tokens[pos++].val;
            std::string rhs = compile_add();
            lhs = std::string(op == "<<" ? "shl" : "shr") + "(" + std::to_string(ln) + ", " + lhs + ", " + rhs + ")";
        }
        return lhs;
    }

    std::string compile_add() {
        int ln = cur().line;
        std::string lhs = compile_mul();
        while (check_op("+") || check_op("-")) {
            std::string op = tokens[pos++].val;
            std::string rhs = compile_mul();
            lhs = std::string(op == "+" ? "add" : "sub") + "(" + std::to_string(ln) + ", " + lhs + ", " + rhs + ")";
        }
        return lhs;
    }

    std::string compile_mul() {
        int ln = cur().line;
        std::string lhs = compile_unary();
        while (check_op("*") || check_op("/") || check_op("%")) {
            std::string op = tokens[pos++].val;
            std::string rhs = compile_unary();
            std::string fn = (op == "*") ? "mul" : (op == "/") ? "div" : "mod";
            lhs = fn + "(" + std::to_string(ln) + ", " + lhs + ", " + rhs + ")";
        }
        return lhs;
    }

    std::string compile_unary() {
        int ln = cur().line;
        if (match_op("-")) return "sub(" + std::to_string(ln) + ", Value(0), " + compile_unary() + ")";
        if (match_op("~")) return "bit_not(" + std::to_string(ln) + ", " + compile_unary() + ")";
        if (check(TokKind::NOT) || check_op("!")) {
            ++pos;
            return "Value(!(" + compile_unary() + ").as_bool(" + std::to_string(ln) + "))";
        }
        return compile_postfix();
    }

    std::string compile_postfix() {
        int ln = cur().line;
        std::string expr = compile_primary();
        while (true) {
            if (match_punct("[")) {
                std::string idx = compile_expr();
                consume_punct("]", "Expected ']'");
                expr = "index_get(" + std::to_string(ln) + ", " + expr + ", " + idx + ")";
            } else if (match_op("++")) {
                expr = "(" + expr + " = add(" + std::to_string(ln) + ", " + expr + ", Value(1)))";
            } else if (match_op("--")) {
                expr = "(" + expr + " = sub(" + std::to_string(ln) + ", " + expr + ", Value(1)))";
            } else {
                break;
            }
        }
        return expr;
    }

    std::vector<std::string> parse_arg_list() {
        consume_punct("(", "Expected '('");
        std::vector<std::string> args;
        if (!check_punct(")")) {
            do { args.push_back(compile_expr()); } while (match_punct(","));
        }
        consume_punct(")", "Expected ')'");
        return args;
    }

    std::string compile_primary() {
        int ln = cur().line, col = cur().col;

        if (check(TokKind::INT_LIT))   return "Value(int64_t(" + tokens[pos++].val + "LL))";
        if (check(TokKind::FLOAT_LIT)) return "Value(double(" + tokens[pos++].val + "))";
        if (check(TokKind::CHAR_LIT)) {
            char c = tokens[pos++].val.empty() ? '\0' : tokens[pos - 1].val[0];
            return "Value(char(" + std::to_string(static_cast<int>(c)) + "))";
        }
        if (check(TokKind::STR_LIT))   return "Value(std::string(" + escape_cpp_str(tokens[pos++].val) + "))";
        if (match(TokKind::TRUE_LIT))  return "Value(1)";
        if (match(TokKind::FALSE_LIT)) return "Value(0)";

        // Explicit type casts: int(x), float(x), char(x), string(x)
        if ((check(TokKind::INT) || check(TokKind::FLOAT) ||
             check(TokKind::CHAR) || check(TokKind::STRING_TYPE)) &&
            peek().kind == TokKind::PUNCT && peek().val == "(") {
            TokKind ck = tokens[pos++].kind;
            auto args = parse_arg_list();
            if (args.size() != 1) throw CError(ln, col, "Type cast expects exactly 1 argument", false);
            std::string fn = (ck == TokKind::INT) ? "cast_int" :
                             (ck == TokKind::FLOAT) ? "cast_float" :
                             (ck == TokKind::CHAR) ? "cast_char" : "cast_string";
            return fn + "(" + std::to_string(ln) + ", " + args[0] + ")";
        }

        // Built-in keyword functions
        if (check(TokKind::PRINT) || check(TokKind::PRINTLN) ||
            check(TokKind::PUSH)  || check(TokKind::POP) ||
            check(TokKind::LEN)   || check(TokKind::HAS) ||
            check(TokKind::DEL)   || check(TokKind::KEYS)) {
            TokKind fn_k = tokens[pos++].kind;
            std::string fn_name = (fn_k == TokKind::PRINT)   ? "print" :
                                  (fn_k == TokKind::PRINTLN) ? "println" :
                                  (fn_k == TokKind::PUSH)    ? "push" :
                                  (fn_k == TokKind::POP)     ? "pop" :
                                  (fn_k == TokKind::LEN)     ? "len" :
                                  (fn_k == TokKind::HAS)     ? "has" :
                                  (fn_k == TokKind::DEL)     ? "del" : "keys";
            auto args = parse_arg_list();
            std::string call = fn_name + "(" + std::to_string(ln);
            for (const auto& a : args) call += ", " + a;
            return call + ")";
        }

        // printf(fmt, ...)
        if (match(TokKind::PRINTF)) {
            auto args = parse_arg_list();
            if (args.empty()) throw CError(ln, col, "printf() requires a format string", false);
            std::string rest;
            for (size_t i = 1; i < args.size(); ++i) {
                if (i > 1) rest += ", ";
                rest += args[i];
            }
            return "(c_printf(" + std::to_string(ln) + ", " + args[0] + ", {" + rest + "}), Value(0))";
        }

        // scanf(fmt)
        if (match(TokKind::SCANF)) {
            auto args = parse_arg_list();
            if (args.size() != 1) throw CError(ln, col, "scanf() expects 1 format string argument", false);
            return "c_scanf(" + std::to_string(ln) + ", " + args[0] + ")";
        }

        // Array literal
        if (match_punct("[")) {
            std::string elems;
            if (!check_punct("]")) {
                do {
                    if (!elems.empty()) elems += ", ";
                    elems += compile_expr();
                } while (match_punct(","));
            }
            consume_punct("]", "Expected ']'");
            return "make_array(" + std::to_string(ln) + ", {" + elems + "})";
        }

        // Map literal
        if (match_punct("{")) {
            std::string pairs;
            if (!check_punct("}")) {
                do {
                    std::string k = compile_expr();
                    consume_punct(":", "Expected ':' in map literal");
                    std::string v = compile_expr();
                    if (!pairs.empty()) pairs += ", ";
                    pairs += "{" + k + ", " + v + "}";
                } while (match_punct(","));
            }
            consume_punct("}", "Expected '}'");
            return "make_map(" + std::to_string(ln) + ", {" + pairs + "})";
        }

        // Parenthesized expression
        if (match_punct("(")) {
            std::string inner = compile_expr();
            consume_punct(")", "Expected ')'");
            return "(" + inner + ")";
        }

        // Identifier or user function call
        if (check(TokKind::ID)) {
            std::string name = tokens[pos++].val;
            if (check_punct("(")) {
                auto args = parse_arg_list();
                std::string call = safe_fn(name) + "(";
                for (size_t i = 0; i < args.size(); ++i) {
                    if (i > 0) call += ", ";
                    call += args[i];
                }
                return call + ")";
            }
            return safe_ident(name);
        }

        throw CError(ln, col, "Unexpected token '" + cur().val + "'", false);
    }
};

} // namespace

bool compile_cdollar_to_binary(const std::string& code,
                               const std::string& output_path,
                               const std::string& runtime_dir,
                               bool emit_cpp_only) {
    std::vector<Token> tokens = tokenize(code);
    CppCodegen codegen(tokens);
    std::string generated_cpp = codegen.generate();

    std::string cpp_path = emit_cpp_only ? output_path : (output_path + ".tmp.cpp");
    {
        std::ofstream out(cpp_path);
        if (!out) {
            std::cerr << "C$ Error: Could not write temporary C++ file '" << cpp_path << "'\n";
            return false;
        }
        out << generated_cpp;
    }

    if (emit_cpp_only) {
        std::cout << "Generated C++ source -> " << cpp_path << "\n";
        return true;
    }

    std::string cmd = "g++ -std=c++17 -O2 -I\"" + runtime_dir + "\" \"" +
                      cpp_path + "\" -o \"" + output_path + "\"";
    int status = std::system(cmd.c_str());
    std::filesystem::remove(cpp_path);

    if (status != 0) {
        std::cerr << "C$ Error: Native C++ compilation failed.\n";
        return false;
    }
    std::cout << "Compiled native binary -> ./" << output_path << "\n";
    return true;
}