CC ?= cc
PKG_CONFIG ?= pkg-config
GO ?= go
CPPFLAGS += -Iinclude $(shell $(PKG_CONFIG) --cflags libpcre2-8)
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -Werror -fPIC -pthread
LIBGEOSITE_LINK ?= static
ifneq ($(filter $(LIBGEOSITE_LINK),static dynamic),$(LIBGEOSITE_LINK))
$(error LIBGEOSITE_LINK must be static or dynamic)
endif
PCRE2_STATIC := $(shell $(PKG_CONFIG) --variable=libdir libpcre2-8)/libpcre2-8.a
ifneq ($(filter clean,$(MAKECMDGOALS)),clean)
ifeq ($(wildcard $(PCRE2_STATIC)),)
$(error Static PCRE2 archive is required: $(PCRE2_STATIC))
endif
endif
LDLIBS += $(PCRE2_STATIC) -pthread
PREFIX ?= /usr/local
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
SHARED_LIB := build/libgeosite.dylib
SHARED_LDFLAGS := -dynamiclib -Wl,-install_name,@rpath/libgeosite.dylib
EXE_RPATH := -Wl,-rpath,@loader_path -Wl,-rpath,@loader_path/../lib
# Apple's ASan runtime does not provide LeakSanitizer.
ASAN_OPTIONS ?= detect_leaks=0
else
SHARED_LIB := build/libgeosite.so
SHARED_LDFLAGS := -shared -Wl,-soname,libgeosite.so
EXE_RPATH := -Wl,-rpath,'$$ORIGIN:$$ORIGIN/../lib'
ASAN_OPTIONS ?= detect_leaks=1
endif
ifeq ($(LIBGEOSITE_LINK),dynamic)
CLI_LIBRARY := $(SHARED_LIB)
CLI_LINK := -Lbuild -lgeosite $(EXE_RPATH)
OPTIONAL_SHARED := $(SHARED_LIB)
else
CLI_LIBRARY := build/libgeosite.a
CLI_LINK := build/libgeosite.a
endif
all: build/libgeosite.a $(OPTIONAL_SHARED) build/geosite-inspector
build:
	mkdir -p $@
build/geosite.o: src/geosite.c src/platform.h include/geosite.h Makefile | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DGEOSITE_STATIC -c $< -o $@
$(SHARED_LIB): build/geosite.o
	$(CC) $(LDFLAGS) $(SHARED_LDFLAGS) -o $@ $< $(LDLIBS)
build/libgeosite.a: build/geosite.o
	$(AR) rcs $@ $<
LINK_STAMP := build/.link-$(LIBGEOSITE_LINK)
$(LINK_STAMP): | build
	rm -f build/.link-*
	touch $@
build/geosite-inspector: src/main.c src/cli_path.c src/cli_path.h src/platform.h $(CLI_LIBRARY) include/geosite.h Makefile $(LINK_STAMP)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/main.c src/cli_path.c $(CLI_LINK) $(LDLIBS) -o $@
build/test: tests/test.c tests/threads.h src/platform.h build/libgeosite.a include/geosite.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< build/libgeosite.a $(LDLIBS) -o $@
test: all build/test
	python3 tests/fixtures.py build
	./build/test build
	./build/geosite-inspector check --file build/test.dat
	./build/geosite-inspector search www.example.com --file build/test.dat --tag google
	python3 tests/test_cli.py
install: all
	install -d "$(DESTDIR)$(PREFIX)/lib" "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/include"
ifeq ($(LIBGEOSITE_LINK),dynamic)
	install -m755 $(SHARED_LIB) "$(DESTDIR)$(PREFIX)/lib/"
endif
	install -m644 build/libgeosite.a "$(DESTDIR)$(PREFIX)/lib/"
	install -m755 build/geosite-inspector "$(DESTDIR)$(PREFIX)/bin/"
	install -m644 include/geosite.h "$(DESTDIR)$(PREFIX)/include/"
clean:
	rm -rf build
.PHONY: all test install clean
build/reference: tests/reference.go | build
	GOCACHE="$(CURDIR)/build/go-cache" GO111MODULE=off $(GO) build -o $@ $<
differential: all $(SHARED_LIB) build/reference
	test -n "$(DAT)"
	python3 tests/differential.py "$(DAT)" "$(SHARED_LIB)"
sanitize: | build
	python3 tests/fixtures.py build
	$(CC) $(CPPFLAGS) -std=c11 -Wall -Wextra -Wpedantic -Werror -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined src/geosite.c tests/test.c $(LDLIBS) -o build/test-sanitized
	ASAN_OPTIONS="$(ASAN_OPTIONS)" ./build/test-sanitized build
	$(CC) $(CPPFLAGS) -std=c11 -Wall -Wextra -Wpedantic -Werror -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined src/geosite.c src/main.c src/cli_path.c $(LDLIBS) -o build/geosite-inspector-sanitized
	ASAN_OPTIONS="$(ASAN_OPTIONS)" python3 tests/test_cli.py build/geosite-inspector-sanitized build
.PHONY: differential sanitize
parser-smoke: | build
	python3 tests/fixtures.py build
	$(CC) $(CPPFLAGS) -std=c11 -Wall -Wextra -Wpedantic -Werror -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined src/geosite.c tests/fuzz_smoke.c $(LDLIBS) -o build/parser-smoke
	ASAN_OPTIONS="$(ASAN_OPTIONS)" ./build/parser-smoke build
.PHONY: parser-smoke
ifeq ($(UNAME_S),Linux)
build/bench-allocators: tests/bench_allocators.c build/libgeosite.so include/geosite.h Makefile
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $< -Lbuild -lgeosite -Wl,-rpath,'$$ORIGIN' $(LDLIBS) -ldl -o $@
.PHONY: allocator-bench
allocator-bench: build/bench-allocators
	python3 tools/bench_allocators.py --dat "$(DAT)" $(BENCH_ARGS)
else
.PHONY: build/bench-allocators allocator-bench
build/bench-allocators allocator-bench:
	@echo "Allocator benchmark requires Linux (/proc, LD_PRELOAD, pthread barriers)." >&2
	@exit 1
endif

CARGO ?= cargo
WEB_TARGET_DIR ?= $(CURDIR)/build/www-target
.PHONY: web web-run web-test
web: $(SHARED_LIB)
	$(CARGO) build --locked --release --manifest-path www/Cargo.toml --target-dir "$(WEB_TARGET_DIR)"
	install -m755 "$(WEB_TARGET_DIR)/release/geosite-web" build/geosite-web
web-run: web
	./build/geosite-web $(WEB_ARGS)
web-test: web
	python3 tests/fixtures.py build
	$(CARGO) test --locked --manifest-path www/Cargo.toml --target-dir "$(WEB_TARGET_DIR)"
	python3 www/tests/api.py --binary build/geosite-web --lib "$(SHARED_LIB)" --fixtures build
