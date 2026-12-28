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

FUZZ_TARGETS            := fuzz_api fuzz_concurrent
FUZZ_MAIN               := fuzz_standalone_main.cxx
FUZZ_FLAGS              ?= -O2 -pthread
FUZZ_ITERS              ?= 10000
FUZZ_LIBFUZZER_CFLAGS   ?= -std=c11 -O1 -g -fsanitize=fuzzer-no-link,thread,undefined -pthread
FUZZ_LIBFUZZER_CXXFLAGS ?= -std=c++20 -O1 -g -fsanitize=fuzzer,thread,undefined -pthread
ifeq ($(STATIC),)
FUZZ_LIBFUZZER_CFLAGS	+= -static
FUZZ_LIBFUZZER_CXXFLAGS	+= -static
endif
FUZZ_TIME               ?= 300
