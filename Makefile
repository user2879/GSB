CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic

BUILD := build

.PHONY: all clean
all: $(BUILD)/kernel $(BUILD)/gen

$(BUILD):
	mkdir -p $@

$(BUILD)/kernel: src/main.cpp src/parser.cpp src/parser.hpp src/json.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) src/main.cpp src/parser.cpp -o $@

$(BUILD)/gen: src/gen.cpp src/json.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) src/gen.cpp -o $@

clean:
	rm -rf $(BUILD) corpus/*.jsonl corpus/*.stream
