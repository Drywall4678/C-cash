# C$ (`c-cash`)

**C$** is a fast, memory-safe, C-style programming language with **Zero-UB (Zero Undefined Behavior)** guarantees. It ships with both an instant Zero-UB interpreter and a **native C++17 transpiler/compiler** (`./'c$' build`) that compiles `.cdol` programs into standalone native executables.

---

## Key Features

* **Dual Execution Modes (v1.1.0):**
  * **Interpreter Mode (`./'c$' script.cdol`):** Instant execution with full line/column diagnostics.
  * **Native Compiler Mode (`./'c$' build script.cdol -o app`):** Transpiles C$ into hardened C++17 backed by `runtime.hpp` and compiles native machine code via `g++`.
* **Zero-UB Runtime Guarantees:**
  * Checked signed integer arithmetic (`+`, `-`, `*`, `/`, `%`, `<<`, `>>`) that traps overflow, division by zero, and out-of-range shifts instead of triggering undefined behavior.
  * Bounds-checked arrays and strings, missing-key traps on maps, and uninitialized-variable read protection.
  * Built-in `try` / `catch` runtime exception handling with line-number reporting.
* **Clean, Familiar Syntax:**
  * Dynamic (`let`) or typed (`int`, `float`, `char`, `string`, `map`) declarations with explicit `change` reassignment.
  * First-class arrays (`push`, `pop`, `len`), insertion-ordered maps (`has`, `del`, `keys`, `in`), `for (x in col)` loops, `switch` / `case`, and format-validated `printf` / `scanf`.

---

## Building C$

Requires a C++17 compiler (`g++` or `clang++`).

git clone https://github.com/Drywall4678/C-cash.git
cd C-cash
g++ -std=c++17 -O2 main.cpp lexer.cpp interpreter.cpp compiler.cpp -o 'c$'
