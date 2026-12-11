CXX      := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra
TARGET   := c$$
SRCS     := main.cpp lexer.cpp interpreter.cpp compiler.cpp
OBJS     := $(SRCS:.cpp=.o)
HDRS     := c-cash.hpp runtime.hpp

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) $(OBJS) -o '$(TARGET)'

%.o: %.cpp $(HDRS)
	$(CXX) $(CXXFLAGS) -c $< -o $@

test: $(TARGET)
	@printf 'struct Item {\n    name;\n    price = 10;\n}\nlet x = Item { name: "Book" };\nx.price += 5;\nprintln(x.name, ": ", string(x.price));\ntry {\n    println(x.missing);\n} catch (e) {\n    println("Trapped safely");\n}\n' > .parity_test.cdol
	@./'$(TARGET)' .parity_test.cdol > .interp_out.txt
	@./'$(TARGET)' build .parity_test.cdol -o .parity_bin > /dev/null
	@./.parity_bin > .comp_out.txt
	@diff -u .interp_out.txt .comp_out.txt && echo "PASS: Interpreter and Native Compiler outputs match 100%"
	@rm -f .parity_test.cdol .interp_out.txt .comp_out.txt .parity_bin

clean:
	rm -f $(OBJS) '$(TARGET)' .parity_test.cdol .interp_out.txt .comp_out.txt .parity_bin

.PHONY: bootstrap
bootstrap: c$$
	@echo "==> [Stage 0 -> Stage 1] Compiling bootstrap/compiler.cdol with C++ host..."
	./c$$ build bootstrap/compiler.cdol -o ccash_stage1
	@echo "==> [Stage 1 -> Stage 2] Self-compiling with Stage 1..."
	./ccash_stage1 build bootstrap/compiler.cdol -o ccash_stage2
	@echo "==> [Stage 2 -> Stage 3] Self-compiling with Stage 2..."
	./ccash_stage2 build bootstrap/compiler.cdol -o ccash_stage3
	@echo "==> [Fixed-Point Check] Comparing Stage 2 vs Stage 3 C++17 output..."
	./ccash_stage2 build bootstrap/compiler.cdol --emit-cpp -o stage2_gen.cpp
	./ccash_stage3 build bootstrap/compiler.cdol --emit-cpp -o stage3_gen.cpp
	diff -u stage2_gen.cpp stage3_gen.cpp
	@echo "==> [Promote & Cleanup] Promoting ccash_stage3 -> ./ccash..."
	mv ccash_stage3 ccash
	rm -f ccash_stage1 ccash_stage2 stage2_gen.cpp stage3_gen.cpp
	@echo "SUCCESS: C$ 100% self-hosting fixed-point verified (./ccash ready)."
