// Benchmarks. See README.md "Measurement method" for how to read the output.
//
// Rules this file follows:
//  * Per-operation percentiles come only from timing ONE operation between two
//    clock reads. Those samples include the cost of the clock reads and are
//    quantised to the clock tick; both are measured and printed.
//  * Batch timing (B operations between two clock reads) yields batch MEANS.
//    They are labelled as such and are never called per-operation percentiles.
//  * Throughput comes from an untimed-per-operation run (one clock read pair
//    around the whole loop), so timer overhead is negligible there.
//  * Every number is reported as min / median / max over independent runs.
#include "bench.hpp"

#include "ob/alloc_counter.hpp"  // counts operator new so "no allocation" is measured

#include <sys/sysctl.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "ob/feed.hpp"
#include "ob/order_flow.hpp"
#include "ob/replay.hpp"

#ifndef OB_BUILD_FLAGS
#define OB_BUILD_FLAGS "unknown"
#endif
#ifndef OB_BUILD_TYPE
#define OB_BUILD_TYPE "unknown"
#endif

namespace ob {
namespace {

using Clock = std::chrono::steady_clock;

inline std::uint64_t now_ns() noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

constexpr std::size_t kBatch = 32;

struct TimerInfo {
  double overhead_ns;    // mean cost of one now_ns() call, back-to-back
  double tick_min_ns;    // smallest non-zero difference between consecutive distinct readings
  double tick_median_ns; // median of such differences
};

TimerInfo measure_timer() {
  TimerInfo ti{};
  constexpr int kCalls = 2'000'000;
  volatile std::uint64_t sink = 0;
  const std::uint64_t a = now_ns();
  for (int i = 0; i < kCalls; ++i) sink = now_ns();
  const std::uint64_t b = now_ns();
  (void)sink;
  ti.overhead_ns = static_cast<double>(b - a) / kCalls;

  std::vector<std::uint64_t> steps;
  for (int i = 0; i < 20000; ++i) {
    const std::uint64_t t0 = now_ns();
    std::uint64_t t1;
    do { t1 = now_ns(); } while (t1 == t0);
    steps.push_back(t1 - t0);
  }
  std::sort(steps.begin(), steps.end());
  ti.tick_min_ns = static_cast<double>(steps.front());
  ti.tick_median_ns = static_cast<double>(steps[steps.size() / 2]);
  return ti;
}

struct Pct {
  double p50, p99, p999, max;
};

// Nearest-rank percentile on sorted samples.
double rank(const std::vector<std::uint32_t>& sorted, double p) {
  std::size_t i = static_cast<std::size_t>(p * static_cast<double>(sorted.size()));
  if (i >= sorted.size()) i = sorted.size() - 1;
  return sorted[i];
}

Pct summarize(std::vector<std::uint32_t>& v, double divisor) {
  std::sort(v.begin(), v.end());
  return {rank(v, 0.50) / divisor, rank(v, 0.99) / divisor, rank(v, 0.999) / divisor, v.back() / divisor};
}

// ---- result collection across runs --------------------------------------
struct Results {
  std::vector<std::string> order;
  std::map<std::string, std::vector<double>> values;
  void add(const std::string& key, double v) {
    if (!values.count(key)) order.push_back(key);
    values[key].push_back(v);
  }
  void add_pct(const std::string& prefix, const Pct& p) {
    add(prefix + " p50 (ns)", p.p50);
    add(prefix + " p99 (ns)", p.p99);
    add(prefix + " p99.9 (ns)", p.p999);
    add(prefix + " max (ns)", p.max);
  }
};

template <class T, class F>
void time_each(const std::vector<T>& items, F&& apply, std::vector<std::uint32_t>& samples) {
  samples.resize(items.size());
  for (std::size_t i = 0; i < items.size(); ++i) {
    const std::uint64_t t0 = now_ns();
    apply(items[i]);
    const std::uint64_t t1 = now_ns();
    samples[i] = static_cast<std::uint32_t>(t1 - t0);
  }
}

// Time kBatch operations per clock-read pair; samples are batch totals (ns).
template <class T, class F>
void time_batches(const std::vector<T>& items, F&& apply, std::vector<std::uint32_t>& samples) {
  samples.clear();
  for (std::size_t i = 0; i + kBatch <= items.size(); i += kBatch) {
    const std::uint64_t t0 = now_ns();
    for (std::size_t j = 0; j < kBatch; ++j) apply(items[i + j]);
    const std::uint64_t t1 = now_ns();
    samples.push_back(static_cast<std::uint32_t>(t1 - t0));
  }
}

template <class T, class F>
double time_whole(const std::vector<T>& items, F&& apply) {
  const std::uint64_t t0 = now_ns();
  for (const T& it : items) apply(it);
  const std::uint64_t t1 = now_ns();
  return static_cast<double>(t1 - t0);
}

std::string sysctl_string(const char* name) {
  char buf[256];
  std::size_t n = sizeof buf;
  if (sysctlbyname(name, buf, &n, nullptr, 0) != 0) return "unknown";
  return std::string(buf);
}
std::uint64_t sysctl_u64(const char* name) {
  std::uint64_t v = 0;
  std::size_t n = sizeof v;
  if (sysctlbyname(name, &v, &n, nullptr, 0) != 0) return 0;
  return v;
}

Market::Config market_config(unsigned symbols) {
  return {{kFeedTick, kFeedMaxTicks, kFeedPoolPerSymbol}, symbols * kFeedPoolPerSymbol};
}

}  // namespace

int run_bench(std::uint64_t messages, std::uint64_t seed, unsigned runs) {
  const FeedConfig fc{.seed = seed, .messages = messages, .symbols = 8};
  const unsigned nsym = fc.symbols;

  std::printf("== environment ==\n");
  std::printf("machine:   %s, %llu logical cpus, %llu MiB RAM, macOS (no CPU pinning, other processes running)\n",
              sysctl_string("machdep.cpu.brand_string").c_str(),
              static_cast<unsigned long long>(sysctl_u64("hw.ncpu")),
              static_cast<unsigned long long>(sysctl_u64("hw.memsize") >> 20));
  std::printf("compiler:  %s\n", __VERSION__);
  std::printf("build:     %s, flags: %s\n", OB_BUILD_TYPE, OB_BUILD_FLAGS);
  std::printf("workload:  seed=%llu, %llu book messages (%u symbols, <=%u live orders/symbol), %u runs\n",
              static_cast<unsigned long long>(seed), static_cast<unsigned long long>(messages), nsym,
              fc.max_live_per_symbol, runs);

  const TimerInfo ti = measure_timer();
  std::printf("timer:     std::chrono::steady_clock; call overhead %.1f ns (mean of 2M back-to-back calls); "
              "tick: smallest step %.0f ns, median step %.0f ns\n",
              ti.overhead_ns, ti.tick_min_ns, ti.tick_median_ns);
  std::printf("           single-operation samples include one timer-call overhead and are quantised to the tick;\n"
              "           batch rows are means over %zu operations, NOT per-operation percentiles.\n\n", kBatch);

  // ---- inputs (built once, outside every timed region) -----------------
  const std::vector<std::uint8_t> feed = generate_feed(fc);

  std::vector<itch::Message> setup_msgs, book_msgs;  // R messages vs everything else that reaches the book
  {
    std::size_t pos = 0;
    itch::Message m;
    while (pos < feed.size()) {
      const itch::Frame f = itch::parse_frame(feed.data() + pos, feed.size() - pos, m);
      if (f.status == itch::ParseStatus::Truncated) break;
      pos += f.consumed;
      if (f.status != itch::ParseStatus::Ok) continue;
      (m.type == 'R' ? setup_msgs : book_msgs).push_back(m);
    }
  }
  FeedConfig setup_cfg = fc;
  setup_cfg.messages = 0;
  const std::vector<std::uint8_t> setup_feed = generate_feed(setup_cfg);  // only R + S frames

  const OrderBook::Config ecfg{.tick = 1, .max_ticks = 4096, .max_orders = 1 << 16};
  std::vector<Request> requests;
  {
    OrderFlow flow(seed, ecfg.tick, ecfg.max_ticks);
    requests.reserve(messages);
    MatchingEngine scratch(ecfg);  // only to feed resting_hint to the generator
    std::uint64_t trades = 0;
    for (std::uint64_t i = 0; i < messages; ++i) {
      const Request r = flow.next(scratch.book().order_count());
      requests.push_back(r);
      if (r.kind == Request::Kind::Submit) scratch.submit(r.order, [&](const Trade&) { ++trades; });
      else scratch.cancel(r.cancel_id);
    }
    std::printf("matching flow: %llu requests, %llu trades in a reference pass\n",
                static_cast<unsigned long long>(messages), static_cast<unsigned long long>(trades));
  }
  std::printf("feed: %zu bytes, %zu book messages, avg %.1f bytes/message\n\n", feed.size(), book_msgs.size(),
              static_cast<double>(feed.size()) / static_cast<double>(book_msgs.size()));

  Results R;
  std::vector<std::uint32_t> samples;
  std::size_t allocs_in_timed_loops = 0;
  std::uint64_t checksum_seen = 0;
  bool checksum_consistent = true;

  for (unsigned run = 1; run <= runs; ++run) {
    std::fprintf(stderr, "run %u/%u...\n", run, runs);

    auto fresh_market = [&] {
      auto m = std::make_unique<Market>(market_config(nsym));
      for (const auto& s : setup_msgs) m->apply(s);  // creates the books (allocates; untimed)
      return m;
    };

    // ---- 1. book updates (pre-parsed messages -> Market::apply) -----------
    {
      auto m = fresh_market();
      std::size_t a0 = alloc_counter::count();
      const double ns = time_whole(book_msgs, [&](const itch::Message& x) { m->apply(x); });
      allocs_in_timed_loops += alloc_counter::count() - a0;
      R.add("book update: throughput (M msgs/s)", static_cast<double>(book_msgs.size()) / ns * 1e3);
      if (run == 1) checksum_seen = m->checksum();
      else checksum_consistent &= m->checksum() == checksum_seen;
    }
    {
      auto m = fresh_market();
      time_each(book_msgs, [&](const itch::Message& x) { m->apply(x); }, samples);
      R.add_pct("book update, single-op timed:", summarize(samples, 1.0));
    }
    {
      auto m = fresh_market();
      time_batches(book_msgs, [&](const itch::Message& x) { m->apply(x); }, samples);
      R.add_pct("book update, mean of 32-op batches:", summarize(samples, static_cast<double>(kBatch)));
    }

    // ---- 2. matching (limit/market/IOC/cancel requests -> MatchingEngine) --
    std::uint64_t trade_count = 0;
    auto do_request = [&](MatchingEngine& e, const Request& r) {
      if (r.kind == Request::Kind::Submit) e.submit(r.order, [&](const Trade&) { ++trade_count; });
      else e.cancel(r.cancel_id);
    };
    {
      MatchingEngine e(ecfg);
      trade_count = 0;
      std::size_t a0 = alloc_counter::count();
      const double ns = time_whole(requests, [&](const Request& r) { do_request(e, r); });
      allocs_in_timed_loops += alloc_counter::count() - a0;
      R.add("matching: throughput (M requests/s)", static_cast<double>(requests.size()) / ns * 1e3);
      R.add("matching: trades per request", static_cast<double>(trade_count) / static_cast<double>(requests.size()));
    }
    {
      MatchingEngine e(ecfg);
      time_each(requests, [&](const Request& r) { do_request(e, r); }, samples);
      R.add_pct("matching, single-op timed:", summarize(samples, 1.0));
    }
    {
      MatchingEngine e(ecfg);
      time_batches(requests, [&](const Request& r) { do_request(e, r); }, samples);
      R.add_pct("matching, mean of 32-op batches:", summarize(samples, static_cast<double>(kBatch)));
    }

    // ---- 3. end to end: bytes -> parse -> apply ---------------------------
    {
      auto m = fresh_market();
      const std::uint64_t t0 = now_ns();
      const ReplayStats st = replay_single(feed.data(), feed.size(), *m);
      const std::uint64_t t1 = now_ns();
      const double ns = static_cast<double>(t1 - t0);
      R.add("end-to-end 1 thread: throughput (M msgs/s)", static_cast<double>(st.applied) / ns * 1e3);
      R.add("end-to-end 1 thread: throughput (MB/s)", static_cast<double>(feed.size()) / ns * 1e3);
      R.add("end-to-end 1 thread: rejected messages", static_cast<double>(st.rejected));
    }
    {
      auto m = fresh_market();
      const std::uint64_t t0 = now_ns();
      const ReplayStats st = replay_pipeline(feed.data(), feed.size(), *m, 1 << 14);
      const std::uint64_t t1 = now_ns();
      const double ns = static_cast<double>(t1 - t0);
      R.add("end-to-end 2 threads (SPSC): throughput (M msgs/s)", static_cast<double>(st.applied) / ns * 1e3);
      R.add("end-to-end 2 threads (SPSC): throughput (MB/s)", static_cast<double>(feed.size()) / ns * 1e3);
      if (m->checksum() != checksum_seen) checksum_consistent = false;
    }
    {
      // Per-message latency of parse + apply on one thread, each frame timed on its own.
      auto m = fresh_market();
      samples.assign(book_msgs.size() + 16, 0);
      std::size_t pos = 0, n = 0;
      itch::Message msg;
      while (pos < feed.size()) {
        const std::uint64_t t0 = now_ns();
        const itch::Frame f = itch::parse_frame(feed.data() + pos, feed.size() - pos, msg);
        if (f.status == itch::ParseStatus::Ok) m->apply(msg);
        const std::uint64_t t1 = now_ns();
        if (f.status == itch::ParseStatus::Truncated) break;
        pos += f.consumed;
        if (f.status == itch::ParseStatus::Ok && msg.type != 'R' && n < samples.size())
          samples[n++] = static_cast<std::uint32_t>(t1 - t0);
      }
      samples.resize(n);
      R.add_pct("end-to-end 1 thread, parse+apply single-op timed:", summarize(samples, 1.0));
    }
  }

  // ---- report --------------------------------------------------------------
  std::printf("== results: min / median / max over %u runs ==\n", runs);
  for (const auto& key : R.order) {
    std::vector<double> v = R.values[key];
    std::sort(v.begin(), v.end());
    std::printf("%-62s %10.2f %10.2f %10.2f\n", key.c_str(), v.front(), v[v.size() / 2], v.back());
  }
  std::printf("\nheap allocations (operator new calls) inside the untimed-per-op throughput loops: %zu\n",
              allocs_in_timed_loops);
  std::printf("final-state checksum identical across runs and across 1-thread/2-thread replay: %s\n",
              checksum_consistent ? "yes" : "NO");
  return checksum_consistent ? 0 : 1;
}

}  // namespace ob
