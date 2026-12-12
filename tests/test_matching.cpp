#include <vector>

#include "minitest.hpp"
#include "ob/matching_engine.hpp"

using namespace ob;

namespace {
OrderBook::Config cfg() { return {.tick = 1, .max_ticks = 1000, .max_orders = 64}; }
struct Collect {
  std::vector<Trade>* v;
  void operator()(const Trade& t) const { v->push_back(t); }
};
SubmitResult go(MatchingEngine& e, std::vector<Trade>& out, Ref id, Side s, OrderType t, Qty q, Price p) {
  return e.submit(NewOrder{id, s, t, q, p}, Collect{&out});
}
}  // namespace

TEST(limit_rests_when_not_crossing) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  auto r = go(e, tr, 1, Side::Buy, OrderType::Limit, 10, 100);
  CHECK(r.status == Status::Ok);
  CHECK_EQ(r.filled, 0u);
  CHECK_EQ(r.resting, 10u);
  CHECK(tr.empty());
  go(e, tr, 2, Side::Sell, OrderType::Limit, 10, 101);
  CHECK(tr.empty());
  CHECK_EQ(e.book().order_count(), 2u);
}

TEST(full_fill_at_maker_price) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  go(e, tr, 1, Side::Sell, OrderType::Limit, 10, 100);
  auto r = go(e, tr, 2, Side::Buy, OrderType::Limit, 10, 105);  // willing to pay more
  CHECK_EQ(r.filled, 10u);
  CHECK_EQ(r.resting, 0u);
  REQUIRE(tr.size() == 1);
  CHECK(tr[0] == (Trade{2, 1, 100, 10, Side::Buy}));  // trades at the maker's 100, not 105
  CHECK_EQ(e.book().order_count(), 0u);
}

TEST(partial_fill_then_rest) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  go(e, tr, 1, Side::Sell, OrderType::Limit, 4, 100);
  auto r = go(e, tr, 2, Side::Buy, OrderType::Limit, 10, 100);
  CHECK_EQ(r.filled, 4u);
  CHECK_EQ(r.resting, 6u);
  Price p = 0;
  CHECK(e.book().best_bid(p));
  CHECK_EQ(p, 100u);
  CHECK(!e.book().best_ask(p));
}

TEST(sweeps_levels_best_price_first_then_time) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  go(e, tr, 1, Side::Sell, OrderType::Limit, 5, 102);
  go(e, tr, 2, Side::Sell, OrderType::Limit, 5, 100);
  go(e, tr, 3, Side::Sell, OrderType::Limit, 5, 100);  // same price, later
  go(e, tr, 4, Side::Sell, OrderType::Limit, 5, 101);
  go(e, tr, 9, Side::Buy, OrderType::Market, 18, 0);
  REQUIRE(tr.size() == 4);
  CHECK(tr[0] == (Trade{9, 2, 100, 5, Side::Buy}));
  CHECK(tr[1] == (Trade{9, 3, 100, 5, Side::Buy}));
  CHECK(tr[2] == (Trade{9, 4, 101, 5, Side::Buy}));
  CHECK(tr[3] == (Trade{9, 1, 102, 3, Side::Buy}));
  Price p = 0;
  CHECK(e.book().best_ask(p));
  CHECK_EQ(p, 102u);  // 2 shares of order 1 left
}

TEST(market_order_never_rests) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  go(e, tr, 1, Side::Buy, OrderType::Limit, 5, 100);
  auto r = go(e, tr, 2, Side::Sell, OrderType::Market, 20, 0);
  CHECK_EQ(r.filled, 5u);
  CHECK_EQ(r.resting, 0u);
  CHECK_EQ(e.book().order_count(), 0u);
  // Market into an empty book: nothing happens, nothing rests.
  r = go(e, tr, 3, Side::Sell, OrderType::Market, 20, 0);
  CHECK(r.status == Status::Ok);
  CHECK_EQ(r.filled, 0u);
  CHECK_EQ(e.book().order_count(), 0u);
}

TEST(ioc_respects_limit_and_discards_rest) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  go(e, tr, 1, Side::Sell, OrderType::Limit, 5, 100);
  go(e, tr, 2, Side::Sell, OrderType::Limit, 5, 103);
  auto r = go(e, tr, 3, Side::Buy, OrderType::IOC, 20, 101);
  CHECK_EQ(r.filled, 5u);   // the 103 ask is beyond the limit
  CHECK_EQ(r.resting, 0u);  // remainder is dropped, not rested
  CHECK_EQ(e.book().order_count(), 1u);
  CHECK(!e.book().contains(3));
}

TEST(cancel) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  go(e, tr, 1, Side::Buy, OrderType::Limit, 5, 100);
  CHECK(e.cancel(1) == Status::Removed);
  CHECK(e.cancel(1) == Status::UnknownRef);
  go(e, tr, 2, Side::Sell, OrderType::Market, 5, 0);
  CHECK(tr.empty());  // the cancelled bid is gone
}

TEST(rejects_do_not_partially_execute) {
  MatchingEngine e(cfg());
  std::vector<Trade> tr;
  go(e, tr, 1, Side::Sell, OrderType::Limit, 5, 100);
  CHECK(go(e, tr, 2, Side::Buy, OrderType::Limit, 0, 100).status == Status::BadQty);
  CHECK(go(e, tr, 2, Side::Buy, OrderType::Limit, 5, 5000).status == Status::BadPrice);
  CHECK(go(e, tr, 2, Side::Buy, OrderType::IOC, 5, 0).status == Status::BadPrice);
  CHECK(go(e, tr, 1, Side::Buy, OrderType::Limit, 5, 99).status == Status::DuplicateRef);
  CHECK(tr.empty());
  CHECK_EQ(e.book().order_count(), 1u);
}

TEST(deterministic_replay) {
  auto run = [] {
    MatchingEngine e(cfg());
    std::vector<Trade> tr;
    for (Ref i = 1; i <= 40; ++i)
      go(e, tr, i, i % 2 ? Side::Buy : Side::Sell, i % 7 == 0 ? OrderType::Market : OrderType::Limit,
         static_cast<Qty>(1 + i % 9), static_cast<Price>(95 + i % 11));
    return tr;
  };
  CHECK(run() == run());
}

MINITEST_MAIN()
