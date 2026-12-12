// Parser and Market robustness: truncated and randomly corrupted streams must
// never crash, read out of bounds (AddressSanitizer checks, because every
// input is an exact-size heap copy), or trip undefined behaviour.
#include <vector>

#include "minitest.hpp"
#include "ob/feed.hpp"
#include "ob/replay.hpp"
#include "ob/rng.hpp"

using namespace ob;

namespace {

Market::Config market_cfg() {
  return {{kFeedTick, kFeedMaxTicks, 4096}, 4 * 4096};
}

// Parses and applies everything in `bytes`; returns the number of frames seen.
std::uint64_t consume(const std::vector<std::uint8_t>& bytes) {
  Market m(market_cfg());
  const ReplayStats st = replay_single(bytes.data(), bytes.size(), m);
  // Walking the accounting: every frame is classified exactly once.
  CHECK_EQ(st.frames, st.applied + st.rejected + st.skipped + st.malformed);
  return st.frames;
}

}  // namespace

TEST(truncation_at_every_byte_of_a_small_stream) {
  const FeedConfig c{.seed = 1, .messages = 60, .symbols = 2};
  const auto feed = generate_feed(c);
  for (std::size_t n = 0; n <= feed.size(); ++n) {
    const std::vector<std::uint8_t> prefix(feed.begin(), feed.begin() + static_cast<std::ptrdiff_t>(n));
    Market m(market_cfg());
    const ReplayStats st = replay_single(prefix.data(), prefix.size(), m);
    CHECK_EQ(st.malformed, 0u);  // a clean prefix is never "malformed", only possibly truncated
    CHECK_EQ(st.rejected, 0u);
    if (n == feed.size()) CHECK(!st.truncated);
  }
}

TEST(parse_frame_never_overreads_at_any_prefix) {
  const FeedConfig c{.seed = 2, .messages = 400, .symbols = 2};
  const auto feed = generate_feed(c);
  // Walk to each frame start, then offer every shorter prefix of that frame.
  std::size_t pos = 0;
  itch::Message msg;
  while (pos < feed.size()) {
    const itch::Frame f = itch::parse_frame(feed.data() + pos, feed.size() - pos, msg);
    REQUIRE(f.consumed > 0);
    for (std::size_t n = 0; n < f.consumed; ++n) {
      const std::vector<std::uint8_t> cut(feed.begin() + static_cast<std::ptrdiff_t>(pos),
                                          feed.begin() + static_cast<std::ptrdiff_t>(pos + n));
      itch::Message tmp;
      CHECK(itch::parse_frame(cut.data(), cut.size(), tmp).status == itch::ParseStatus::Truncated);
    }
    pos += f.consumed;
  }
}

TEST(random_byte_corruption) {
  const FeedConfig c{.seed = 3, .messages = 5000, .symbols = 3};
  const auto clean = generate_feed(c);
  for (std::uint64_t seed = 1; seed <= 300; ++seed) {
    Rng rng(seed);
    std::vector<std::uint8_t> bytes = clean;  // exact-size heap copy
    const unsigned flips = 1 + static_cast<unsigned>(rng.below(40));
    for (unsigned i = 0; i < flips; ++i) bytes[rng.below(bytes.size())] = static_cast<std::uint8_t>(rng.next());
    if (rng.chance(30)) bytes.resize(rng.below(bytes.size()));  // plus a random truncation
    bytes.shrink_to_fit();
    consume(bytes);
  }
}

TEST(pure_garbage) {
  for (std::uint64_t seed = 1; seed <= 300; ++seed) {
    Rng rng(seed * 7919);
    std::vector<std::uint8_t> bytes(rng.below(4096));
    for (auto& b : bytes) b = static_cast<std::uint8_t>(rng.next());
    bytes.shrink_to_fit();
    consume(bytes);
  }
}

TEST(garbage_with_plausible_framing) {
  // Frames whose length is right for a known type but whose contents are random:
  // exercises the Market with wild refs, quantities, prices and locates.
  const std::size_t lens[] = {39, 36, 40, 31, 36, 23, 19, 35};
  const char types[] = {'R', 'A', 'F', 'E', 'C', 'X', 'D', 'U'};
  for (std::uint64_t seed = 1; seed <= 100; ++seed) {
    Rng rng(seed);
    std::vector<std::uint8_t> bytes;
    for (int i = 0; i < 2000; ++i) {
      const std::size_t k = rng.below(8);
      std::vector<std::uint8_t> frame(2 + lens[k]);
      for (auto& b : frame) b = static_cast<std::uint8_t>(rng.next());
      frame[0] = 0;
      frame[1] = static_cast<std::uint8_t>(lens[k]);
      frame[2] = static_cast<std::uint8_t>(types[k]);
      if (k >= 1 && k <= 2) frame[2 + 19] = rng.chance(50) ? 'B' : 'S';
      if (rng.chance(70)) frame[2 + 1] = 0;  // keep locate small so books actually get hit
      bytes.insert(bytes.end(), frame.begin(), frame.end());
    }
    bytes.shrink_to_fit();
    consume(bytes);
  }
}

MINITEST_MAIN()
