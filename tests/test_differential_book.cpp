// Randomized differential test: the real OrderBook against reference::Book.
// Every operation's Status must match, best bid/ask and order count are
// compared after every operation, and the full book (every order, in
// priority order) plus a depth query are compared every kStateEvery ops and
// at the end. On any mismatch the seed and operation number are printed.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "minitest.hpp"
#include "ob/rng.hpp"
#include "reference_book.hpp"

using namespace ob;

namespace {

constexpr std::uint64_t kOps = 1'000'000;
constexpr std::uint64_t kStateEvery = 1000;

[[noreturn]] void die(std::uint64_t seed, std::uint64_t op, const std::string& what) {
  std::fprintf(stderr, "DIFFERENTIAL MISMATCH seed=%llu op=%llu: %s\n",
               static_cast<unsigned long long>(seed), static_cast<unsigned long long>(op), what.c_str());
  std::fflush(stderr);
  std::abort();
}

void compare_state(const OrderBook& real, const reference::Book& oracle, std::uint64_t seed, std::uint64_t op) {
  for (Side s : {Side::Buy, Side::Sell}) {
    if (reference::dump(real, s) != oracle.dump(s)) die(seed, op, "full book dump differs");
    OrderBook::LevelInfo got[5];
    const std::size_t n = real.depth(s, 5, got);
    const auto want = oracle.depth(s, 5);
    if (n != want.size()) die(seed, op, "depth level count differs");
    for (std::size_t i = 0; i < n; ++i)
      if (got[i].price != want[i].price || got[i].qty != want[i].qty || got[i].orders != want[i].orders)
        die(seed, op, "depth level differs");
  }
}

void run(std::uint64_t seed) {
  std::printf("differential book test: seed=%llu ops=%llu\n", static_cast<unsigned long long>(seed),
              static_cast<unsigned long long>(kOps));
  // Small pool so PoolFull and slot reuse are exercised; tick 5 exercises the price mapping.
  const OrderBook::Config cfg{.tick = 5, .max_ticks = 1024, .max_orders = 2048};
  OrderBook real(cfg);
  reference::Book oracle(cfg);
  Rng rng(seed);

  std::vector<Ref> live;  // refs believed live; kept in sync from the reference's answers
  Ref next_ref = 1;
  std::uint64_t counts[6] = {};
  std::uint64_t pool_full = 0;

  auto random_price = [&] {
    const std::uint64_t mid = 512;
    const std::uint64_t level = mid + rng.below(81) - 40;
    Price p = static_cast<Price>(level * cfg.tick);
    const unsigned dice = static_cast<unsigned>(rng.below(100));
    if (dice == 0) p += 1;                             // off-tick
    else if (dice == 1) p = cfg.tick * cfg.max_ticks;  // out of range
    else if (dice == 2) p = 0;
    return p;
  };

  for (std::uint64_t op = 1; op <= kOps; ++op) {
    const unsigned kind = static_cast<unsigned>(rng.below(100));
    Status a = Status::Ok, b = Status::Ok;
    if (kind < 35 || live.empty()) {  // add
      Ref ref = next_ref++;
      if (!live.empty() && rng.chance(2)) ref = live[rng.below(live.size())];  // duplicate
      const Side side = rng.chance(50) ? Side::Buy : Side::Sell;
      const Qty qty = rng.chance(1) ? 0 : static_cast<Qty>(rng.range(1, 500));
      const Price price = random_price();
      a = real.add(ref, side, qty, price);
      b = oracle.add(ref, side, qty, price);
      ++counts[0];
      if (a == Status::Ok && b == Status::Ok) live.push_back(ref);
      if (b == Status::PoolFull) ++pool_full;
    } else {
      const std::size_t pos = rng.below(live.size());
      const Ref target = live[pos];
      if (kind < 75) {  // execute [35,55) or cancel [55,75)
        const bool is_exec = kind < 55;
        // Mostly sizes relative to what is actually left, so orders really do drain and the
        // book breathes; plus zero and oversized quantities to exercise rejection.
        const Qty left = oracle.qty_of(target);
        const unsigned q = static_cast<unsigned>(rng.below(10));
        const Qty qty = q < 4 ? left : q < 7 ? static_cast<Qty>(rng.range(1, left)) : q == 7 ? left + 1
                      : q == 8 ? 0 : 100000;
        a = is_exec ? real.execute(target, qty) : real.cancel(target, qty);
        b = is_exec ? oracle.execute(target, qty) : oracle.cancel(target, qty);
        ++counts[is_exec ? 1 : 2];
      } else if (kind < 87) {  // delete
        a = real.remove(target);
        b = oracle.remove(target);
        ++counts[3];
      } else {  // replace
        const Ref new_ref = rng.chance(3) ? live[rng.below(live.size())] : next_ref++;
        const Qty qty = rng.chance(2) ? 0 : static_cast<Qty>(rng.range(1, 500));
        const Price price = random_price();
        a = real.replace(target, new_ref, qty, price);
        b = oracle.replace(target, new_ref, qty, price);
        ++counts[4];
        if (b == Status::Ok) live[pos] = new_ref;
      }
      if (b == Status::Removed) { live[pos] = live.back(); live.pop_back(); }
    }
    if (a != b) die(seed, op, std::string("status ") + to_string(a) + " vs reference " + to_string(b));
    Price pa = 0, pb = 0;
    if (real.best_bid(pa) != oracle.best_bid(pb) || pa != pb) die(seed, op, "best bid differs");
    if (real.best_ask(pa) != oracle.best_ask(pb) || pa != pb) die(seed, op, "best ask differs");
    if (real.order_count() != oracle.order_count()) die(seed, op, "order count differs");
    if (op % kStateEvery == 0) compare_state(real, oracle, seed, op);
  }
  compare_state(real, oracle, seed, kOps);
  std::printf("  ops: add=%llu exec=%llu cancel=%llu delete=%llu replace=%llu; PoolFull hits=%llu; final live=%zu\n",
              static_cast<unsigned long long>(counts[0]), static_cast<unsigned long long>(counts[1]),
              static_cast<unsigned long long>(counts[2]), static_cast<unsigned long long>(counts[3]),
              static_cast<unsigned long long>(counts[4]), static_cast<unsigned long long>(pool_full),
              live.size());
  CHECK(pool_full > 0);  // the test is only meaningful if the pool limit was actually reached
}

}  // namespace

TEST(differential_book_1M_ops_seed_1) { run(1); }
TEST(differential_book_1M_ops_seed_20260101) { run(20260101); }

MINITEST_MAIN()
