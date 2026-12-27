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

ifneq ($(IS_CLANG_CL)$(IS_MINGW),)
TST_FLAGS ?=
else
TST_FLAGS ?= -fsanitize=address,undefined
endif

TST_SOURCES := main.cxx \
        test_hazard.cxx \
        test_lifecycle.cxx \
        test_offline_online.cxx \
        test_reclaim.cxx \
        test_stress.cxx \
        test_edge_cases.cxx \
        test_hazard_advanced.cxx \
        test_allocator_and_oom.cxx \
        test_gp_and_states.cxx \
        test_extras.cxx \
        test_concurrency_patterns.cxx
