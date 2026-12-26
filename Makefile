UNAME_S := $(shell uname -s)
CC ?= cc
CFLAGS_COMMON := -std=c11 -O2 -Wall -Wextra -Iunix/common

COMMON_SRCS := \
	unix/common/drover_log.c \
	unix/common/drover_config.c \
	unix/common/socket_manager.c \
	unix/common/udp_bypass.c \
	unix/common/proxy_translator.c \
	unix/common/process_filter.c \
	unix/common/env_helper.c

.PHONY: all build test test-unit test-integration install reinstall uninstall status clean

all: build

ifeq ($(UNAME_S),Linux)
LIB_OUT := build/linux/libdrover.so
build: $(LIB_OUT)

$(LIB_OUT): $(COMMON_SRCS) unix/linux/hooks_linux.c
	@mkdir -p build/linux
	$(CC) $(CFLAGS_COMMON) -fPIC -shared -D_GNU_SOURCE $^ -o $@ -ldl -lpthread

install: build
	bash unix/linux/install_linux.sh

reinstall: build
	bash unix/linux/install_linux.sh --reinstall

uninstall:
	bash unix/linux/install_linux.sh --uninstall

status:
	@if command -v discord-drover >/dev/null 2>&1; then \
		discord-drover --status; \
	else \
		bash unix/linux/launcher.sh --status; \
	fi
else ifeq ($(UNAME_S),Darwin)
LIB_OUT := build/macos/libdrover.dylib
STUB_OUT := build/macos/DiscordDrover
ARCH_FLAGS := $(shell t=$$(mktemp -t drover-arch); printf 'int main(void){return 0;}\n' > "$$t.c"; if clang -arch arm64 -arch x86_64 "$$t.c" -o "$$t" 2>/dev/null; then echo "-arch arm64 -arch x86_64"; else echo "-arch $$(uname -m)"; fi; rm -f "$$t" "$$t.c")

build: $(LIB_OUT) $(STUB_OUT)

$(LIB_OUT): $(COMMON_SRCS) unix/macos/hooks_macos.c
	@mkdir -p build/macos
	clang $(CFLAGS_COMMON) -dynamiclib $(ARCH_FLAGS) -mmacosx-version-min=13.0 $^ \
		-install_name "@rpath/libdrover.dylib" \
		-framework CoreFoundation -framework SystemConfiguration -o $@
	codesign --force --sign "$${DROVER_CODESIGN_IDENTITY:--}" $@

$(STUB_OUT): unix/macos/launcher_stub.c
	@mkdir -p build/macos
	clang -std=c11 -O2 -Wall -Wextra $(ARCH_FLAGS) -mmacosx-version-min=13.0 $< -o $@

install: build
	bash unix/macos/install_macos.sh

reinstall: build
	bash unix/macos/install_macos.sh --reinstall

uninstall:
	bash unix/macos/install_macos.sh --uninstall

status:
	python3 unix/macos/drover_macos.py status
else
build install reinstall uninstall status:
	@echo "Unsupported host OS $(UNAME_S) for Unix Makefile."
	@exit 1
endif

build/test_core: $(COMMON_SRCS) unix/tests/test_core.c
	@mkdir -p build
	$(CC) $(CFLAGS_COMMON) -D_GNU_SOURCE $^ -o $@ -lpthread

test-unit: build/test_core
	./build/test_core

test-integration: build
	python3 unix/tests/test_udp_integration.py "$(LIB_OUT)"
	python3 unix/tests/test_proxy_integration.py "$(LIB_OUT)"

test: test-unit test-integration

clean:
	rm -rf build
