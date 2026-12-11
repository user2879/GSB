.PHONY: all clean test verify quick

all:
	cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
	cmake --build build --parallel

test: all
	ctest --test-dir build --output-on-failure

quick: all
	python3 tools/verify.py --quick

verify: all
	python3 tools/verify.py --full

clean:
	cmake -E remove_directory build
