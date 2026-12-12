// Verifies the "no heap allocation after warm-up" claim by counting calls to
// operator new while the hot paths run.
#include "ob/alloc_counter.hpp"  // must come first: defines operator new

#include <vector>

#include "minitest.hpp"
#include "ob/feed.hpp"
#include "ob/order_flow.hpp"
#include "ob/replay.hpp"

using namespace ob;

TEST(replay_does_not_allocate_after_books_exist) {
  Market::Config mc{{kFeedTick, kFeedMaxTicks, kFeedPoolPerSymbol}, 4 * kFeedPoolPerSymbol};
  Market market(mc);
  // Warm-up: a feed with no book messages creates every symbol's book.
  FeedConfig fc{.seed = 5, .messages = 0, .symbols = 4};
  const auto warm = generate_feed(fc);
  replay_single(warm.data(), warm.size(), market);
  CHECK_EQ(market.symbol_count(), 4u);

  fc.messages = 300'000;
  const auto feed = generate_feed(fc);
  const std::size_t before = alloc_counter::count();
  const ReplayStats st = replay_single(feed.data(), feed.size(), market);
  const std::size_t allocs = alloc_counter::count() - before;
  CHECK_EQ(allocs, 0u);
  CHECK_EQ(st.rejected, 0u);
  CHECK(st.applied > 300'000);
}

TEST(matching_does_not_allocate) {
  const OrderBook::Config cfg{.tick = 1, .max_ticks = 4096, .max_orders = 1 << 16};
  MatchingEngine e(cfg);
  OrderFlow flow(9, cfg.tick, cfg.max_ticks);
  std::vector<Request> reqs;
  reqs.reserve(200'000);
  for (int i = 0; i < 200'000; ++i) reqs.push_back(flow.next(0));
  std::uint64_t trades = 0;
  const std::size_t before = alloc_counter::count();
  for (const Request& r : reqs) {
    if (r.kind == Request::Kind::Submit) e.submit(r.order, [&](const Trade&) { ++trades; });
    else e.cancel(r.cancel_id);
  }
  CHECK_EQ(alloc_counter::count() - before, 0u);
  CHECK(trades > 0);
}

MINITEST_MAIN()
