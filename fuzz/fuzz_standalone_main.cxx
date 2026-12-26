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
