.PHONY: build flash monitor format

build:
	pio run

flash:
	pio run -t upload

monitor:
	pio device monitor

format:
	@for f in src/*.c src/*.h; do \
		if [ "$$f" != "src/assets.h" ]; then clang-format -i "$$f"; fi; \
	done
