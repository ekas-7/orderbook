// Matching engine for limit, market and IOC orders on top of OrderBook.
//
// Matching rules (the whole contract):
//   * An incoming order trades against the opposite side, best price first;
//     at one price the oldest resting order trades first (price-time priority).
//   * Every trade happens at the RESTING order's price and is delivered to the
//     sink in the order it occurs; that order is deterministic for a given
//     input sequence.
//   * Limit: buy crosses asks priced <= limit, sell crosses bids priced >=
//     limit; any unfilled remainder rests in the book (GTC).
//   * IOC: like Limit, but the remainder is discarded.
//   * Market: takes whatever liquidity exists at any price; remainder discarded.
//     The price field is ignored.
//   * No self-trade prevention: the engine has no notion of an owner.
//   * Order ids must be unique among LIVE resting orders; the id of an order
//     that fully filled or was cancelled may be reused.
//   * Limit and IOC prices are validated against the book's tick and range
//     before anything trades, so a rejected order never partially executes.
//
// Trades are passed to a sink callable `void(const Trade&)`, so the engine
// itself never allocates.
#pragma once

#include <algorithm>

#include "ob/order_book.hpp"

namespace ob {

enum class OrderType : std::uint8_t { Limit, Market, IOC };

struct NewOrder {
  Ref id;
  Side side;
  OrderType type;
  Qty qty;
  Price price;  // ignored for Market
};

struct Trade {
  Ref taker;
  Ref maker;
  Price price;  // the maker's price
  Qty qty;
  Side taker_side;
  friend bool operator==(const Trade&, const Trade&) = default;
};

struct SubmitResult {
  Status status;  // Ok, or the reason the order was rejected
  Qty filled;     // total quantity traded
  Qty resting;    // quantity now resting in the book (Limit only)
  friend bool operator==(const SubmitResult&, const SubmitResult&) = default;
};

class MatchingEngine {
 public:
  explicit MatchingEngine(const OrderBook::Config& cfg) : book_(cfg) {}

  const OrderBook& book() const noexcept { return book_; }

  template <class Sink>
  SubmitResult submit(const NewOrder& o, Sink&& sink) {
    if (o.id == detail::RefMap::kEmptyKey) return {Status::BadRef, 0, 0};
    if (o.qty == 0) return {Status::BadQty, 0, 0};
    if (o.type != OrderType::Market && !price_valid(o.price)) return {Status::BadPrice, 0, 0};
    if (book_.contains(o.id)) return {Status::DuplicateRef, 0, 0};

    const Side maker_side = opposite(o.side);
    Qty left = o.qty;
    OrderBook::TopOrder top;
    while (left > 0 && book_.front(maker_side, top)) {
      if (o.type != OrderType::Market && !crosses(o.side, o.price, top.price)) break;
      const Qty q = std::min(left, top.qty);
      book_.execute_front(maker_side, q);
      sink(Trade{o.id, top.ref, top.price, q, o.side});
      left -= q;
    }

    SubmitResult r{Status::Ok, o.qty - left, 0};
    if (left > 0 && o.type == OrderType::Limit) {
      r.status = book_.add(o.id, o.side, left, o.price);
      if (r.status == Status::Ok) r.resting = left;
    }
    return r;
  }

  Status cancel(Ref id) noexcept { return book_.remove(id); }

 private:
  bool price_valid(Price p) const noexcept {
    const auto& c = book_.config();
    return p != 0 && p % c.tick == 0 && p / c.tick < c.max_ticks;
  }
  static bool crosses(Side taker, Price limit, Price resting) noexcept {
    return taker == Side::Buy ? resting <= limit : resting >= limit;
  }

  OrderBook book_;
};

}  // namespace ob
