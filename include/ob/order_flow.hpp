// Deterministic stream of matching-engine requests, shared by the
// differential test and the matching benchmark so both exercise the same mix.
//
// Mix: ~50% limit, 10% market, 15% IOC, 25% cancel. Prices random-walk around
// a drifting mid inside the book's range. To keep the resting population (and
// so the pool) bounded, cancels become more likely when the book is large.
#pragma once

#include <vector>

#include "ob/matching_engine.hpp"
#include "ob/rng.hpp"

namespace ob {

struct Request {
  enum class Kind : std::uint8_t { Submit, Cancel } kind;
  NewOrder order;  // Submit
  Ref cancel_id;   // Cancel
};

class OrderFlow {
 public:
  OrderFlow(std::uint64_t seed, Price tick, std::uint32_t max_ticks)
      : rng_(seed), tick_(tick), mid_(max_ticks / 2), lo_(max_ticks / 4), hi_(max_ticks - max_ticks / 4) {}

  // `resting_hint` is the caller's current count of resting orders (approximate is fine).
  Request next(std::size_t resting_hint) {
    if (rng_.chance(30)) mid_ += rng_.chance(50) ? 1 : -1;
    mid_ = std::clamp<std::int64_t>(mid_, lo_, hi_);

    const unsigned cancel_pct = resting_hint > 20000 ? 60 : 25;
    if (!issued_.empty() && rng_.chance(cancel_pct)) {
      const std::size_t i = rng_.below(issued_.size());
      const Ref id = issued_[i];
      issued_[i] = issued_.back();
      issued_.pop_back();
      return {Request::Kind::Cancel, {}, id};  // may already be filled: then it is an UnknownRef cancel
    }
    NewOrder o{};
    o.id = next_id_++;
    o.side = rng_.chance(50) ? Side::Buy : Side::Sell;
    const unsigned t = static_cast<unsigned>(rng_.below(75));
    o.type = t < 50 ? OrderType::Limit : t < 58 ? OrderType::Market : OrderType::IOC;
    o.qty = rng_.chance(5) ? static_cast<Qty>(rng_.range(100, 2000)) : static_cast<Qty>(rng_.range(1, 100));
    // Limit prices straddle the mid so a good share of orders cross.
    const std::int64_t offset = static_cast<std::int64_t>(rng_.below(21)) - 10;
    o.price = static_cast<Price>(std::clamp<std::int64_t>(mid_ + offset, 1, hi_ + 20) * tick_);
    if (o.type == OrderType::Limit) issued_.push_back(o.id);
    return {Request::Kind::Submit, o, 0};
  }

 private:
  Rng rng_;
  Price tick_;
  std::int64_t mid_, lo_, hi_;
  Ref next_id_ = 1;
  std::vector<Ref> issued_;  // limit ids that may still rest
};

}  // namespace ob
