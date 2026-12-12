// Randomized differential test: MatchingEngine against reference::Engine.
// Per request: the SubmitResult and the complete ordered list of trades must
// be identical. Every kStateEvery requests the whole book is compared.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "minitest.hpp"
#include "ob/order_flow.hpp"
#include "reference_book.hpp"

using namespace ob;

namespace {

constexpr std::uint64_t kOps = 1'000'000;
constexpr std::uint64_t kStateEvery = 1000;

[[noreturn]] void die(std::uint64_t seed, std::uint64_t op, const std::string& what) {
  std::fprintf(stderr, "DIFFERENTIAL MISMATCH seed=%llu op=%llu: %s\n", static_cast<unsigned long long>(seed),
               static_cast<unsigned long long>(op), what.c_str());
  std::fflush(stderr);
  std::abort();
}

void run(std::uint64_t seed) {
  std::printf("differential matching test: seed=%llu ops=%llu\n", static_cast<unsigned long long>(seed),
              static_cast<unsigned long long>(kOps));
  const OrderBook::Config cfg{.tick = 1, .max_ticks = 4096, .max_orders = 1 << 16};
  MatchingEngine real(cfg);
  reference::Engine oracle(cfg);
  OrderFlow flow(seed, cfg.tick, cfg.max_ticks);

  std::vector<Trade> got, want;
  got.reserve(4096);
  std::uint64_t trades = 0, submits = 0, cancels = 0, rejects = 0, max_resting = 0;

  for (std::uint64_t op = 1; op <= kOps; ++op) {
    const Request rq = flow.next(real.book().order_count());
    got.clear();
    want.clear();
    if (rq.kind == Request::Kind::Submit) {
      ++submits;
      const SubmitResult a = real.submit(rq.order, [&](const Trade& t) { got.push_back(t); });
      const SubmitResult b = oracle.submit(rq.order, want);
      if (a.status != Status::Ok) ++rejects;
      if (!(a == b)) die(seed, op, std::string("submit result differs: ") + to_string(a.status) + " vs " + to_string(b.status));
      if (got != want) die(seed, op, "trade sequence differs");
      trades += got.size();
    } else {
      ++cancels;
      const Status a = real.cancel(rq.cancel_id);
      const Status b = oracle.cancel(rq.cancel_id);
      if (a != b) die(seed, op, "cancel status differs");
    }
    if (real.book().order_count() != oracle.book().order_count()) die(seed, op, "order count differs");
    max_resting = std::max<std::uint64_t>(max_resting, real.book().order_count());
    Price pa = 0, pb = 0;
    if (real.book().best_bid(pa) != oracle.book().best_bid(pb) || pa != pb) die(seed, op, "best bid differs");
    if (real.book().best_ask(pa) != oracle.book().best_ask(pb) || pa != pb) die(seed, op, "best ask differs");
    if (op % kStateEvery == 0)
      for (Side s : {Side::Buy, Side::Sell})
        if (reference::dump(real.book(), s) != oracle.book().dump(s)) die(seed, op, "full book dump differs");
  }
  for (Side s : {Side::Buy, Side::Sell})
    if (reference::dump(real.book(), s) != oracle.book().dump(s)) die(seed, kOps, "final book dump differs");
  std::printf("  submits=%llu cancels=%llu trades=%llu rejected=%llu max_resting=%llu\n",
              static_cast<unsigned long long>(submits), static_cast<unsigned long long>(cancels),
              static_cast<unsigned long long>(trades), static_cast<unsigned long long>(rejects),
              static_cast<unsigned long long>(max_resting));
  CHECK(trades > 100000);  // the flow must actually trade, or the test proves little
}

}  // namespace

TEST(differential_matching_1M_ops_seed_1) { run(1); }
TEST(differential_matching_1M_ops_seed_777) { run(777); }

MINITEST_MAIN()
