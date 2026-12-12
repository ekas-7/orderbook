// Command line driver: generate | replay | bench.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "bench.hpp"
#include "ob/feed.hpp"
#include "ob/replay.hpp"

namespace {

void usage() {
  std::fprintf(stderr,
               "usage:\n"
               "  orderbook generate <out-file> [--messages N] [--seed S] [--symbols K]\n"
               "  orderbook replay <file> [--threads 1|2]\n"
               "  orderbook bench [--messages N] [--seed S] [--runs R]\n"
               "defaults: messages=1000000 (bench: 2000000), seed=1, symbols=8, threads=1, runs=7\n");
}

// Parses "--name value" pairs after the positional arguments.
bool option(int argc, char** argv, int start, const char* name, std::uint64_t& out) {
  for (int i = start; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], name) == 0) {
      char* end = nullptr;
      out = std::strtoull(argv[i + 1], &end, 10);
      if (end == argv[i + 1] || *end != '\0') {
        std::fprintf(stderr, "bad value for %s: %s\n", name, argv[i + 1]);
        std::exit(2);
      }
      return true;
    }
  }
  return false;
}

int cmd_generate(int argc, char** argv) {
  if (argc < 3) { usage(); return 2; }
  ob::FeedConfig fc;
  std::uint64_t v = 0;
  if (option(argc, argv, 3, "--messages", v)) fc.messages = v;
  if (option(argc, argv, 3, "--seed", v)) fc.seed = v;
  if (option(argc, argv, 3, "--symbols", v)) fc.symbols = static_cast<unsigned>(v);
  const auto feed = ob::generate_feed(fc);
  if (!ob::write_file(argv[2], feed)) {
    std::fprintf(stderr, "cannot write %s\n", argv[2]);
    return 1;
  }
  std::printf("wrote %s: %zu bytes, seed=%llu, %llu book messages, %u symbols\n", argv[2], feed.size(),
              static_cast<unsigned long long>(fc.seed), static_cast<unsigned long long>(fc.messages), fc.symbols);
  return 0;
}

int cmd_replay(int argc, char** argv) {
  if (argc < 3) { usage(); return 2; }
  std::uint64_t threads = 1;
  option(argc, argv, 3, "--threads", threads);
  if (threads != 1 && threads != 2) { usage(); return 2; }
  std::vector<std::uint8_t> data;
  if (!ob::read_file(argv[2], data)) {
    std::fprintf(stderr, "cannot read %s\n", argv[2]);
    return 1;
  }
  // 16 symbols' worth of pool; a file with more symbols or deeper books reports PoolFull rejections.
  ob::Market market({{ob::kFeedTick, ob::kFeedMaxTicks, ob::kFeedPoolPerSymbol}, 16 * ob::kFeedPoolPerSymbol});

  const auto t0 = std::chrono::steady_clock::now();
  const ob::ReplayStats st = threads == 1 ? ob::replay_single(data.data(), data.size(), market)
                                           : ob::replay_pipeline(data.data(), data.size(), market);
  const auto t1 = std::chrono::steady_clock::now();
  const double secs = std::chrono::duration<double>(t1 - t0).count();

  std::printf("file: %s (%zu bytes), threads=%llu\n", argv[2], data.size(), static_cast<unsigned long long>(threads));
  std::printf("frames=%llu applied=%llu rejected=%llu skipped=%llu malformed=%llu truncated=%s\n",
              static_cast<unsigned long long>(st.frames), static_cast<unsigned long long>(st.applied),
              static_cast<unsigned long long>(st.rejected), static_cast<unsigned long long>(st.skipped),
              static_cast<unsigned long long>(st.malformed), st.truncated ? "yes" : "no");
  for (int i = 0; i < static_cast<int>(ob::Status::kCount); ++i)
    if (st.by_status[i] && !ob::succeeded(static_cast<ob::Status>(i)))
      std::printf("  rejected %-14s %llu\n", ob::to_string(static_cast<ob::Status>(i)),
                  static_cast<unsigned long long>(st.by_status[i]));
  std::printf("elapsed %.3f s (includes book creation): %.2f M msgs/s\n", secs,
              static_cast<double>(st.applied) / secs / 1e6);
  std::printf("symbols=%zu live_orders=%zu checksum=%016llx\n", market.symbol_count(), market.live_orders(),
              static_cast<unsigned long long>(market.checksum()));
  int shown = 0;
  for (std::uint32_t l = 0; l < 65536 && shown < 8; ++l) {
    const ob::OrderBook* b = market.book(static_cast<std::uint16_t>(l));
    if (!b) continue;
    ++shown;
    ob::Price bid = 0, ask = 0;
    const bool hb = b->best_bid(bid), ha = b->best_ask(ask);
    ob::OrderBook::LevelInfo d[3];
    const std::size_t nb = b->depth(ob::Side::Buy, 3, d);
    std::printf("  %s: orders=%zu bid=", market.name(static_cast<std::uint16_t>(l)).c_str(), b->order_count());
    if (hb) std::printf("%.2f (%llu shs, top-%zu levels)", bid / 1e4, static_cast<unsigned long long>(d[0].qty), nb);
    else std::printf("-");
    std::printf(" ask=");
    if (ha) std::printf("%.2f", ask / 1e4); else std::printf("-");
    std::printf("\n");
  }
  return st.truncated || st.malformed || st.rejected ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) { usage(); return 2; }
  const std::string cmd = argv[1];
  if (cmd == "generate") return cmd_generate(argc, argv);
  if (cmd == "replay") return cmd_replay(argc, argv);
  if (cmd == "bench") {
    std::uint64_t messages = 2'000'000, seed = 1, runs = 7;
    option(argc, argv, 2, "--messages", messages);
    option(argc, argv, 2, "--seed", seed);
    option(argc, argv, 2, "--runs", runs);
    if (runs < 1) runs = 1;
    return ob::run_bench(messages, seed, static_cast<unsigned>(runs));
  }
  usage();
  return 2;
}
