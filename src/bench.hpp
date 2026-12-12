#pragma once
#include <cstdint>

namespace ob {
// Runs every benchmark `runs` times on a feed/flow of `messages` operations and prints the results.
int run_bench(std::uint64_t messages, std::uint64_t seed, unsigned runs);
}  // namespace ob
