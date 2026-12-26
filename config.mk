CC              ?= clang
CXX             ?= clang++
FUZZ_CC         ?= clang
FUZZ_CXX        ?= clang++
CLANG_FORMAT    ?= clang-format
LDCONFIG        ?= ldconfig
MKDIR           ?= mkdir -p
INSTALL         ?= install
STRIP           ?= strip
ARCH_FLAG       ?= native

IS_CLANG_CL := $(findstring clang-cl,$(notdir $(CC)))
IS_MINGW    := $(if $(IS_CLANG_CL),,$(findstring mingw,$(shell $(CC) -dumpmachine 2>/dev/null)))
IS_FREEBSD  := $(if $(IS_CLANG_CL),,$(findstring freebsd,$(shell $(CC) -dumpmachine 2>/dev/null)))

ifneq ($(IS_FREEBSD),)
CCLD            ?= lld
else
CCLD            ?= mold
endif

ifneq ($(IS_CLANG_CL),)
LIB_EXT         ?= dll
IMP_EXT         ?= lib
EXE_EXT         ?= .exe

OPTFLAGS        ?= /O2
DIAGFLAGS       ?= /W4
FEATFLAGS       ?= /MD /nologo

CFLAGS          ?= /std:c11 \
                   $(OPTFLAGS) \
                   $(DIAGFLAGS) \
                   $(FEATFLAGS) \
                   $(BFLAGS)

CXXFLAGS        ?= /std:c++20 \
                   /EHsc \
                   $(OPTFLAGS) \
                   $(DIAGFLAGS) \
                   $(FEATFLAGS) \
                   $(BFLAGS)

LDFLAGS         ?=
else
ifneq ($(IS_MINGW),)
LIB_EXT         ?= dll
IMP_EXT         ?= dll.a
EXE_EXT         ?= .exe

FEATFLAGS       ?= -fstack-protector-strong \
                   -ftree-vectorize

LDFLAGS         ?= -Wl,-O1 \
                   -Wl,--as-needed
else
LIB_EXT         ?= so
IMP_EXT         ?=
EXE_EXT         ?=

FEATFLAGS       ?= -fstack-protector-strong \
                   -ftree-vectorize \
                   -fuse-ld=$(CCLD)

LDFLAGS         ?= -Wl,-O1 \
                   -Wl,--as-needed \
                   -Wl,-z,pack-relative-relocs \
                   -Wl,-z,now,-z,relro \
                   -Wl,--no-as-needed \
                   -Wl,--as-needed

ifneq ($(IS_FREEBSD),)
LDFLAGS         += -lstdthreads
endif
endif

OPTFLAGS        ?= -O2 \
                   -march=$(ARCH_FLAG)

DIAGFLAGS       ?= -Wall \
                   -Wextra \
                   -Wpedantic \
                   -Wshadow \
                   -Wformat=2

ifneq ($(findstring gcc,$(notdir $(CC))),)
DIAGFLAGS       += -Werror=odr
endif

CFLAGS          ?= -std=c11 \
                   -MMD \
                   -MP \
                   -pthread \
                   $(OPTFLAGS) \
                   $(DIAGFLAGS) \
                   $(FEATFLAGS) \
                   $(BFLAGS)

CXXFLAGS        ?= -std=c++20 \
                   $(OPTFLAGS) \
                   $(DIAGFLAGS) \
                   $(FEATFLAGS) \
                   $(BFLAGS)
endif

INSTALL_PROGRAM ?= $(INSTALL) -m 0755
INSTALL_DATA    ?= $(INSTALL) -m 0644
INSTALL_PREFIX  ?= /usr
INSTALL_LIBDIR  ?= lib64
INSTALL_INCDIR  ?= include
