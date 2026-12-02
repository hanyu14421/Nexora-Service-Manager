ROOT := $(abspath ..)
BUILD_DIR ?= $(ROOT)/bdir/tests
MESON ?= meson
NINJA ?= ninja

.PHONY: configure build test clean

configure:
	@if [ ! -f "$(BUILD_DIR)/build.ninja" ]; then \
		$(MESON) setup "$(BUILD_DIR)" "$(ROOT)" --buildtype=debug -Dc_std=c2x; \
	fi

build: configure
	$(NINJA) -C "$(BUILD_DIR)"

test: build
	$(MESON) test -C "$(BUILD_DIR)" --print-errorlogs

clean:
	rm -rf "$(BUILD_DIR)"
