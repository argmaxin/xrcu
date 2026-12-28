CC=riscv64-unknown-linux-musl-gcc \
CXX=riscv64-unknown-linux-musl-g++ \
ARCH_FLAG=rv64imafdc \
CCLD=bfd \
STRIP=echo \
TST_FLAGS="-static" \
BENCH_FLAGS_EXTRA="-static" \
LDFLAGS= \
BENCH_NO_LIBURCU=1 \
STATIC=1 \
make gbench gtest gfuzz-std build -j$(nproc)
