// Seeded, deterministic synthetic ITCH feed generator.
//
// The output is a valid length-prefixed ITCH stream: System Event, one Stock
// Directory per symbol, then `messages` book messages (A, F, E, C, X, D, U),
// then a closing System Event. The generator tracks every live order itself,
// so every E/C/X/D/U refers to an order that exists with enough shares left:
// replaying a generated file produces zero rejections.
//
// It is NOT a model of a real market. Orders are placed at random distances
// from a random-walking mid, and executions and cancels hit random live
// orders rather than the front of the queue.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ob {

struct FeedConfig {
  std::uint64_t seed = 1;
  std::uint64_t messages = 1'000'000;  // book-affecting messages (excludes R and S)
  unsigned symbols = 8;
  unsigned max_live_per_symbol = 16384;  // keeps each book's working set bounded
};

// The Market::Config a replay of a generated feed should use.
inline constexpr std::uint32_t kFeedTick = 100;          // $0.01 in ITCH's 4-decimal units
inline constexpr std::uint32_t kFeedMaxTicks = 65536;    // prices up to $655.35
inline constexpr std::uint32_t kFeedPoolPerSymbol = 1u << 15;

std::vector<std::uint8_t> generate_feed(const FeedConfig& cfg);
bool write_file(const std::string& path, const std::vector<std::uint8_t>& data);
bool read_file(const std::string& path, std::vector<std::uint8_t>& data);

}  // namespace ob
