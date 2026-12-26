#include "test_harness.hpp"

#include <chrono>
#include <iostream>
#include <string>

int
main(int argc, char** argv)
{
    std::string filter = (argc > 1) ? argv[1] : "";
    size_t ran = 0;

    for (auto const& tc : xrcu_test::registry()) {
        if (!filter.empty() && tc.name.find(filter) == std::string::npos) {
            continue;
        }
        auto t0 = std::chrono::steady_clock::now();
        tc.fn();
        auto t1 = std::chrono::steady_clock::now();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0)
                      .count();
        std::cout << "[PASS] " << tc.name << " (" << ms << " ms)\n";
        ++ran;
    }

    std::cout << "All " << ran << " test(s) passed.\n";
    return 0;
}
