#pragma once

#include <string>
#include <vector>
#include <unordered_map>
#include <variant>
#include <memory>
#include <stdexcept>
#include <cstdint>

// --- SECURITY & SAFETY SANDBOX LIMITS (SCALED FOR SELF-HOSTED COMPILER) ---
constexpr size_t MAX_SOURCE_BYTES  = 16 * 1024 * 1024; // 16 MB max source file
constexpr size_t MAX_FILE_BYTES    = 16 * 1024 * 1024; // 16 MB max read_file / write_file payload
constexpr size_t MAX_ARRAY_LEN     = 1000000;          // Max 1,000,000 elements per array
constexpr size_t MAX_MAP_LEN       = 1000000;          // Max 1,000,000 key-value pairs per map
constexpr size_t MAX_STRING_LEN    = 16 * 1024 * 1024; // Max 16 MB per string
constexpr size_t MAX_SCANF_INPUT   = 4096;             // Max 4 KB per scanf() token read
constexpr size_t MAX_CLI_ARGS      = 256;              // Max 256 CLI arguments in args()
constexpr size_t MAX_CLI_ARG_LEN   = 4096;             // Max 4 KB per CLI argument
constexpr size_t MAX_EXEC_CMD_LEN  = 2048;             // Max 2048 chars per exec() command
constexpr size_t MAX_EXEC_OUTPUT   = 1024 * 1024;      // Max 1 MB captured stdout from exec()
constexpr size_t MAX_CALL_DEPTH    = 2048;             // Supports deep recursive-descent ASTs
constexpr size_t MAX_EXEC_STEPS    = 50000000;         // 50M steps for compiler workloads

// --- DIAGNOSTICS ---
struct CError : public std::runtime_error {
    int line;
    int col;
    bool catchable;
    CError(int l, int c, const std::string& msg, bool can_catch = true)
        : std::runtime_error(msg), line(l), col(c), catchable(can_catch) {}
};

std::string format_diagnostic(const std::string& src, int line, int col, const std::string& msg);

// --- VALUE, ARRAY, MAP & STRUCT TYPES (64-BIT INT PARITY) ---
struct CArray;
struct CMap;
struct CStruct;
using ArrayPtr  = std::shared_ptr<CArray>;
using MapPtr    = std::shared_ptr<CMap>;
using StructPtr = std::shared_ptr<CStruct>;
using Value     = std::variant<int64_t, double, char, std::string, ArrayPtr, MapPtr, StructPtr>;

struct CArray {
    std::vector<Value> elements;
};

struct CMap {
    std::unordered_map<std::string, Value> entries;
    std::vector<Value> key_order;
};

struct StructFieldSlot {
    Value val;
    bool initialized = false;
};

struct CStruct {
    std::string type_name;
    std::vector<std::string> field_order;
    std::unordered_map<std::string, StructFieldSlot> fields;
};

struct VarSlot {
    Value val;
    bool initialized = false;
};

enum class VarType { INT, FLOAT, CHAR, STRING, MAP, VOID, AUTO };

// --- VALUE & CHECKED ARITHMETIC HELPERS ---
std::string type_name(const Value& v);
bool to_bool(const Value& v);
double to_double(const Value& v, int line = 0, int col = 0);
int64_t to_int(const Value& v, int line = 0, int col = 0);
std::string to_str(const Value& v, int depth = 0, int line = 0, int col = 0);
std::string make_map_key(const Value& key, int line, int col, std::string& display_key);
Value cast_value(const Value& v, VarType target, int line = 0, int col = 0);

int64_t safe_add(int64_t a, int64_t b, int l, int c);
int64_t safe_sub(int64_t a, int64_t b, int l, int c);
int64_t safe_mul(int64_t a, int64_t b, int l, int c);
int64_t safe_div(int64_t a, int64_t b, int l, int c);
int64_t safe_mod(int64_t a, int64_t b, int l, int c);
int64_t safe_shl(int64_t a, int64_t b, int l, int c);
int64_t safe_shr(int64_t a, int64_t b, int l, int c);

// --- TOKENS & LEXER ---
enum class TokKind {
    INT, FLOAT, CHAR, STRING_TYPE, MAP_TYPE, VOID, LET, FN, STRUCT, IMPORT,
    CHANGE, IF, ELSE, WHILE, FOR, IN, RETURN,
    PRINTF, PRINT, PRINTLN, SCANF,
    SWITCH, CASE, DEFAULT, BREAK, CONTINUE,
    TRY, CATCH,
    AND, OR, NOT,
    TRUE_LIT, FALSE_LIT,
    PUSH, POP, LEN, HAS, DEL, KEYS,
    READ_FILE, WRITE_FILE, REMOVE_FILE, ARGS, EXEC,
    ID, INT_LIT, FLOAT_LIT, CHAR_LIT, STR_LIT, OP, PUNCT, END
};

struct Token {
    TokKind kind;
    std::string val;
    int line;
    int col;
};

std::vector<Token> tokenize(const std::string& src, const std::string& base_dir = ".");

// --- INTERPRETER & NATIVE COMPILER ENTRYPOINTS ---
int execute_cdollar(const std::string& code,
                    const std::vector<std::string>& cli_args = {},
                    const std::string& base_dir = ".");
bool compile_cdollar_to_binary(const std::string& code,
                               const std::string& output_path,
                               const std::string& runtime_dir = ".",
                               bool emit_cpp_only = false,
                               const std::string& base_dir = ".");
