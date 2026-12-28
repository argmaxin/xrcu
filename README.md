# [xRCU](https://git.argmax.in/xrcu)

[![CI](https://git.argmax.in/xrcu/actions/workflows/ci.yml/badge.svg)](https://git.argmax.in/xrcu/actions/workflows/ci.yml)
[![License: LGPL-2.1](https://img.shields.io/badge/License-LGPL--2.1--or--later-blue.svg)](LICENSE.md)
[![C11](https://img.shields.io/badge/C-11-informational.svg)](xrcu.c)
[![Lean 4](https://img.shields.io/badge/Verified-Lean%204-brightgreen.svg)](verify/xrcu.lean)

## About

xRCU is a C11 Read-Copy-Update library implementing Quiescent Hazard-Based Reclamation. It combines quiescent-state grace periods with hazard pointers and batched slab reclamation, backed by formal proofs in Lean 4.

* Standard C11 atomics and threads.
* Quiescent-state tracking for fast read paths alongside hazard pointers for longer-lived references.
* Multi-monitor background reclamation with batched retirement, custom allocator support, and backpressure.
* Multiple instance support per process. 
* Supports Linux, Windows, and FreeBSD. 

## Usage

```bash
make build                          # for only the library
make all                            # optional, build everything
make test fuzz bench runexamples    # testing, fuzzing, benchmarking, run examples
make lean4-xrcu-prover              # formal verification
```

### Functions

* Lifecycle: `xrcu_create`, `xrcu_destroy`
* Registration: `xrcu_register`, `xrcu_unregister`
* Quiescent states: `xrcu_qs`, `xrcu_offline`, `xrcu_online`, `xrcu_flush`
* Retirement: `xrcu_retire`, `xrcu_retire_bulk`
* Hazard pointers: `xrcu_pin`, `xrcu_unpin`
* Accounting: `xrcu_reclaimed`

### Example

This showcases the API of xRCU:


```c
#include "xrcu.h"
#include <stdlib.h>

static void reclaim_obj(void* p)
{
    free(p);
}

int main(void)
{
    xrcu_t* r = xrcu_create(0, NULL);
    xrcu_register(r);

    void* p = malloc(64);
    xrcu_pin(r, 0, p);
    xrcu_qs(r);
    xrcu_unpin(r, 0);

    xrcu_retire(r, p, reclaim_obj);
    xrcu_qs(r);

    xrcu_unregister(r);
    xrcu_destroy(r);
    return 0;
}
```

See `examples/` and documentation for more details and concrete examples.

## Documentation

Refer to doxygen page [here](https://xrcu.argmax.in/xrcu) and `xrcu.h` for more details.

## Portability & Limitations

* Compilers: Clang or GCC with C11 `<stdatomic.h>`, `<threads.h>`, and GNU builtins. MSVC `cl.exe` is rejected; use Clang/GCC with MinGW/Cygwin or `clang-cl` on Windows.
* OS support: Linux (v4.14+) & FreeBSD (v14.1+) (`membarrier`), and Windows (`FlushProcessWriteBuffers`). Rest are unsupported.
* Lean 4 proves the abstract protocol, algorithms and ordering model (RC11).
* Primary testing has been on Linux x86-64 (UMA).
* Hardware testing on Linux (5.10.4, `rv64imafdc`) has been done for RV64 (`MilkV Duo256M`).
* Tests in GitHub CI for Windows (Clang-cl + UCRT / GCC + MinGW) and Linux aarm64 have been done. 
* NUMA testing in particular is sparse/untested as I lack the necessary hardware, though should work. Contributions with NUMA hardware testing are much appreciated.

## Contribution

Contributions, bug reports, and platform test results are welcome.

Before opening a pull request:
1. Run `make fmt` (or verify with `make fmt-check`).
2. Ensure `make test`, `make runexamples`, and `make lean4-xrcu-prover` pass cleanly.
3. For security, memory-safety, or concurrency soundness issues, please report privately as described in [SECURITY.md](SECURITY.md).
