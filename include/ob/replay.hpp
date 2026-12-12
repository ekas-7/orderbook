// Replay an ITCH byte stream into a Market, either on one thread or through
// the two-thread pipeline: parser thread -> SpscQueue -> book thread.
#pragma once

#include <cstddef>
#include <cstdint>

#include "ob/market.hpp"

namespace ob {

struct ReplayStats {
  std::uint64_t frames = 0;     // frames consumed from the stream
  std::uint64_t applied = 0;    // book messages the Market accepted
  std::uint64_t rejected = 0;   // book messages the Market refused (bad ref, qty, price, ...)
  std::uint64_t skipped = 0;    // valid frames of types we do not model
  std::uint64_t malformed = 0;  // frames with intact framing but invalid payload
  bool truncated = false;       // the stream ended in the middle of a frame
  std::uint64_t by_status[static_cast<int>(Status::kCount)] = {};
};

ReplayStats replay_single(const std::uint8_t* data, std::size_t size, Market& market);

// Parser runs on its own thread; the calling thread applies messages to the market.
ReplayStats replay_pipeline(const std::uint8_t* data, std::size_t size, Market& market,
                            std::size_t queue_capacity = 1 << 14);

}  // namespace ob
