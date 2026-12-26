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
