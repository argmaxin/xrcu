#$
#
# SPDX-License-Identifier: LGPL-2.1-or-later
#
# xRCU: a Read-Copy-Update (RCU) implementation based on
# Quiescent Hazard-Based Reclamation (QHBR).
#
# Copyright (C) 2027 Subhadip Roy Chowdhury <mail@argmax.in>
#
# This library is free software; you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License as published by the
# Free Software Foundation; either version 2.1 of the License, or (at your
# option) any later version.
#
# This library is distributed in the hope that it will be useful, but WITHOUT
# ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
# FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License
# for more details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this library; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

include config.mk

.PHONY: all build ppfix gppfix ctag fmt-check default
.PHONY: gfuzz-libfuzzer gtest test gbench bench gfuzz 
.PHONY: fuzz install init gfuzz-std lean4-xrcu-prover  
.PHONY: examples runexamples ghdrfix hdrfix clean fmt

MKFILE_PATH := $(abspath $(lastword $(MAKEFILE_LIST)))
MKFILE_DIR  := $(patsubst %/,%,$(dir $(MKFILE_PATH)))
BUILD_DIR   := $(MKFILE_DIR)/build

FILES := $(shell git -C $(MKFILE_DIR) ls-files '*.c' '*.h' '*.hpp' '*.cxx' '*.cpp')

default: build

all: build gtest gbench gfuzz examples

$(BUILD_DIR):
	$(MKDIR) $@

XRCU_LIB := $(BUILD_DIR)/libxrcu.$(LIB_EXT)

ifneq ($(IS_CLANG_CL),)
LIB_IMPLIB := $(BUILD_DIR)/libxrcu.$(IMP_EXT)

$(XRCU_LIB): $(MKFILE_DIR)/xrcu.c $(MKFILE_DIR)/xrcu.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) /DXRCU_BUILD /LD $< /Fe$@ /link /IMPLIB:$(LIB_IMPLIB) $(LDFLAGS)
else ifneq ($(IS_MINGW),)
LIB_IMPLIB := $(BUILD_DIR)/libxrcu.$(IMP_EXT)

$(XRCU_LIB): $(MKFILE_DIR)/xrcu.c $(MKFILE_DIR)/xrcu.h | $(BUILD_DIR)
	$(CC) -shared -pthread -DXRCU_BUILD $(CFLAGS) $< -o $@ -Wl,--out-implib,$(LIB_IMPLIB) $(LDFLAGS)
	$(STRIP) --strip-unneeded $@
else
$(XRCU_LIB): $(MKFILE_DIR)/xrcu.c $(MKFILE_DIR)/xrcu.h | $(BUILD_DIR)
	$(CC) -shared -pthread -fvisibility=hidden -fPIC $(CFLAGS) $< -o $@ $(LDFLAGS)
	$(STRIP) --strip-unneeded $@
endif

build: $(XRCU_LIB)

install: build
	$(MKDIR) "$(INSTALL_PREFIX)/$(INSTALL_INCDIR)"
	$(MKDIR) "$(INSTALL_PREFIX)/$(INSTALL_LIBDIR)"
	$(INSTALL_DATA) $(MKFILE_DIR)/xrcu.h "$(INSTALL_PREFIX)/$(INSTALL_INCDIR)/xrcu.h"
	$(INSTALL_PROGRAM) $(XRCU_LIB) "$(INSTALL_PREFIX)/$(INSTALL_LIBDIR)/libxrcu.$(LIB_EXT)"

PPFIX := $(BUILD_DIR)/ppfix$(EXE_EXT)
HDRFIX := $(BUILD_DIR)/hdrfix$(EXE_EXT)

$(PPFIX): $(MKFILE_DIR)/util/ppfix.cxx | $(BUILD_DIR)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $< /Fe$@
else
	$(CXX) -o $@ $< $(CXXFLAGS)
endif

$(HDRFIX): $(MKFILE_DIR)/util/hdrfix.cxx | $(BUILD_DIR)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $< /Fe$@
else
	$(CXX) -o $@ $< $(CXXFLAGS)
endif

gppfix: $(PPFIX)

ghdrfix: $(HDRFIX)

ppfix: $(PPFIX)
	for f in $(FILES); do \
		$(PPFIX) -i "$$f"; \
	done

hdrfix: $(HDRFIX)
	$(HDRFIX) $(MKFILE_DIR) > /dev/null

fmt: hdrfix ppfix
	$(CLANG_FORMAT) -i $(FILES)

fmt-check:
	$(CLANG_FORMAT) --dry-run --Werror $(FILES)

ctag:
	git -C $(MKFILE_DIR) ls-files | ctags -L -

include tests/config.mk

TST_OBJECTS := $(addprefix $(BUILD_DIR)/,$(addsuffix .o,$(TST_SOURCES)))
TEST        := $(BUILD_DIR)/test$(EXE_EXT)
STATIC      ?= 0

ifeq ($(STATIC),1)
	STATIC_CC_OBJ := $(BUILD_DIR)/lib_xrcu.o
ifneq ($(IS_CLANG_CL),)
	STATIC_CC_CMD := $(CC) $(CFLAGS) /c $(MKFILE_DIR)/xrcu.c /Fo$(STATIC_CC_OBJ)
else
	STATIC_CC_CMD := $(CC) -o $(STATIC_CC_OBJ) -c $(MKFILE_DIR)/xrcu.c $(CFLAGS)
endif
	SHARED_CC_LIB :=
else
	STATIC_CC_CMD :=
	STATIC_CC_OBJ := 
ifneq ($(IS_CLANG_CL)$(IS_MINGW),)
	SHARED_CC_LIB := $(LIB_IMPLIB)
else
	SHARED_CC_LIB := -L$(BUILD_DIR) -Wl,-rpath,$(BUILD_DIR) -lxrcu
endif
endif

$(BUILD_DIR)/%.cxx.o: $(MKFILE_DIR)/tests/%.cxx | $(BUILD_DIR)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $(TST_FLAGS) /I$(MKFILE_DIR) /c $< /Fo$@
else
	$(CXX) -c $< -o $@ $(CXXFLAGS) $(TST_FLAGS) -I$(MKFILE_DIR)
endif

$(STATIC_CC_OBJ): | $(BUILD_DIR)
	$(STATIC_CC_CMD)

$(TEST): $(TST_OBJECTS) $(STATIC_CC_OBJ) $(XRCU_LIB)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $(TST_FLAGS) $(STATIC_CC_OBJ) $(TST_OBJECTS) $(SHARED_CC_LIB) /Fe$@ /link $(LDFLAGS)
else
	$(CXX) -o $@ $(STATIC_CC_OBJ) $(TST_OBJECTS) $(CXXFLAGS) $(TST_FLAGS) $(LDFLAGS) $(SHARED_CC_LIB)
endif

gtest: tests/config.mk $(TEST)

test: $(TEST)
	$(TEST)

include bench/config.mk

BENCH_OBJECTS := $(addprefix $(BUILD_DIR)/,$(addsuffix .o,$(BENCH_SOURCES)))
BENCH         := $(BUILD_DIR)/bench$(EXE_EXT)

$(BUILD_DIR)/%.cxx.o: $(MKFILE_DIR)/bench/%.cxx | $(BUILD_DIR)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $(BENCH_FLAGS) /I$(MKFILE_DIR) /c $< /Fo$@
else
	$(CXX) -c $< -o $@ $(CXXFLAGS) $(BENCH_FLAGS) -I$(MKFILE_DIR)
endif

$(BENCH): $(BENCH_OBJECTS) $(XRCU_LIB) $(STATIC_CC_OBJ)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $(BENCH_FLAGS) $(BENCH_OBJECTS) $(STATIC_CC_OBJ) $(SHARED_CC_LIB) /Fe$@ /link $(LDFLAGS) $(BENCH_LDFLAGS)
else
	$(CXX) -o $@ $(BENCH_OBJECTS) $(STATIC_CC_OBJ) $(CXXFLAGS) $(BENCH_FLAGS) $(LDFLAGS) \
		$(SHARED_CC_LIB) $(BENCH_LDFLAGS) $(BENCH_FLAGS_EXTRA)
endif

gbench: bench/config.mk $(BENCH)

bench: $(BENCH)
	@$(BENCH)

include fuzz/config.mk

FUZZ_MAIN_OBJECT := $(BUILD_DIR)/$(FUZZ_MAIN).o
FUZZ_OBJECTS     := $(addprefix $(BUILD_DIR)/,$(addsuffix .o,$(FUZZ_TARGETS)))
FUZZ_BINS        := $(addprefix $(BUILD_DIR)/,$(addsuffix $(EXE_EXT),$(FUZZ_TARGETS)))
FUZZ_XRCU_DEP    := $(if $(filter 1,$(STATIC)),$(STATIC_CC_OBJ),$(XRCU_LIB))

$(BUILD_DIR)/%.cxx.o: $(MKFILE_DIR)/fuzz/%.cxx | $(BUILD_DIR)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $(FUZZ_FLAGS) /I$(MKFILE_DIR) /c $< /Fo$@
else
	$(CXX) -c $< -o $@ $(CXXFLAGS) $(FUZZ_FLAGS) -I$(MKFILE_DIR)
endif

$(BUILD_DIR)/$(FUZZ_MAIN).o: $(MKFILE_DIR)/fuzz/$(FUZZ_MAIN) | $(BUILD_DIR)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $(FUZZ_FLAGS) /I$(MKFILE_DIR) /c $< /Fo$@
else
	$(CXX) -c $< -o $@ $(CXXFLAGS) $(FUZZ_FLAGS) -I$(MKFILE_DIR)
endif

$(FUZZ_BINS): $(BUILD_DIR)/%$(EXE_EXT): $(BUILD_DIR)/%.cxx.o $(FUZZ_MAIN_OBJECT) $(FUZZ_XRCU_DEP)
ifneq ($(IS_CLANG_CL),)
	$(CXX) $(CXXFLAGS) $(FUZZ_FLAGS) $(BUILD_DIR)/$*.cxx.o $(FUZZ_MAIN_OBJECT) $(STATIC_CC_OBJ) $(SHARED_CC_LIB) /Fe$@ /link $(LDFLAGS)
else
	$(CXX) -o $@ $(BUILD_DIR)/$*.cxx.o $(FUZZ_MAIN_OBJECT) $(STATIC_CC_OBJ) $(CXXFLAGS) $(FUZZ_FLAGS) $(LDFLAGS) $(SHARED_CC_LIB)
endif

gfuzz-std: $(FUZZ_BINS)

LIBFUZZER_BINS := $(addprefix $(BUILD_DIR)/,$(addsuffix _lf$(EXE_EXT),$(FUZZ_TARGETS)))

$(BUILD_DIR)/xrcu_fuzz.o: $(MKFILE_DIR)/xrcu.c | $(BUILD_DIR)
	$(FUZZ_CC) $(FUZZ_LIBFUZZER_CFLAGS) -c $< -o $@

$(BUILD_DIR)/thrd_tsan_shim.o: $(MKFILE_DIR)/fuzz/thrd_tsan_shim.c | $(BUILD_DIR)
	$(FUZZ_CC) $(FUZZ_LIBFUZZER_CFLAGS) -c $< -o $@

$(LIBFUZZER_BINS): $(BUILD_DIR)/%_lf$(EXE_EXT): $(MKFILE_DIR)/fuzz/%.cxx $(BUILD_DIR)/xrcu_fuzz.o $(BUILD_DIR)/thrd_tsan_shim.o
	$(FUZZ_CXX) $(FUZZ_LIBFUZZER_CXXFLAGS) -I$(MKFILE_DIR) \
		$(BUILD_DIR)/thrd_tsan_shim.o $< $(BUILD_DIR)/xrcu_fuzz.o -o $@

gfuzz-libfuzzer:
ifeq ($(IS_CLANG_CL)$(IS_MINGW),)
	@if command -v $(FUZZ_CC) >/dev/null 2>&1 && \
		command -v $(FUZZ_CXX) >/dev/null 2>&1 && \
		printf '#include <atomic>\nextern "C" int LLVMFuzzerTestOneInput(const unsigned char*, unsigned long){return 0;}\n' | \
		$(FUZZ_CXX) -x c++ $(FUZZ_LIBFUZZER_CXXFLAGS) - -o /dev/null >/dev/null 2>&1; then \
		$(MAKE) FUZZ_CC=$(FUZZ_CC) FUZZ_CXX=$(FUZZ_CXX) $(LIBFUZZER_BINS); \
	fi
endif

gfuzz: gfuzz-std gfuzz-libfuzzer

fuzz: gfuzz | $(BUILD_DIR)
	@set -e; for t in $(FUZZ_TARGETS); do \
		"$(BUILD_DIR)/$$t$(EXE_EXT)" $(FUZZ_ITERS); \
	done
ifeq ($(IS_CLANG_CL)$(IS_MINGW),)
	@for t in $(FUZZ_TARGETS); do \
		if [ -f "$(BUILD_DIR)/$${t}_lf$(EXE_EXT)" ]; then \
			$(MKDIR) "$(BUILD_DIR)/corpus/$${t}" && \
			TSAN_OPTIONS="halt_on_error=1:handle_int=0" \
				"$(BUILD_DIR)/$${t}_lf$(EXE_EXT)" \
				"$(BUILD_DIR)/corpus/$${t}" \
				-max_total_time=$(FUZZ_TIME) \
				-artifact_prefix="$(BUILD_DIR)/corpus/$${t}/" \
				|| true; \
		fi; \
	done
endif

lean4-xrcu-prover:
	lean verify/xrcu.lean

init: gppfix build gtest gbench gfuzz

include examples/config.mk

EXAMPLE_BINS := $(addprefix $(BUILD_DIR)/,$(addsuffix $(EXE_EXT),$(EXAMPLE_BINS)))

$(BUILD_DIR)/examples: | $(BUILD_DIR)
	$(MKDIR) $@

$(BUILD_DIR)/examples/%$(EXE_EXT): $(MKFILE_DIR)/examples/%.c $(MKFILE_DIR)/xrcu.h $(XRCU_LIB) | $(BUILD_DIR)/examples
ifneq ($(IS_CLANG_CL),)
	$(CC) $(CFLAGS) /I$(MKFILE_DIR) $< $(LIB_IMPLIB) /Fe$@ /link $(LDFLAGS)
else ifneq ($(IS_MINGW),)
	$(CC) $(CFLAGS) -I$(MKFILE_DIR) $< $(LIB_IMPLIB) -o $@ $(LDFLAGS)
else
	$(CC) $(CFLAGS) -I$(MKFILE_DIR) $< -o $@ $(LDFLAGS) -L$(BUILD_DIR) -Wl,-rpath,$(BUILD_DIR) -lxrcu
endif

examples: $(EXAMPLE_BINS)

runexamples: examples
ifneq ($(IS_CLANG_CL)$(IS_MINGW),)
	@set -e; cp $(XRCU_LIB) $(BUILD_DIR)/examples/; for i in $(EXAMPLE_BINS); do "$$i"; done
else
	@set -e; for i in $(EXAMPLE_BINS); do "$$i"; done
endif

# Docs get its own phony ;)
.PHONY: docs
docs: $(MKFILE_DIR)/Doxyfile $(MKFILE_DIR)/xrcu.h $(MKFILE_DIR)/README.md | $(BUILD_DIR)
	$(DOXYGEN) $(MKFILE_DIR)/Doxyfile

clean:
	rm -rf "$(BUILD_DIR)" "$(MKFILE_DIR)/tags"
