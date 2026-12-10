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

---

## Usage

# 1. Run Built-In Demo or Script (Interpreter)

# Run built-in demo
./'c$'

# Run a C$ source file
./'c$' hello.cdol

# 2. Compile to a Native Executable (Compiler)

# Compile hello.cdol into a standalone binary ./hello
./'c$' build hello.cdol -o hello
./hello

# Inspect the generated hardened C++17 code without compiling
./'c$' build hello.cdol -o hello.cpp --emit-cpp

# Example (hello.cdol)
fn greet_top_scorer(scores) {
    for (name in scores) {
        if (scores[name] >= 90 and name != "Bob") {
            println("Honor Roll: ", name, " (", scores[name], ")");
        }
    }
}

let scores = {"Alice": 95, "Bob": 92, "Charlie": 90};
println("All scores: ", scores);
greet_top_scorer(scores);

// Safe runtime error catching
try {
    println(scores["Unknown"]);
} catch (err) {
    println("Caught safely -> ", err);
}

## Architecture

| File | Purpose |
| :--- | :--- |
| `c-cash.hpp` | Shared tokens, sandbox limits, diagnostics, and entrypoints |
| `lexer.cpp` | Tokenizer with line/column tracking |
| `interpreter.cpp` | Tree-walking Zero-UB interpreter |
| `compiler.cpp` | C$-to-C++17 native code generator |
| `runtime.hpp` | Standalone Zero-UB runtime library linked into compiled binaries |
| `main.cpp` | CLI driver for `run` and `build` modes |

---

## License

MIT License — see LICENSE for details.
