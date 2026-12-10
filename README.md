# C$ (C-Dollar)

**C$** is a lightweight, memory-safe, zero-undefined-behavior (Zero-UB) interpreted programming language written in C++17. It combines familiar C-style syntax with modern conveniences like type inference, built-in hash maps, dynamic arrays, clean printing, and strict runtime safety guards.

---

## ✨ Key Features

- **Zero Undefined Behavior (Zero-UB) Guarantees:**
  - **Checked Integer & Bitwise Arithmetic:** Blocks signed integer overflow, division/modulo by zero, negative bit-shifts, and shift overflows before they happen.
  - **Bounds-Checked Arrays & Strings:** Prevents out-of-bounds reads/writes and buffer overflows/underflows.
  - **Uninitialized Variable Protection:** Blocks reading variables before a value is assigned.
  - **Safe Hash Maps:** Missing-key lookups throw descriptive errors instead of silently inserting default values.
  - **Format String Hardening:** Blocks format-string injection and dangerous specifiers (`%n`, `%p`) in `printf` and `scanf`.
  - **Resource Sandboxing:** Enforces limits on execution steps, recursion call depth, container sizes, and string lengths to prevent infinite loops and memory exhaustion.
- **Clean, Readable Modern Syntax:**
  - Type inference via `let` / `auto` alongside static C types (`int`, `float`, `char`, `string`, `map`, `void`) and explicit `change` for type switching.
  - Built-in dynamic arrays (`push`, `pop`, `len`) and insertion-ordered hash maps (`has`, `del`, `keys`, `len`).
  - Python/Go-style `for (item in collection)` loops and English boolean operators (`and`, `or`, `not`, `in`).
  - Variadic `print(...)` and `println(...)` alongside classic `printf(...)`.
  - Structured `try / catch` error handling with line-and-column caret diagnostics.

---

## 📁 Project Structure

| File | Description |
| :--- | :--- |
| `cdollar.hpp` | Core value types (`Value`, `CArray`, `CMap`), tokens, sandbox constants, and diagnostics interface. |
| `lexer.cpp` | Tokenizer, diagnostic formatter, type conversion helpers, and checked math routines. |
| `interpreter.cpp` | Parser, expression evaluator, control flow, functions, and runtime safety enforcement. |
| `main.cpp` | CLI entry point, source file loader, and built-in example runner. |

---

## 🚀 Build & Run

### Prerequisites
- A C++17 compatible compiler (`g++` or `clang++`)

### Compile
g++ -std=c++17 -O2 main.cpp lexer.cpp interpreter.cpp -o 'c$'
