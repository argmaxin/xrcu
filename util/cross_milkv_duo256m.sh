CC=riscv64-unknown-linux-musl-gcc \
CXX=riscv64-unknown-linux-musl-g++ \
ARCH_FLAG="rv64gc_zfh_xtheadba_xtheadbb_xtheadbs_xtheadcmo_xtheadcondmov_xtheadfmemidx_xtheadfmv_xtheadint_xtheadmac_xtheadmemidx_xtheadmempair_xtheadsync_xtheadvector -mabi=lp64d -mcpu=thead-c906" \
CCLD=bfd \
STRIP=echo \
TST_FLAGS="-static" \
BENCH_FLAGS_EXTRA="-static" \
LDFLAGS= \
BENCH_NO_LIBURCU=1 \
STATIC=1 \
make gbench gtest gfuzz-std build -j$(nproc)
