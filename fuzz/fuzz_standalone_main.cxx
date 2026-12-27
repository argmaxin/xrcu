/*$
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * xRCU: a Read-Copy-Update (RCU) implementation based on
 * Quiescent Hazard-Based Reclamation (QHBR).
 *
 * Copyright (C) 2027 Subhadip Roy Chowdhury <mail@argmax.in>
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by the
 * Free Software Foundation; either version 2.1 of the License, or (at your
 * option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License
 * for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(uint8_t const* data, size_t size);

int
main(int argc, char** argv)
{
    uint64_t iters = (argc > 1) ? std::strtoull(argv[1], nullptr, 10) : 2000u;
    uint64_t seed = (argc > 2) ? std::strtoull(argv[2], nullptr, 10)
                               : 0x123456789abcdef0ull;

    std::mt19937_64 rng(seed);
    std::uniform_int_distribution<size_t> len_dist(2, 256);
    std::uniform_int_distribution<uint32_t> byte_dist(0, 255);

    std::vector<uint8_t> buf;
    for (uint64_t i = 0; i < iters; ++i) {
        size_t len = len_dist(rng);
        buf.resize(len);
        for (size_t j = 0; j < len; ++j) {
            buf[j] = static_cast<uint8_t>(byte_dist(rng));
        }
        LLVMFuzzerTestOneInput(buf.data(), buf.size());
    }

    std::cout << "Standalone fuzz completed: " << iters
              << " iterations (seed=" << seed << ").\n";
    return 0;
}
