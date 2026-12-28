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

LDFLAGS			?= 

ifneq ($(IS_FREEBSD),)
LDFLAGS         += -lstdthreads
endif

LDFLAGS         += -Wl,-O1 \
                   -Wl,--as-needed \
                   -Wl,-z,pack-relative-relocs \
                   -Wl,-z,now,-z,relro \
                   -Wl,--no-as-needed \
                   -Wl,--as-needed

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
				   -pthread \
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

DOXYGEN ?= doxygen
