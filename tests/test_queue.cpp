#include <atomic>
#include <thread>
#include <vector>

#include "minitest.hpp"
#include "ob/spsc_queue.hpp"

using namespace ob;

namespace {
// Payload with redundancy so a torn or stale read is detected, not just reordering.
struct Item {
  std::uint64_t seq;
  std::uint64_t inverted;
  std::uint64_t pad[2];
};
Item make(std::uint64_t i) { return {i, ~i, {i * 3, i * 5}}; }
bool valid(const Item& it, std::uint64_t i) {
  return it.seq == i && it.inverted == ~i && it.pad[0] == i * 3 && it.pad[1] == i * 5;
}
}  // namespace

TEST(rejects_bad_capacity) {
  bool threw = false;
  try { SpscQueue<int> q(3); } catch (const std::invalid_argument&) { threw = true; }
  CHECK(threw);
  threw = false;
  try { SpscQueue<int> q(1); } catch (const std::invalid_argument&) { threw = true; }
  CHECK(threw);
}

TEST(single_thread_fifo_and_bounds) {
  SpscQueue<int> q(4);
  int v = -1;
  CHECK(!q.try_pop(v));
  for (int i = 0; i < 4; ++i) CHECK(q.try_push(i));
  CHECK(!q.try_push(99));  // full: exactly `capacity` items fit
  for (int i = 0; i < 4; ++i) { CHECK(q.try_pop(v)); CHECK_EQ(v, i); }
  CHECK(!q.try_pop(v));
}

TEST(single_thread_wraparound) {
  SpscQueue<int> q(8);
  int v = 0, next_in = 0, next_out = 0;
  for (int round = 0; round < 1000; ++round) {
    const int n = 1 + round % 8;
    for (int i = 0; i < n; ++i) CHECK(q.try_push(next_in++));
    for (int i = 0; i < n; ++i) { REQUIRE(q.try_pop(v)); CHECK_EQ(v, next_out++); }
  }
}

namespace {
void stress(std::size_t capacity, std::uint64_t count) {
  SpscQueue<Item> q(capacity);
  std::atomic<bool> ok{true};
  std::thread consumer([&] {
    Item it{};
    for (std::uint64_t i = 0; i < count; ++i) {
      while (!q.try_pop(it)) {}
      if (!valid(it, i)) { ok.store(false); return; }
    }
  });
  for (std::uint64_t i = 0; i < count; ++i) {
    const Item it = make(i);
    while (!q.try_push(it)) {
      if (!ok.load(std::memory_order_relaxed)) break;  // consumer gave up; do not spin forever
    }
  }
  consumer.join();
  Item extra;
  CHECK(ok.load());
  CHECK(!q.try_pop(extra));  // everything consumed, nothing duplicated
}
}  // namespace

TEST(two_thread_stress_tiny_queue) { stress(2, 1'000'000); }  // constantly full/empty: hits the slow path
TEST(two_thread_stress_small_queue) { stress(64, 2'000'000); }
TEST(two_thread_stress_large_queue) { stress(1 << 16, 2'000'000); }

MINITEST_MAIN()
