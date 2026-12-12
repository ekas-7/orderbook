// Deliberately simple reference order book: std::map of price -> std::list of
// orders, plus an unordered_map from reference to list position. It is slow
// and obviously correct; the differential tests compare the real book to it.
// It enforces the same validation rules and in the same order as OrderBook.
#pragma once

#include <list>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "ob/matching_engine.hpp"
#include "ob/order_book.hpp"

namespace reference {

using ob::Price;
using ob::Qty;
using ob::Ref;
using ob::Side;
using ob::Status;

struct Entry {
  Ref ref;
  Qty qty;
};
using Row = std::tuple<Price, Ref, Qty>;  // price, ref, qty

class Book {
 public:
  explicit Book(const ob::OrderBook::Config& cfg) : cfg_(cfg) {}

  std::size_t order_count() const { return index_.size(); }
  bool contains(Ref r) const { return index_.count(r) != 0; }
  Qty qty_of(Ref r) const { return index_.at(r).it->qty; }  // r must be live

  Status add(Ref ref, Side side, Qty qty, Price price) {
    if (ref == ~Ref{0}) return Status::BadRef;
    if (qty == 0) return Status::BadQty;
    if (!price_ok(price)) return Status::BadPrice;
    if (index_.size() >= cfg_.max_orders) return Status::PoolFull;
    if (index_.count(ref)) return Status::DuplicateRef;
    place(ref, side, qty, price);
    return Status::Ok;
  }

  Status execute(Ref ref, Qty qty) { return reduce(ref, qty); }
  Status cancel(Ref ref, Qty qty) { return reduce(ref, qty); }

  Status remove(Ref ref) {
    auto it = index_.find(ref);
    if (it == index_.end()) return Status::UnknownRef;
    erase(it);
    return Status::Removed;
  }

  Status replace(Ref old_ref, Ref new_ref, Qty qty, Price price) {
    auto it = index_.find(old_ref);
    if (it == index_.end()) return Status::UnknownRef;
    if (new_ref == ~Ref{0}) return Status::BadRef;
    if (qty == 0) return Status::BadQty;
    if (!price_ok(price)) return Status::BadPrice;
    if (index_.count(new_ref)) return Status::DuplicateRef;
    const Side side = it->second.side;
    erase(it);
    place(new_ref, side, qty, price);
    return Status::Ok;
  }

  bool best_bid(Price& p) const {
    if (bids_.empty()) return false;
    p = bids_.begin()->first;
    return true;
  }
  bool best_ask(Price& p) const {
    if (asks_.empty()) return false;
    p = asks_.begin()->first;
    return true;
  }

  // Front order of the best level, for the reference matching engine.
  bool front(Side side, ob::OrderBook::TopOrder& out) const {
    if (side == Side::Buy) return front_of(bids_, out);
    return front_of(asks_, out);
  }
  Status execute_front(Side side, Qty qty) {
    ob::OrderBook::TopOrder t;
    if (!front(side, t)) return Status::UnknownRef;
    if (qty == 0 || qty > t.qty) return Status::BadQty;
    return reduce(t.ref, qty);
  }

  std::vector<Row> dump(Side side) const {
    std::vector<Row> rows;
    if (side == Side::Buy) collect(bids_, rows); else collect(asks_, rows);
    return rows;
  }

  std::vector<ob::OrderBook::LevelInfo> depth(Side side, std::size_t n) const {
    std::vector<ob::OrderBook::LevelInfo> out;
    if (side == Side::Buy) levels(bids_, n, out); else levels(asks_, n, out);
    return out;
  }

 private:
  using Queue = std::list<Entry>;
  struct Loc {
    Side side;
    Price price;
    Queue::iterator it;
  };

  bool price_ok(Price p) const { return p != 0 && p % cfg_.tick == 0 && p / cfg_.tick < cfg_.max_ticks; }

  void place(Ref ref, Side side, Qty qty, Price price) {
    Queue& q = side == Side::Buy ? bids_[price] : asks_[price];
    q.push_back({ref, qty});
    index_[ref] = Loc{side, price, std::prev(q.end())};
  }

  void erase(std::unordered_map<Ref, Loc>::iterator it) {
    const Loc loc = it->second;
    if (loc.side == Side::Buy) drop(bids_, loc); else drop(asks_, loc);
    index_.erase(it);
  }
  template <class M>
  static void drop(M& m, const Loc& loc) {
    auto lv = m.find(loc.price);
    lv->second.erase(loc.it);
    if (lv->second.empty()) m.erase(lv);
  }

  Status reduce(Ref ref, Qty qty) {
    auto it = index_.find(ref);
    if (it == index_.end()) return Status::UnknownRef;
    if (qty == 0 || qty > it->second.it->qty) return Status::BadQty;
    if (qty == it->second.it->qty) {
      erase(it);
      return Status::Removed;
    }
    it->second.it->qty -= qty;
    return Status::Ok;
  }

  template <class M>
  static bool front_of(const M& m, ob::OrderBook::TopOrder& out) {
    if (m.empty()) return false;
    const Entry& e = m.begin()->second.front();
    out = {e.ref, m.begin()->first, e.qty};
    return true;
  }
  template <class M>
  static void collect(const M& m, std::vector<Row>& rows) {
    for (const auto& [price, q] : m)
      for (const Entry& e : q) rows.emplace_back(price, e.ref, e.qty);
  }
  template <class M>
  static void levels(const M& m, std::size_t n, std::vector<ob::OrderBook::LevelInfo>& out) {
    for (const auto& [price, q] : m) {
      if (out.size() == n) break;
      std::uint64_t total = 0;
      for (const Entry& e : q) total += e.qty;
      out.push_back({price, total, static_cast<std::uint32_t>(q.size())});
    }
  }

  ob::OrderBook::Config cfg_;
  std::map<Price, Queue, std::greater<Price>> bids_;
  std::map<Price, Queue> asks_;
  std::unordered_map<Ref, Loc> index_;
};

// Snapshot of the real book in the same shape as Book::dump.
inline std::vector<Row> dump(const ob::OrderBook& b, Side side) {
  std::vector<Row> rows;
  b.visit(side, [&](Price p, Ref r, Qty q) { rows.emplace_back(p, r, q); });
  return rows;
}

}  // namespace reference

namespace reference {

// Reference matching engine: the same rules as ob::MatchingEngine, written
// directly against reference::Book.
class Engine {
 public:
  explicit Engine(const ob::OrderBook::Config& cfg) : book_(cfg), cfg_(cfg) {}
  Book& book() { return book_; }
  const Book& book() const { return book_; }

  ob::SubmitResult submit(const ob::NewOrder& o, std::vector<ob::Trade>& trades) {
    if (o.id == ~Ref{0}) return {Status::BadRef, 0, 0};
    if (o.qty == 0) return {Status::BadQty, 0, 0};
    if (o.type != ob::OrderType::Market &&
        !(o.price != 0 && o.price % cfg_.tick == 0 && o.price / cfg_.tick < cfg_.max_ticks))
      return {Status::BadPrice, 0, 0};
    if (book_.contains(o.id)) return {Status::DuplicateRef, 0, 0};
    Qty left = o.qty;
    ob::OrderBook::TopOrder top;
    const Side maker_side = ob::opposite(o.side);
    while (left > 0 && book_.front(maker_side, top)) {
      if (o.type != ob::OrderType::Market) {
        const bool cross = o.side == Side::Buy ? top.price <= o.price : top.price >= o.price;
        if (!cross) break;
      }
      const Qty q = left < top.qty ? left : top.qty;
      book_.execute_front(maker_side, q);
      trades.push_back({o.id, top.ref, top.price, q, o.side});
      left -= q;
    }
    ob::SubmitResult r{Status::Ok, o.qty - left, 0};
    if (left > 0 && o.type == ob::OrderType::Limit) {
      r.status = book_.add(o.id, o.side, left, o.price);
      if (r.status == Status::Ok) r.resting = left;
    }
    return r;
  }
  Status cancel(Ref id) { return book_.remove(id); }

 private:
  Book book_;
  ob::OrderBook::Config cfg_;
};

}  // namespace reference
