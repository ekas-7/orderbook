#include <vector>

#include "minitest.hpp"
#include "ob/order_book.hpp"

using namespace ob;

namespace {
OrderBook::Config small() { return {.tick = 5, .max_ticks = 200, .max_orders = 8}; }
Price bid(const OrderBook& b) { Price p = 0; return b.best_bid(p) ? p : 0; }
Price ask(const OrderBook& b) { Price p = 0; return b.best_ask(p) ? p : 0; }
}  // namespace

TEST(empty_book) {
  OrderBook b(small());
  Price p;
  CHECK(!b.best_bid(p));
  CHECK(!b.best_ask(p));
  CHECK_EQ(b.order_count(), 0u);
}

TEST(best_prices_track_adds) {
  OrderBook b(small());
  CHECK(b.add(1, Side::Buy, 10, 100) == Status::Ok);
  CHECK(b.add(2, Side::Buy, 10, 110) == Status::Ok);
  CHECK(b.add(3, Side::Buy, 10, 105) == Status::Ok);
  CHECK(b.add(4, Side::Sell, 10, 200) == Status::Ok);
  CHECK(b.add(5, Side::Sell, 10, 150) == Status::Ok);
  CHECK_EQ(bid(b), 110u);
  CHECK_EQ(ask(b), 150u);
}

TEST(time_priority_within_level) {
  OrderBook b(small());
  b.add(1, Side::Buy, 10, 100);
  b.add(2, Side::Buy, 20, 100);
  b.add(3, Side::Buy, 30, 100);
  OrderBook::TopOrder t;
  REQUIRE(b.front(Side::Buy, t));
  CHECK_EQ(t.ref, 1u);
  b.remove(1);
  REQUIRE(b.front(Side::Buy, t));
  CHECK_EQ(t.ref, 2u);
  // A cancel reduces size but keeps the place in the queue.
  CHECK(b.cancel(2, 5) == Status::Ok);
  REQUIRE(b.front(Side::Buy, t));
  CHECK_EQ(t.ref, 2u);
  CHECK_EQ(t.qty, 15u);
}

TEST(execute_partial_then_full) {
  OrderBook b(small());
  b.add(1, Side::Sell, 100, 50);
  CHECK(b.execute(1, 40) == Status::Ok);
  OrderBook::LevelInfo d[2];
  CHECK_EQ(b.depth(Side::Sell, 2, d), 1u);
  CHECK_EQ(d[0].qty, 60u);
  CHECK(b.execute(1, 60) == Status::Removed);
  CHECK(!b.contains(1));
  CHECK_EQ(ask(b), 0u);
}

TEST(best_moves_when_level_empties) {
  OrderBook b(small());
  b.add(1, Side::Buy, 1, 100);
  b.add(2, Side::Buy, 1, 500);
  b.add(3, Side::Buy, 1, 5);
  b.add(4, Side::Sell, 1, 600);
  b.add(5, Side::Sell, 1, 995);
  CHECK_EQ(bid(b), 500u);
  b.remove(2);
  CHECK_EQ(bid(b), 100u);
  b.remove(1);
  CHECK_EQ(bid(b), 5u);
  b.remove(3);
  CHECK_EQ(bid(b), 0u);
  b.remove(4);
  CHECK_EQ(ask(b), 995u);
  b.remove(5);
  CHECK_EQ(ask(b), 0u);
}

TEST(level_search_crosses_word_boundaries) {
  OrderBook::Config c{.tick = 1, .max_ticks = 1000, .max_orders = 4};
  OrderBook b(c);
  b.add(1, Side::Buy, 1, 3);
  b.add(2, Side::Buy, 1, 700);
  b.add(3, Side::Sell, 1, 64);
  b.add(4, Side::Sell, 1, 999);
  b.remove(2);
  CHECK_EQ(bid(b), 3u);
  b.remove(3);
  CHECK_EQ(ask(b), 999u);
}

TEST(depth_query) {
  OrderBook b(small());
  b.add(1, Side::Buy, 10, 100);
  b.add(2, Side::Buy, 20, 100);
  b.add(3, Side::Buy, 5, 90);
  b.add(4, Side::Buy, 7, 80);
  OrderBook::LevelInfo d[8];
  CHECK_EQ(b.depth(Side::Buy, 8, d), 3u);
  CHECK_EQ(d[0].price, 100u); CHECK_EQ(d[0].qty, 30u); CHECK_EQ(d[0].orders, 2u);
  CHECK_EQ(d[1].price, 90u);
  CHECK_EQ(d[2].price, 80u);
  CHECK_EQ(b.depth(Side::Buy, 2, d), 2u);
  CHECK_EQ(b.depth(Side::Sell, 8, d), 0u);
}

TEST(replace_loses_priority_and_changes_ref) {
  OrderBook b(small());
  b.add(1, Side::Buy, 10, 100);
  b.add(2, Side::Buy, 10, 100);
  CHECK(b.replace(1, 3, 12, 100) == Status::Ok);
  CHECK(!b.contains(1));
  CHECK(b.contains(3));
  OrderBook::TopOrder t;
  REQUIRE(b.front(Side::Buy, t));
  CHECK_EQ(t.ref, 2u);  // ref 1 was first; its replacement went to the back
  CHECK(b.replace(3, 4, 12, 150) == Status::Ok);
  CHECK_EQ(bid(b), 150u);
}

TEST(rejections_leave_book_unchanged) {
  OrderBook b(small());
  b.add(1, Side::Buy, 10, 100);
  CHECK(b.add(1, Side::Buy, 10, 100) == Status::DuplicateRef);
  CHECK(b.add(2, Side::Buy, 0, 100) == Status::BadQty);
  CHECK(b.add(2, Side::Buy, 1, 101) == Status::BadPrice);  // not a tick multiple
  CHECK(b.add(2, Side::Buy, 1, 0) == Status::BadPrice);
  CHECK(b.add(2, Side::Buy, 1, 5 * 200) == Status::BadPrice);  // beyond max_ticks
  CHECK(b.add(~Ref{0}, Side::Buy, 1, 100) == Status::BadRef);
  CHECK(b.execute(9, 1) == Status::UnknownRef);
  CHECK(b.execute(1, 11) == Status::BadQty);
  CHECK(b.execute(1, 0) == Status::BadQty);
  CHECK(b.remove(9) == Status::UnknownRef);
  CHECK(b.replace(9, 10, 1, 100) == Status::UnknownRef);
  CHECK(b.replace(1, 1, 1, 100) == Status::DuplicateRef);
  CHECK(b.replace(1, 7, 1, 101) == Status::BadPrice);
  CHECK_EQ(b.order_count(), 1u);
  OrderBook::TopOrder t;
  REQUIRE(b.front(Side::Buy, t));
  CHECK_EQ(t.qty, 10u);
}

TEST(pool_exhaustion_and_slot_reuse) {
  OrderBook b(small());  // 8 orders
  for (Ref r = 1; r <= 8; ++r) CHECK(b.add(r, Side::Buy, 1, 100) == Status::Ok);
  CHECK(b.add(9, Side::Buy, 1, 100) == Status::PoolFull);
  CHECK(b.remove(4) == Status::Removed);
  CHECK(b.add(9, Side::Sell, 1, 200) == Status::Ok);
  // Replace on a full book must succeed: it frees a slot before it needs one.
  CHECK(b.replace(9, 10, 3, 205) == Status::Ok);
  CHECK_EQ(b.order_count(), 8u);
}

TEST(hash_map_survives_collisions_and_deletes) {
  // Many refs with a tiny capacity force long probe chains and backward shifts.
  OrderBook::Config c{.tick = 1, .max_ticks = 64, .max_orders = 1000};
  OrderBook b(c);
  for (Ref r = 0; r < 1000; ++r) REQUIRE(b.add(r * 1024, Side::Buy, 1, 10) == Status::Ok);
  for (Ref r = 0; r < 1000; r += 2) CHECK(b.remove(r * 1024) == Status::Removed);
  for (Ref r = 0; r < 1000; ++r) CHECK_EQ(b.contains(r * 1024), r % 2 == 1);
  for (Ref r = 1; r < 1000; r += 2) CHECK(b.remove(r * 1024) == Status::Removed);
  CHECK_EQ(b.order_count(), 0u);
}

MINITEST_MAIN()
