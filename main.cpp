#include "c-cash.hpp"
#include <iostream>
#include <fstream>

int main(int argc, char* argv[]) {
    std::string code;
    if (argc > 1) {
        std::ifstream file(argv[1], std::ios::binary);
        if (!file) {
            std::cerr << "C$ Error: Could not open file '" << argv[1] << "'\n";
            return 1;
        }
        file.seekg(0, std::ios::end);
        std::streamsize size = file.tellg();
        if (size < 0 || static_cast<size_t>(size) > MAX_SOURCE_BYTES) {
            std::cerr << "C$ Security Error: Source file exceeds maximum allowed size (1 MB)\n";
            return 1;
        }
        file.seekg(0, std::ios::beg);
        code.resize(static_cast<size_t>(size));
        if (!file.read(&code[0], size)) {
            std::cerr << "C$ Error: Failed reading file '" << argv[1] << "'\n";
            return 1;
        }
    } else {
        code = R"CDOL(
            // Clean, readable C$ syntax — no headers or format specifiers needed!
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

            if ("Alice" in scores and not ("David" in scores)) {
                println("Alice is enrolled, David is not.");
            }
        )CDOL";
    }

    try {
        return execute_cdollar(code);
    } catch (const CError& e) {
        std::cerr << format_diagnostic(code, e.line, e.col, e.what());
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "C$ Error -> " << e.what() << "\n";
        return 1;
    }
}
