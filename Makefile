CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude

.PHONY: all build test clean acceptance

all: build

build:
	cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
	cmake --build build -j

test: build
	ctest --test-dir build --output-on-failure

acceptance: build
	python3 tools/acceptance.py --build-dir build

clean:
	rm -rf build build-local
