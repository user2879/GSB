CXX ?= c++
CXXFLAGS ?= -O3 -DNDEBUG -std=c++17 -Wall -Wextra -Wpedantic
CPPFLAGS ?= -Iinclude
LDFLAGS ?=

SOURCES := src/json.cpp src/io.cpp src/stats.cpp src/diagnostic.cpp src/output.cpp src/main.cpp
OBJECTS := $(SOURCES:.cpp=.o)
TARGET := soil_carbon_diagnostic

.PHONY: all clean test demo

all: $(TARGET) soil-carbon

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $(OBJECTS) -o $@ $(LDFLAGS)

soil-carbon: $(TARGET)
	ln -sf $(TARGET) $@

src/%.o: src/%.cpp include/soil_carbon.hpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

test: $(TARGET)
	./$(TARGET) --selftest

demo: $(TARGET)
	python3 tools/generate_demo.py --out examples/demo --samples 2000 --seed 20261212
	./$(TARGET) --input examples/demo/ledger_repeat40.csv \
		--reference examples/demo/repeat_reference.csv --output-dir examples/demo/out

clean:
	rm -f $(OBJECTS) $(TARGET) soil-carbon

