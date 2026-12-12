#include "c-cash.hpp"
#include <iostream>
#include <fstream>
#include <filesystem>

namespace {

bool read_source_file(const std::string& path, std::string& out_code) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::cerr << "C$ Error: Could not open file '" << path << "'\n";
        return false;
    }
    file.seekg(0, std::ios::end);
    std::streamsize size = file.tellg();
    if (size < 0 || static_cast<size_t>(size) > MAX_SOURCE_BYTES) {
        std::cerr << "C$ Security Error: Source file exceeds maximum allowed size (1 MB)\n";
        return false;
    }
    file.seekg(0, std::ios::beg);
    out_code.resize(static_cast<size_t>(size));
    if (!file.read(&out_code[0], size)) {
        std::cerr << "C$ Error: Failed reading file '" << path << "'\n";
        return false;
    }
    return true;
}

void print_usage(const char* prog) {
    std::cout << "Usage:\n"
              << "  " << prog << "                          Run built-in C$ demo\n"
              << "  " << prog << " <file.cdol> [args...]    Run script in Zero-UB interpreter\n"
              << "  " << prog << " build <file.cdol> [-o out] [--emit-cpp]\n"
              << "                                  Compile script to a native binary\n";
}

} // namespace

int main(int argc, char* argv[]) {
    std::string code;

    if (argc > 1 && (std::string(argv[1]) == "-h" || std::string(argv[1]) == "--help")) {
        print_usage(argv[0]);
        return 0;
    }

    // Native Compiler Mode: ./'c$' build <input.cdol> [-o output] [--emit-cpp]
    if (argc > 1 && std::string(argv[1]) == "build") {
        if (argc < 3) {
            std::cerr << "C$ Error: Missing input file after 'build'\n";
            print_usage(argv[0]);
            return 1;
        }

        std::string input_file = argv[2];
        if (!read_source_file(input_file, code)) {
            return 1;
        }

        std::filesystem::path in_path(input_file);
        std::string output_path = in_path.stem().string();
        if (output_path.empty()) output_path = "a.out";
        bool emit_cpp = false;

        for (int i = 3; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "-o" && i + 1 < argc) {
                output_path = argv[++i];
            } else if (arg == "--emit-cpp") {
                emit_cpp = true;
            } else {
                std::cerr << "C$ Error: Unknown build option '" << arg << "'\n";
                return 1;
            }
        }

        std::string runtime_dir = ".";
        if (!std::filesystem::exists("runtime.hpp")) {
            std::filesystem::path exe_dir = std::filesystem::path(argv[0]).parent_path();
            if (!exe_dir.empty() && std::filesystem::exists(exe_dir / "runtime.hpp")) {
                runtime_dir = exe_dir.string();
            }
        }

        std::string base_dir = in_path.parent_path().empty() ? "." : in_path.parent_path().string();
        try {
            return compile_cdollar_to_binary(code, output_path, runtime_dir, emit_cpp, base_dir) ? 0 : 1;
        } catch (const CError& e) {
            std::cerr << format_diagnostic(code, e.line, e.col, e.what());
            return 1;
        } catch (const std::exception& e) {
            std::cerr << "C$ Compile Error -> " << e.what() << "\n";
            return 1;
        }
    }

    // Interpreter Mode
    std::vector<std::string> script_args;
    std::string base_dir = ".";
    if (argc > 1) {
        if (!read_source_file(argv[1], code)) {
            return 1;
        }
        std::filesystem::path script_p(argv[1]);
        if (!script_p.parent_path().empty()) base_dir = script_p.parent_path().string();
        for (int i = 2; i < argc && script_args.size() < MAX_CLI_ARGS; ++i) {
            std::string s(argv[i]);
            if (s.size() > MAX_CLI_ARG_LEN) s.resize(MAX_CLI_ARG_LEN);
            script_args.push_back(std::move(s));
        }
    } else {
        code = R"CDOL(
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
        return execute_cdollar(code, script_args, base_dir);
    } catch (const CError& e) {
        std::cerr << format_diagnostic(code, e.line, e.col, e.what());
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "C$ Error -> " << e.what() << "\n";
        return 1;
    }
}