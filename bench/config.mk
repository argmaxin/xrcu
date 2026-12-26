ifneq ($(IS_CLANG_CL),)
BENCH_NO_LIBURCU ?= 1
else
BENCH_NO_LIBURCU ?= 0
endif

ifneq ($(BENCH_NO_LIBURCU),1)
    URCU_CFLAGS   ?= $(shell pkg-config --cflags liburcu liburcu-qsbr liburcu-bp 2>/dev/null) -I/usr/include/urcu
    BENCH_LDFLAGS ?= $(shell pkg-config --libs liburcu liburcu-qsbr liburcu-bp 2>/dev/null) -lurcu-mb
    URCU_HAVE_DEF ?= $(if $(strip $(shell pkg-config --exists liburcu 2>/dev/null && echo yes)),-DXRCU_HAVE_LIBURCU,)
else
    URCU_CFLAGS   ?=
    BENCH_LDFLAGS ?=
    URCU_HAVE_DEF ?=
endif

ifneq ($(IS_CLANG_CL),)
    BENCH_FLAGS := /O2 /I$(MKFILE_DIR)/bench/ $(URCU_CFLAGS) $(URCU_HAVE_DEF)
else
    BENCH_FLAGS := -O3 -pthread -I$(MKFILE_DIR)/bench/ $(URCU_CFLAGS) $(URCU_HAVE_DEF)
endif

BENCH_FLAGS_EXTRA ?=
BENCH_SOURCES := bench_main.cxx \
        bench_retire.cxx \
        bench_read_qs.cxx \
        bench_workloads.cxx \
        bench_soak.cxx \
        bench_urcu_memb.cxx \
        bench_urcu_qsbr.cxx \
        bench_xrcu.cxx \
        bench_urcu_bp.cxx
