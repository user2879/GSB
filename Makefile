.PHONY: build test demo full-demo clean

build:
	cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
	cmake --build build --parallel

test: build
	ctest --test-dir build --output-on-failure

demo: build
	python3 tools/verify.py --binary ./build/cosmic_rate --work build/acceptance-work \
		--events 20000 --windows 180

full-demo: build
	python3 tools/verify.py --binary ./build/cosmic_rate --work build/acceptance-full \
		--full

clean:
	cmake -E rm -rf build out
