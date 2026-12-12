CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic

.PHONY: all clean test

all: reef_diag

reef_diag: src/reef_diag.cpp
	$(CXX) $(CXXFLAGS) $< -o $@

test: reef_diag
	./tests/run_smoke.sh ./reef_diag build/smoke

clean:
	rm -f reef_diag
	rm -rf build
