#include "ob/feed.hpp"

#include <algorithm>
#include <cstdio>

#include "ob/itch.hpp"
#include "ob/rng.hpp"

namespace ob {

namespace {

struct Live {
  Ref ref;
  Qty remaining;
  Price price;
  Side side;
  std::uint16_t locate;
};

}  // namespace

std::vector<std::uint8_t> generate_feed(const FeedConfig& cfg) {
  Rng rng(cfg.seed);
  std::vector<std::uint8_t> out;
  out.reserve(cfg.messages * 34 + 4096);
  std::uint8_t buf[64];
  auto emit = [&](std::size_t n) { out.insert(out.end(), buf, buf + n); };

  std::uint64_t ts = 34'200'000'000'000ull;  // 09:30:00 in ns since midnight
  emit(itch::encode::system_event(buf, ts, 'O'));

  const unsigned nsym = std::max(1u, std::min(cfg.symbols, 60000u));
  std::vector<std::int64_t> mid(nsym);
  std::vector<std::size_t> live_count(nsym, 0);
  std::vector<std::string> names(nsym);
  for (unsigned s = 0; s < nsym; ++s) {
    char name[9];
    std::snprintf(name, sizeof name, "SYM%05u", s);
    names[s] = name;
    mid[s] = 5000 + static_cast<std::int64_t>(rng.below(20000));  // $50.00 .. $250.00
    emit(itch::encode::stock_directory(buf, static_cast<std::uint16_t>(s + 1), ts, names[s]));
  }

  std::vector<Live> live;
  live.reserve(static_cast<std::size_t>(nsym) * cfg.max_live_per_symbol);
  Ref next_ref = 1;
  std::uint64_t next_match = 1;

  auto pick_price = [&](unsigned s, Side side) {
    // Distance from mid: skewed toward the touch (minimum of two uniforms).
    const std::int64_t d = static_cast<std::int64_t>(std::min(rng.below(40), rng.below(40)));
    const std::int64_t ticks = side == Side::Buy ? mid[s] - 1 - d : mid[s] + d;
    return static_cast<Price>(std::clamp<std::int64_t>(ticks, 1, kFeedMaxTicks - 1) * kFeedTick);
  };
  auto remove_at = [&](std::size_t i) {
    --live_count[live[i].locate - 1];
    live[i] = live.back();
    live.pop_back();
  };

  for (std::uint64_t n = 0; n < cfg.messages; ++n) {
    ts += rng.range(1, 1000);
    const unsigned s = static_cast<unsigned>(rng.below(nsym));
    if (rng.chance(30)) mid[s] = std::clamp<std::int64_t>(mid[s] + (rng.chance(50) ? 1 : -1), 200, 60000);

    // Choose an action. An add needs room in its symbol; if the chosen symbol is full, try one
    // other symbol, and if that is full too fall through to a removal or replacement.
    unsigned target = s;
    bool want_add = rng.below(100) < 38 || live.empty();
    if (want_add && live_count[target] >= cfg.max_live_per_symbol) {
      target = static_cast<unsigned>(rng.below(nsym));
      want_add = live_count[target] < cfg.max_live_per_symbol;
    }
    if (want_add) {
      const Side side = rng.chance(50) ? Side::Buy : Side::Sell;
      const Price price = pick_price(target, side);
      const Qty shares = static_cast<Qty>(rng.range(1, 1000));
      const Ref ref = next_ref++;
      const std::uint16_t locate = static_cast<std::uint16_t>(target + 1);
      emit(itch::encode::add(buf, locate, ts, ref, side, shares, names[target], price, rng.chance(10)));
      live.push_back({ref, shares, price, side, locate});
      ++live_count[target];
      continue;
    }

    const std::size_t i = rng.below(live.size());
    Live& o = live[i];
    const unsigned kind = static_cast<unsigned>(rng.below(62));  // relative weights below
    if (kind < 14) {  // execute (E or C), partial or full
      const bool full = rng.chance(50) || o.remaining == 1;
      const Qty q = full ? o.remaining : static_cast<Qty>(rng.range(1, o.remaining - 1));
      if (rng.chance(20)) emit(itch::encode::executed_price(buf, o.locate, ts, o.ref, q, next_match++, o.price));
      else emit(itch::encode::executed(buf, o.locate, ts, o.ref, q, next_match++));
      if (full) remove_at(i); else o.remaining -= q;
    } else if (kind < 28 && o.remaining > 1) {  // partial cancel
      const Qty q = static_cast<Qty>(rng.range(1, o.remaining - 1));
      emit(itch::encode::cancel(buf, o.locate, ts, o.ref, q));
      o.remaining -= q;
    } else if (kind < 48) {  // delete
      emit(itch::encode::del(buf, o.locate, ts, o.ref));
      remove_at(i);
    } else {  // replace: same symbol and side, new reference, new size and price
      const Ref new_ref = next_ref++;
      const Qty shares = static_cast<Qty>(rng.range(1, 1000));
      const Price price = pick_price(o.locate - 1u, o.side);
      emit(itch::encode::replace(buf, o.locate, ts, o.ref, new_ref, shares, price));
      o.ref = new_ref;
      o.remaining = shares;
      o.price = price;
    }
  }
  emit(itch::encode::system_event(buf, ts + 1, 'C'));
  return out;
}

bool write_file(const std::string& path, const std::vector<std::uint8_t>& data) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
  return std::fclose(f) == 0 && ok;
}

bool read_file(const std::string& path, std::vector<std::uint8_t>& data) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  data.clear();
  std::uint8_t chunk[1 << 16];
  std::size_t n;
  while ((n = std::fread(chunk, 1, sizeof chunk, f)) > 0) data.insert(data.end(), chunk, chunk + n);
  const bool ok = !std::ferror(f);
  std::fclose(f);
  return ok;
}

}  // namespace ob
