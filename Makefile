CXX ?= c++
CPPFLAGS ?= -Iinclude
CXXFLAGS ?= -O3 -DNDEBUG -std=c++17 -pthread -Wall -Wextra

CORE_SOURCES := src/json.cpp src/io.cpp src/model.cpp src/scorer.cpp
CORE_OBJECTS := $(CORE_SOURCES:src/%.cpp=build-make/%.o)

.PHONY: all test acceptance clean

all: diffraction_filter diffraction_reference

build-make:
	mkdir -p build-make

build-make/%.o: src/%.cpp | build-make
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

build-make/test_filter.o: tests/test_filter.cpp | build-make
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

diffraction_filter: build-make/main.o $(CORE_OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

diffraction_reference: build-make/reference_main.o $(CORE_OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

build-make/diffraction_tests: build-make/test_filter.o $(CORE_OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

test: build-make/diffraction_tests
	./build-make/diffraction_tests

acceptance: all
	python3 tools/acceptance.py --binary ./diffraction_filter --reference-writer ./diffraction_reference

clean:
	rm -rf build-make diffraction_filter diffraction_reference
