LEANIFY_OBJ     := leanify.o main.o options.o log.o utils.o library.o fileio.o file_collector.o ssimulacra2.o $(patsubst %.cpp,%.o,$(wildcard formats/*.cpp))
LZMA_OBJ        := lib/LZMA/Alloc.o lib/LZMA/CpuArch.o lib/LZMA/LzFind.o lib/LZMA/LzFindMt.o lib/LZMA/LzFindOpt.o lib/LZMA/LzmaDec.o lib/LZMA/LzmaEnc.o lib/LZMA/Threads.o
MOZJPEG_OBJ     := lib/mozjpeg/jaricom.o lib/mozjpeg/jcapimin.o lib/mozjpeg/jcarith.o lib/mozjpeg/jcext.o lib/mozjpeg/jchuff.o lib/mozjpeg/jcmarker.o lib/mozjpeg/jcmaster.o lib/mozjpeg/jcomapi.o lib/mozjpeg/jcparam.o lib/mozjpeg/jcphuff.o lib/mozjpeg/jctrans.o lib/mozjpeg/jdapimin.o lib/mozjpeg/jdarith.o lib/mozjpeg/jdatadst.o lib/mozjpeg/jdatasrc.o lib/mozjpeg/jdcoefct.o lib/mozjpeg/jdhuff.o lib/mozjpeg/jdinput.o lib/mozjpeg/jdmarker.o lib/mozjpeg/jdphuff.o lib/mozjpeg/jdtrans.o lib/mozjpeg/jerror.o lib/mozjpeg/jmemmgr.o lib/mozjpeg/jmemnobs.o lib/mozjpeg/jsimd_none.o lib/mozjpeg/jutils.o
PUGIXML_OBJ     := lib/pugixml/pugixml.o
ZOPFLI_OBJ      := lib/zopfli/hash.o lib/zopfli/squeeze.o lib/zopfli/gzip_container.o lib/zopfli/katajainen.o lib/zopfli/zopfli_lib.o lib/zopfli/cache.o lib/zopfli/zlib_container.o lib/zopfli/util.o lib/zopfli/tree.o lib/zopfli/deflate.o lib/zopfli/blocksplitter.o lib/zopfli/lz77.o
LIBWEBP_OBJ     := $(patsubst %.c,%.o,$(wildcard lib/libwebp/src/*/*.c lib/libwebp/sharpyuv/*.c))
ZOPFLIPNG_OBJ   := lib/zopflipng/lodepng/lodepng.o lib/zopflipng/lodepng/lodepng_util.o lib/zopflipng/zopflipng_lib.o

CFLAGS      += -Wall -Werror -O3 -flto
CPPFLAGS    += -I./lib
# Generate header dependencies (.d files) for our own sources, so that changing a header rebuilds every object that
# includes it. Stale objects linked with LTO otherwise end up with mismatched class layouts.
DEPFLAGS    := -MMD -MP
CXXFLAGS    += $(CFLAGS) -std=c++20 -fno-rtti
LDFLAGS     += -flto

PREFIX ?= /usr/local
BINDIR := $(PREFIX)/bin
INSTALL ?= install

ifeq ($(OS), Windows_NT)
    SYSTEM  := Windows
    LDLIBS  += -lshell32
    CPPFLAGS += -D_CRT_SECURE_NO_WARNINGS
    # Clang on Windows requires lld for LTO. -static links libc++ and libunwind in (MSYS2 CLANG64/CLANGARM64),
    # so the exe needs no DLLs from the toolchain.
    ifneq ($(filter clang%,$(CC)),)
        LDFLAGS += -fuse-ld=lld -static -s
    else
        LDFLAGS += -s -static
    endif
else
    SYSTEM  := $(shell uname -s)
    LDFLAGS += -lpthread
endif

# -lstdc++fs supported only on Linux
ifeq ($(SYSTEM), Linux)
    LDFLAGS += -lstdc++fs
endif

ifeq ($(SYSTEM), Linux)
    # -s is "obsolete" on mac, not supported by lld on Windows
    LDFLAGS += -s -static
endif

ifeq ($(SYSTEM), Windows)
    TARGET := leanify.exe
else
    TARGET := leanify
endif

.PHONY:     leanify asan debug install uninstall clean fuzz

leanify:    $(LEANIFY_OBJ) $(LZMA_OBJ) $(MOZJPEG_OBJ) $(PUGIXML_OBJ) $(ZOPFLI_OBJ) $(ZOPFLIPNG_OBJ) $(LIBWEBP_OBJ)
	$(CXX) $^ $(LDFLAGS) $(LDLIBS) -o $(TARGET)

$(LEANIFY_OBJ): CFLAGS += -Wextra -Wno-unused-parameter -Wno-c++20-extensions
$(LEANIFY_OBJ): CPPFLAGS += $(DEPFLAGS)

$(LZMA_OBJ):    CFLAGS += -Wno-unknown-warning-option -Wno-dangling-pointer

$(ZOPFLI_OBJ):  CFLAGS += -Wno-unused-function

# The quality metric must give the same score everywhere: no fused multiply-add (GCC and Clang may contract a * b + c
# by default on targets that have it).
ssimulacra2.o:  CFLAGS += -ffp-contract=off

# libwebp includes its own headers as "src/..." and "sharpyuv/...". Static linking needs no symbol visibility
# attribute (MinGW does not support it).
LIBWEBP_CPPFLAGS := -I./lib/libwebp -DWEBP_EXTERN=extern
$(LIBWEBP_OBJ) formats/webp.o: CPPFLAGS += $(LIBWEBP_CPPFLAGS)
# Clang targeting MSVC turns on libwebp's SSE4.1 and AVX2 code as MSVC does (chosen at run time from the CPU), but
# compiles it only with the instruction set enabled, as libwebp's own build does.
ifneq ($(findstring msvc,$(shell $(CC) -dumpmachine 2>/dev/null)),)
    LIBWEBP_SIMD := 1
$(filter %_sse41.o,$(LIBWEBP_OBJ)): CFLAGS += -msse4.1
$(filter %_avx2.o,$(LIBWEBP_OBJ)): CFLAGS += -mavx2
endif

asan: CFLAGS += -g -fsanitize=address -fno-omit-frame-pointer
asan: LDFLAGS := -fsanitize=address $(filter-out -s -static,$(LDFLAGS))
asan: leanify

debug: CFLAGS := $(filter-out -O3,$(CFLAGS)) -O0 -g -fno-omit-frame-pointer
debug: LDFLAGS := $(filter-out -s -flto -static,$(LDFLAGS))
debug: CFLAGS := $(filter-out -flto,$(CFLAGS))
debug: leanify

# Fuzz targets (fuzz/README.md): fuzz/build/<engine>/fuzz_<format>, one per format, with objects of their own so
# that they never mix with the release build. Defaults: clang, libFuzzer, ASan + UBSan. FUZZ_ENGINE=replay links a
# driver that only replays files (any compiler, e.g. gcc); OSS-Fuzz would set FUZZ_ENGINE to $(LIB_FUZZING_ENGINE)
# and FUZZ_FLAGS to its own CXXFLAGS.
FUZZ_FORMATS  := leanify pdf webp png jpeg zip gz pe lua ico icns woff dwf gft rdb swf json html vcf mime
FUZZ_FLAGS    ?= -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
FUZZ_ENGINE   ?= -fsanitize=fuzzer
ifeq ($(FUZZ_ENGINE), replay)
    FUZZ_DIR      := fuzz/build/replay
    FUZZ_COVERAGE ?=
    FUZZ_MAIN     := $(FUZZ_DIR)/obj/fuzz/replay_main.o
    FUZZ_LINK     :=
else
    FUZZ_DIR      := fuzz/build/libfuzzer
    FUZZ_COVERAGE ?= -fsanitize=fuzzer-no-link
    FUZZ_MAIN     :=
    FUZZ_LINK     := $(FUZZ_ENGINE)
endif
ifeq ($(SYSTEM), Windows)
    FUZZ_EXE := .exe
else
    FUZZ_LDLIBS := -lpthread
endif
FUZZ_SRC_OBJ  := $(filter-out main.o,$(LEANIFY_OBJ)) $(LZMA_OBJ) $(MOZJPEG_OBJ) $(PUGIXML_OBJ) $(ZOPFLI_OBJ) \
                 $(ZOPFLIPNG_OBJ) $(LIBWEBP_OBJ)
FUZZ_C_OBJ    := $(addprefix $(FUZZ_DIR)/obj/,$(patsubst %.c,%.o,$(wildcard $(FUZZ_SRC_OBJ:.o=.c))))
FUZZ_CC_OBJ   := $(addprefix $(FUZZ_DIR)/obj/,$(patsubst %.cc,%.o,$(wildcard $(FUZZ_SRC_OBJ:.o=.cc))))
FUZZ_CXX_OBJ  := $(addprefix $(FUZZ_DIR)/obj/,$(patsubst %.cpp,%.o,$(wildcard $(FUZZ_SRC_OBJ:.o=.cpp)))) \
                 $(FUZZ_DIR)/obj/fuzz/replay_main.o
FUZZ_OBJ      := $(filter-out %/replay_main.o,$(FUZZ_CXX_OBJ)) $(FUZZ_CC_OBJ) $(FUZZ_C_OBJ)
FUZZ_TARGETS  := $(patsubst %,$(FUZZ_DIR)/fuzz_%$(FUZZ_EXE),$(FUZZ_FORMATS))
FUZZ_HARNESS  := $(patsubst %,$(FUZZ_DIR)/harness_%.o,$(FUZZ_FORMATS))

fuzz: $(FUZZ_TARGETS)

# pe.cpp overlays structs on the file data, which UBSan reports as misaligned reads as soon as a PE file sits at an odd
# offset; the check stays off there until it reads with bytes.h like the other formats.
$(FUZZ_DIR)/obj/formats/pe.o: FUZZ_FLAGS += -fno-sanitize=alignment

# The LZMA SDK (vendored, 2021) calls its match finder through generic function pointers such as void (*)(void *),
# which -fsanitize=function reports on every SWF it compresses. That is its design and works on every ABI; newer SDK
# versions rewrote it. The check stays off for the LZMA objects only.
$(filter $(FUZZ_DIR)/obj/lib/LZMA/%,$(FUZZ_C_OBJ)): FUZZ_FLAGS += -fno-sanitize=function

# The same per-object flags as the release build (CPPFLAGS, so that a FUZZ_FLAGS given on the command line keeps them).
$(addprefix $(FUZZ_DIR)/obj/,$(LIBWEBP_OBJ) formats/webp.o): CPPFLAGS += $(LIBWEBP_CPPFLAGS)
$(FUZZ_DIR)/obj/ssimulacra2.o: CPPFLAGS += -ffp-contract=off
ifdef LIBWEBP_SIMD
$(addprefix $(FUZZ_DIR)/obj/,$(filter %_sse41.o,$(LIBWEBP_OBJ))): CPPFLAGS += -msse4.1
$(addprefix $(FUZZ_DIR)/obj/,$(filter %_avx2.o,$(LIBWEBP_OBJ))): CPPFLAGS += -mavx2
endif

$(FUZZ_TARGETS): $(FUZZ_DIR)/fuzz_%$(FUZZ_EXE): $(FUZZ_DIR)/harness_%.o $(FUZZ_OBJ) $(FUZZ_MAIN)
	$(CXX) $(FUZZ_FLAGS) $(FUZZ_LINK) $^ $(LDLIBS) $(FUZZ_LDLIBS) -o $@

$(FUZZ_HARNESS): $(FUZZ_DIR)/harness_%.o: fuzz/fuzz_leanify.cpp
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(DEPFLAGS) $(FUZZ_FLAGS) $(FUZZ_COVERAGE) -std=c++20 -fno-rtti -DFUZZ_FORMAT=$* -c $< -o $@

$(FUZZ_CXX_OBJ): $(FUZZ_DIR)/obj/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(DEPFLAGS) $(FUZZ_FLAGS) $(FUZZ_COVERAGE) -std=c++20 -fno-rtti -c $< -o $@

$(FUZZ_CC_OBJ): $(FUZZ_DIR)/obj/%.o: %.cc
	@mkdir -p $(@D)
	$(CXX) $(CPPFLAGS) $(FUZZ_FLAGS) $(FUZZ_COVERAGE) -std=c++20 -fno-rtti -c $< -o $@

$(FUZZ_C_OBJ): $(FUZZ_DIR)/obj/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(FUZZ_FLAGS) $(FUZZ_COVERAGE) -c $< -o $@

install: leanify
	mkdir -p $(DESTDIR)$(BINDIR)
	$(INSTALL) -m 755 $(TARGET) $(DESTDIR)$(BINDIR)/leanify

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/leanify

clean:
	rm -f $(LEANIFY_OBJ) $(LEANIFY_OBJ:.o=.d) $(LZMA_OBJ) $(MOZJPEG_OBJ) $(PUGIXML_OBJ) $(ZOPFLI_OBJ) $(ZOPFLIPNG_OBJ) $(LIBWEBP_OBJ) $(TARGET)
	rm -rf fuzz/build

-include $(LEANIFY_OBJ:.o=.d) $(wildcard $(FUZZ_DIR)/*.d $(FUZZ_DIR)/obj/*.d $(FUZZ_DIR)/obj/*/*.d)
