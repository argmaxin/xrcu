FUZZ_TARGETS            := fuzz_api fuzz_concurrent
FUZZ_MAIN               := fuzz_standalone_main.cxx
FUZZ_FLAGS              ?= -O2 -pthread
FUZZ_ITERS              ?= 10000
FUZZ_LIBFUZZER_CFLAGS   ?= -std=c11 -O1 -g -fsanitize=fuzzer-no-link,thread,undefined -pthread
FUZZ_LIBFUZZER_CXXFLAGS ?= -std=c++20 -O1 -g -fsanitize=fuzzer,thread,undefined -pthread
FUZZ_TIME               ?= 300
