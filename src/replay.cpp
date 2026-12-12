#include "ob/replay.hpp"

#include <thread>

#include "ob/itch.hpp"
#include "ob/spsc_queue.hpp"

namespace ob {

namespace {

inline void cpu_relax() noexcept {
#if defined(__aarch64__)
  __asm__ volatile("yield");
#elif defined(__x86_64__)
  __asm__ volatile("pause");
#endif
}

inline void account(ReplayStats& st, Status s) noexcept {
  ++st.by_status[static_cast<int>(s)];
  if (succeeded(s)) ++st.applied; else ++st.rejected;
}

// Walks the stream; calls on_message(const Message&) for each supported message.
template <class F>
void walk(const std::uint8_t* data, std::size_t size, ReplayStats& st, F&& on_message) {
  std::size_t pos = 0;
  itch::Message msg;
  while (pos < size) {
    const itch::Frame f = itch::parse_frame(data + pos, size - pos, msg);
    if (f.status == itch::ParseStatus::Truncated) {
      st.truncated = true;
      return;
    }
    pos += f.consumed;
    ++st.frames;
    switch (f.status) {
      case itch::ParseStatus::Ok: on_message(msg); break;
      case itch::ParseStatus::Skipped: ++st.skipped; break;
      case itch::ParseStatus::Malformed: ++st.malformed; break;
      case itch::ParseStatus::Truncated: break;  // handled above
    }
  }
}

}  // namespace

ReplayStats replay_single(const std::uint8_t* data, std::size_t size, Market& market) {
  ReplayStats st;
  walk(data, size, st, [&](const itch::Message& m) { account(st, market.apply(m)); });
  return st;
}

ReplayStats replay_pipeline(const std::uint8_t* data, std::size_t size, Market& market,
                            std::size_t queue_capacity) {
  SpscQueue<itch::Message> q(queue_capacity);
  ReplayStats parse_stats;  // written by the parser thread only, read after join
  std::thread parser([&] {
    walk(data, size, parse_stats, [&](const itch::Message& m) {
      while (!q.try_push(m)) cpu_relax();
    });
    itch::Message end;  // type 0 marks end of stream
    while (!q.try_push(end)) cpu_relax();
  });

  ReplayStats apply_stats;
  itch::Message m;
  for (;;) {
    while (!q.try_pop(m)) cpu_relax();
    if (m.type == 0) break;
    account(apply_stats, market.apply(m));
  }
  parser.join();

  ReplayStats st = parse_stats;  // frames, skipped, malformed, truncated
  st.applied = apply_stats.applied;
  st.rejected = apply_stats.rejected;
  for (int i = 0; i < static_cast<int>(Status::kCount); ++i) st.by_status[i] = apply_stats.by_status[i];
  return st;
}

}  // namespace ob
