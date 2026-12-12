// Per-symbol limit order book with price-time priority.
//
// Layout (all storage is allocated once, in the constructor):
//   * orders_  : fixed pool of Order records addressed by 32-bit slot; free
//                slots form a singly linked list through Order::next.
//   * levels_  : one dense array of Level per side, indexed by price / tick.
//                A level holds the head and tail slot of an intrusive doubly
//                linked FIFO of orders, so time priority is list order.
//   * bits_    : one occupancy bitmap per side (1 bit per level) so the next
//                non-empty level is found with a word scan + count-zeros.
//   * refs_    : open-addressing hash map from order reference to slot.
//
// Consequences, stated plainly:
//   * No heap allocation after construction, on any operation.
//   * Prices must be a multiple of `tick` and below tick * max_ticks. Anything
//     else is rejected with BadPrice. This trades generality for O(1) level
//     lookup; a sparse or huge price range would need a different structure.
//   * The pool is fixed: when max_orders live orders exist, add returns PoolFull.
#pragma once

#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "ob/types.hpp"

namespace ob {

namespace detail {

inline constexpr std::uint32_t kNil = 0xFFFFFFFFu;

// Open-addressing hash map Ref -> uint32 with linear probing and
// backward-shift deletion (no tombstones, so probe sequences never degrade).
// Capacity is fixed at construction and kept at most 50% full by the caller.
class RefMap {
 public:
  static constexpr Ref kEmptyKey = ~Ref{0};  // reserved: never a valid reference

  explicit RefMap(std::size_t max_entries) {
    std::size_t cap = 16;
    while (cap < max_entries * 2) cap <<= 1;
    slots_.assign(cap, Slot{kEmptyKey, 0});
    mask_ = cap - 1;
    shift_ = 64 - std::countr_zero(cap);
  }

  std::size_t size() const noexcept { return size_; }

  std::uint32_t* find(Ref k) noexcept {
    const std::size_t i = find_index(k);
    return i == kNpos ? nullptr : &slots_[i].val;
  }
  const std::uint32_t* find(Ref k) const noexcept { return const_cast<RefMap*>(this)->find(k); }

  // Returns false (and changes nothing) if k is already present.
  bool insert(Ref k, std::uint32_t v) noexcept {
    assert(k != kEmptyKey && (size_ + 1) * 2 <= slots_.size());
    for (std::size_t i = home(k);; i = (i + 1) & mask_) {
      if (slots_[i].key == k) return false;
      if (slots_[i].key == kEmptyKey) {
        slots_[i] = Slot{k, v};
        ++size_;
        return true;
      }
    }
  }

  bool erase(Ref k) noexcept {
    std::size_t i = find_index(k);
    if (i == kNpos) return false;
    // Pull later members of the probe chain back into the hole when the hole
    // lies cyclically between their home slot and their current slot.
    for (std::size_t j = (i + 1) & mask_; slots_[j].key != kEmptyKey; j = (j + 1) & mask_) {
      const std::size_t h = home(slots_[j].key);
      if (((i - h) & mask_) <= ((j - h) & mask_)) {
        slots_[i] = slots_[j];
        i = j;
      }
    }
    slots_[i].key = kEmptyKey;
    --size_;
    return true;
  }

 private:
  static constexpr std::size_t kNpos = ~std::size_t{0};
  struct Slot {
    Ref key;
    std::uint32_t val;
  };
  std::size_t find_index(Ref k) const noexcept {
    if (k == kEmptyKey) return kNpos;
    for (std::size_t i = home(k);; i = (i + 1) & mask_) {
      if (slots_[i].key == k) return i;
      if (slots_[i].key == kEmptyKey) return kNpos;
    }
  }
  std::size_t home(Ref k) const noexcept { return (k * 0x9E3779B97F4A7C15ull) >> shift_; }  // Fibonacci hashing

  std::vector<Slot> slots_;
  std::size_t mask_ = 0;
  int shift_ = 0;
  std::size_t size_ = 0;
};

}  // namespace detail

class OrderBook {
 public:
  struct Config {
    Price tick = 1;                 // price granularity
    std::uint32_t max_ticks = 4096; // valid prices: tick .. tick * (max_ticks - 1)
    std::uint32_t max_orders = 1 << 16;
  };

  struct LevelInfo {
    Price price;
    std::uint64_t qty;
    std::uint32_t orders;
  };

  struct TopOrder {  // the order next in line to trade on a side
    Ref ref;
    Price price;
    Qty qty;
  };

  explicit OrderBook(const Config& cfg)
      : cfg_(cfg), orders_(cfg.max_orders), refs_(cfg.max_orders) {
    assert(cfg.tick > 0 && cfg.max_ticks > 1 && cfg.max_orders > 0 && cfg.max_orders < detail::kNil);
    for (int s = 0; s < 2; ++s) {
      levels_[s].resize(cfg.max_ticks);
      bits_[s].assign((cfg.max_ticks + 63) / 64, 0);
    }
    for (std::uint32_t i = 0; i < cfg.max_orders; ++i) orders_[i].next = i + 1 < cfg.max_orders ? i + 1 : detail::kNil;
    free_ = 0;
  }

  const Config& config() const noexcept { return cfg_; }
  std::size_t order_count() const noexcept { return refs_.size(); }
  bool contains(Ref ref) const noexcept { return refs_.find(ref) != nullptr; }

  // ---- mutations -------------------------------------------------------

  Status add(Ref ref, Side side, Qty qty, Price price) noexcept {
    if (ref == detail::RefMap::kEmptyKey) return Status::BadRef;
    if (qty == 0) return Status::BadQty;
    const std::uint32_t lvl = level_of(price);
    if (lvl == detail::kNil) return Status::BadPrice;
    if (free_ == detail::kNil) return Status::PoolFull;
    if (!refs_.insert(ref, free_)) return Status::DuplicateRef;
    const std::uint32_t slot = free_;
    free_ = orders_[slot].next;
    insert_order(slot, ref, side, qty, lvl);
    return Status::Ok;
  }

  // Reduce an order by `qty` shares because they traded (ITCH E / C).
  Status execute(Ref ref, Qty qty) noexcept { return reduce(ref, qty); }

  // Reduce an order by `qty` shares because they were cancelled (ITCH X).
  // The order keeps its place in the queue.
  Status cancel(Ref ref, Qty qty) noexcept { return reduce(ref, qty); }

  // Remove an order entirely (ITCH D).
  Status remove(Ref ref) noexcept {
    const std::uint32_t* s = refs_.find(ref);
    if (!s) return Status::UnknownRef;
    remove_slot(*s);
    return Status::Removed;
  }

  // ITCH U: the old order disappears and a new one (new reference, same side)
  // joins the BACK of the queue at its price. All checks happen before any
  // change, so a failed replace leaves the book untouched.
  Status replace(Ref old_ref, Ref new_ref, Qty qty, Price price) noexcept {
    const std::uint32_t* s = refs_.find(old_ref);
    if (!s) return Status::UnknownRef;
    if (new_ref == detail::RefMap::kEmptyKey) return Status::BadRef;
    if (qty == 0) return Status::BadQty;
    const std::uint32_t lvl = level_of(price);
    if (lvl == detail::kNil) return Status::BadPrice;
    if (refs_.find(new_ref)) return Status::DuplicateRef;  // also catches new_ref == old_ref
    const std::uint32_t old_slot = *s;
    const Side side = orders_[old_slot].side;
    remove_slot(old_slot);  // frees a slot, so the add below cannot hit PoolFull
    const std::uint32_t slot = free_;
    free_ = orders_[slot].next;
    refs_.insert(new_ref, slot);
    insert_order(slot, new_ref, side, qty, lvl);
    return Status::Ok;
  }

  // ---- matching-engine hooks -------------------------------------------

  // The order at the front of the best level on `side` (first in time priority).
  bool front(Side side, TopOrder& out) const noexcept {
    const std::uint32_t best = best_[idx(side)];
    if (best == detail::kNil) return false;
    const Order& o = orders_[levels_[idx(side)][best].head];
    out = {o.ref, best * cfg_.tick, o.qty};
    return true;
  }

  // Trade `qty` against the front order on `side`; qty must be <= its size.
  Status execute_front(Side side, Qty qty) noexcept {
    const std::uint32_t best = best_[idx(side)];
    if (best == detail::kNil) return Status::UnknownRef;
    const std::uint32_t slot = levels_[idx(side)][best].head;
    if (qty == 0 || qty > orders_[slot].qty) return Status::BadQty;
    return reduce_slot(slot, qty);
  }

  // ---- queries ---------------------------------------------------------

  bool best_bid(Price& p) const noexcept { return best_price(Side::Buy, p); }
  bool best_ask(Price& p) const noexcept { return best_price(Side::Sell, p); }

  // Writes up to `max_levels` levels, best first, into out; returns how many.
  std::size_t depth(Side side, std::size_t max_levels, LevelInfo* out) const noexcept {
    std::size_t n = 0;
    std::uint32_t l = best_[idx(side)];
    while (l != detail::kNil && n < max_levels) {
      const Level& lv = levels_[idx(side)][l];
      out[n++] = {l * cfg_.tick, lv.qty, lv.count};
      l = next_worse(side, l);
    }
    return n;
  }

  // Calls f(price, ref, qty) for every resting order on `side` in priority
  // order: best price first, oldest first within a price.
  template <class F>
  void visit(Side side, F&& f) const {
    for (std::uint32_t l = best_[idx(side)]; l != detail::kNil; l = next_worse(side, l)) {
      for (std::uint32_t s = levels_[idx(side)][l].head; s != detail::kNil; s = orders_[s].next) {
        f(static_cast<Price>(l * cfg_.tick), orders_[s].ref, orders_[s].qty);
      }
    }
  }

 private:
  struct Order {
    Ref ref = 0;
    std::uint32_t prev = detail::kNil;
    std::uint32_t next = detail::kNil;  // also the free-list link
    Qty qty = 0;
    std::uint32_t level = 0;
    Side side = Side::Buy;
  };
  struct Level {
    std::uint32_t head = detail::kNil;
    std::uint32_t tail = detail::kNil;
    std::uint32_t count = 0;
    std::uint64_t qty = 0;
  };

  std::uint32_t level_of(Price price) const noexcept {
    if (price == 0 || price % cfg_.tick != 0) return detail::kNil;
    const std::uint32_t l = price / cfg_.tick;
    return l < cfg_.max_ticks ? l : detail::kNil;
  }

  bool best_price(Side s, Price& p) const noexcept {
    const std::uint32_t b = best_[idx(s)];
    if (b == detail::kNil) return false;
    p = b * cfg_.tick;
    return true;
  }

  void insert_order(std::uint32_t slot, Ref ref, Side side, Qty qty, std::uint32_t lvl) noexcept {
    const int s = idx(side);
    Order& o = orders_[slot];
    Level& L = levels_[s][lvl];
    o.ref = ref;
    o.qty = qty;
    o.level = lvl;
    o.side = side;
    o.next = detail::kNil;
    o.prev = L.tail;
    if (L.tail != detail::kNil) orders_[L.tail].next = slot; else L.head = slot;
    L.tail = slot;
    L.qty += qty;
    if (L.count++ == 0) {
      bits_[s][lvl >> 6] |= 1ull << (lvl & 63);
      const std::uint32_t b = best_[s];
      if (b == detail::kNil || (side == Side::Buy ? lvl > b : lvl < b)) best_[s] = lvl;
    }
  }

  Status reduce(Ref ref, Qty qty) noexcept {
    const std::uint32_t* s = refs_.find(ref);
    if (!s) return Status::UnknownRef;
    if (qty == 0 || qty > orders_[*s].qty) return Status::BadQty;
    return reduce_slot(*s, qty);
  }

  Status reduce_slot(std::uint32_t slot, Qty qty) noexcept {
    Order& o = orders_[slot];
    if (qty == o.qty) {
      remove_slot(slot);
      return Status::Removed;
    }
    o.qty -= qty;
    levels_[idx(o.side)][o.level].qty -= qty;
    return Status::Ok;
  }

  void remove_slot(std::uint32_t slot) noexcept {
    Order& o = orders_[slot];
    const int s = idx(o.side);
    Level& L = levels_[s][o.level];
    if (o.prev != detail::kNil) orders_[o.prev].next = o.next; else L.head = o.next;
    if (o.next != detail::kNil) orders_[o.next].prev = o.prev; else L.tail = o.prev;
    L.qty -= o.qty;
    if (--L.count == 0) {
      bits_[s][o.level >> 6] &= ~(1ull << (o.level & 63));
      if (best_[s] == o.level) best_[s] = next_worse(o.side, o.level);
    }
    refs_.erase(o.ref);
    o.next = free_;
    free_ = slot;
  }

  // Nearest non-empty level strictly worse than `l` (lower for bids, higher for asks).
  std::uint32_t next_worse(Side side, std::uint32_t l) const noexcept {
    const auto& bits = bits_[idx(side)];
    if (side == Side::Buy) {
      if (l == 0) return detail::kNil;
      std::uint32_t from = l - 1;
      std::size_t w = from >> 6;
      std::uint64_t word = bits[w] & (~0ull >> (63 - (from & 63)));
      for (;;) {
        if (word) return static_cast<std::uint32_t>((w << 6) + 63 - std::countl_zero(word));
        if (w == 0) return detail::kNil;
        word = bits[--w];
      }
    }
    const std::uint32_t from = l + 1;
    if (from >= cfg_.max_ticks) return detail::kNil;
    std::size_t w = from >> 6;
    std::uint64_t word = bits[w] & (~0ull << (from & 63));
    for (;;) {
      if (word) return static_cast<std::uint32_t>((w << 6) + std::countr_zero(word));
      if (++w == bits.size()) return detail::kNil;
      word = bits[w];
    }
  }

  Config cfg_;
  std::vector<Order> orders_;
  std::vector<Level> levels_[2];
  std::vector<std::uint64_t> bits_[2];
  std::uint32_t best_[2] = {detail::kNil, detail::kNil};  // best level index per side
  std::uint32_t free_ = detail::kNil;
  detail::RefMap refs_;
};

}  // namespace ob
