CC = cc
CPPFLAGS = -D_POSIX_C_SOURCE=200809L
CFLAGS = -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror

ifeq ($(shell uname -s),Darwin)
LIBEXT = dylib
SHARED = -dynamiclib
LIB_ID = -Wl,-install_name,@rpath/$(notdir $@)
RPATH = -Wl,-rpath,@loader_path
DLOPEN_LIBS =
else
LIBEXT = so
SHARED = -shared
LIB_ID = -Wl,-soname,$(notdir $@)
RPATH = -Wl,-rpath,'$$ORIGIN'
DLOPEN_LIBS = -ldl
endif

.PHONY: all clean
all: build/linked build/runtime

build:
	mkdir -p build

build/libimpl1.$(LIBEXT): src/impl1.c src/contracts.h src/integral.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -fPIC $(SHARED) $(LIB_ID) $< -lm -o $@

build/libimpl2.$(LIBEXT): src/impl2.c src/contracts.h src/integral.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -fPIC $(SHARED) $(LIB_ID) $< -lm -o $@

build/linked: src/linked.c src/commands.c src/commands.h src/contracts.h build/libimpl1.$(LIBEXT)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) src/linked.c src/commands.c -Lbuild -limpl1 $(RPATH) -o $@

build/runtime: src/runtime.c src/commands.c src/commands.h src/contracts.h build/libimpl1.$(LIBEXT) build/libimpl2.$(LIBEXT)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) '-DLIBEXT=".$(LIBEXT)"' src/runtime.c src/commands.c $(DLOPEN_LIBS) -o $@

clean:
	rm -rf build
