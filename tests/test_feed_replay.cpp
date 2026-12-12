// Feed generator determinism and end-to-end replay correctness.
#include <map>
#include <unordered_map>

#include "minitest.hpp"
#include "ob/feed.hpp"
#include "ob/replay.hpp"
#include "reference_book.hpp"

using namespace ob;

namespace {
Market::Config market_cfg(unsigned symbols) {
  return {{kFeedTick, kFeedMaxTicks, kFeedPoolPerSymbol}, symbols * kFeedPoolPerSymbol};
}
}  // namespace

TEST(same_seed_same_bytes_different_seed_different_bytes) {
  FeedConfig c{.seed = 42, .messages = 20'000, .symbols = 3};
  const auto a = generate_feed(c);
  const auto b = generate_feed(c);
  CHECK(a == b);
  c.seed = 43;
  CHECK(generate_feed(c) != a);
}

TEST(generated_feed_is_fully_valid) {
  FeedConfig c{.seed = 7, .messages = 200'000, .symbols = 5};
  const auto feed = generate_feed(c);
  Market m(market_cfg(c.symbols));
  const ReplayStats st = replay_single(feed.data(), feed.size(), m);
  CHECK(!st.truncated);
  CHECK_EQ(st.malformed, 0u);
  CHECK_EQ(st.rejected, 0u);
  CHECK_EQ(st.skipped, 2u);  // the opening and closing System Event
  CHECK_EQ(st.frames, c.messages + c.symbols + 2);
  CHECK_EQ(m.symbol_count(), 5u);
}

TEST(single_and_pipeline_replay_agree) {
  FeedConfig c{.seed = 11, .messages = 300'000, .symbols = 6};
  const auto feed = generate_feed(c);
  Market a(market_cfg(c.symbols)), b(market_cfg(c.symbols));
  const ReplayStats sa = replay_single(feed.data(), feed.size(), a);
  const ReplayStats sb = replay_pipeline(feed.data(), feed.size(), b, 256);  // small queue: lots of back-pressure
  CHECK_EQ(sa.frames, sb.frames);
  CHECK_EQ(sa.applied, sb.applied);
  CHECK_EQ(sb.rejected, 0u);
  CHECK_EQ(a.checksum(), b.checksum());
  CHECK_EQ(a.live_orders(), b.live_orders());
}

// Independent model of the whole market built from reference::Book.
TEST(market_matches_reference_model) {
  FeedConfig c{.seed = 99, .messages = 300'000, .symbols = 4};
  const auto feed = generate_feed(c);
  Market m(market_cfg(c.symbols));
  replay_single(feed.data(), feed.size(), m);

  const OrderBook::Config bc{kFeedTick, kFeedMaxTicks, kFeedPoolPerSymbol};
  std::map<std::uint16_t, reference::Book> books;
  std::unordered_map<Ref, std::uint16_t> where;
  std::size_t pos = 0;
  itch::Message msg;
  while (pos < feed.size()) {
    const itch::Frame f = itch::parse_frame(feed.data() + pos, feed.size() - pos, msg);
    REQUIRE(f.status != itch::ParseStatus::Truncated && f.status != itch::ParseStatus::Malformed);
    pos += f.consumed;
    if (f.status != itch::ParseStatus::Ok) continue;
    switch (msg.type) {
      case 'R': books.emplace(msg.locate, reference::Book(bc)); break;
      case 'A': case 'F':
        CHECK(books.at(msg.locate).add(msg.ref, msg.side, msg.shares, msg.price) == Status::Ok);
        where[msg.ref] = msg.locate;
        break;
      case 'E': case 'C': {
        const Status s = books.at(where.at(msg.ref)).execute(msg.ref, msg.shares);
        if (s == Status::Removed) where.erase(msg.ref);
        break;
      }
      case 'X': books.at(where.at(msg.ref)).cancel(msg.ref, msg.shares); break;
      case 'D': books.at(where.at(msg.ref)).remove(msg.ref); where.erase(msg.ref); break;
      case 'U': {
        const std::uint16_t loc = where.at(msg.ref);
        CHECK(books.at(loc).replace(msg.ref, msg.new_ref, msg.shares, msg.price) == Status::Ok);
        where.erase(msg.ref);
        where[msg.new_ref] = loc;
        break;
      }
      default: break;
    }
  }
  CHECK_EQ(m.live_orders(), where.size());
  for (auto& [locate, ref_book] : books) {
    const OrderBook* real = m.book(locate);
    REQUIRE(real != nullptr);
    for (Side s : {Side::Buy, Side::Sell}) CHECK(reference::dump(*real, s) == ref_book.dump(s));
  }
}

TEST(file_roundtrip) {
  const FeedConfig c{.seed = 3, .messages = 1000, .symbols = 2};
  const auto feed = generate_feed(c);
  const std::string path = "test_feed_roundtrip.itch";
  CHECK(write_file(path, feed));
  std::vector<std::uint8_t> back;
  CHECK(read_file(path, back));
  CHECK(back == feed);
  std::remove(path.c_str());
  CHECK(!read_file("/nonexistent/dir/file", back));
}

MINITEST_MAIN()
