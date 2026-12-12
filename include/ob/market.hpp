// Market: routes decoded ITCH messages to per-symbol books.
//
// ITCH delete/execute/cancel/replace messages carry only an order reference,
// not a symbol, so Market keeps one global map reference -> stock locate and
// dispatches through it. Books are created when the Stock Directory ('R')
// message for their locate code arrives; that is setup, not the hot path, and
// is the only place that allocates.
//
// This is a passive reconstruction of an exchange book: the exchange has
// already matched, so the book just applies what the feed says. Crossed or
// locked books are not corrected.
#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "ob/itch.hpp"
#include "ob/order_book.hpp"

namespace ob {

class Market {
 public:
  struct Config {
    OrderBook::Config book;           // applied to every symbol
    std::uint32_t max_total_orders;   // live orders across all symbols
  };

  explicit Market(const Config& cfg) : cfg_(cfg), books_(65536), names_(65536), refs_(cfg.max_total_orders) {}

  Status apply(const itch::Message& m) {
    switch (m.type) {
      case 'R': {
        auto& slot = books_[m.locate];
        if (!slot) {
          slot = std::make_unique<OrderBook>(cfg_.book);
          names_[m.locate] = std::string(m.stock);
          ++symbols_;
        }
        return Status::Ok;
      }
      case 'A':
      case 'F': {
        OrderBook* b = books_[m.locate].get();
        if (!b) return Status::UnknownSymbol;
        if (refs_.size() >= cfg_.max_total_orders) return Status::PoolFull;
        if (refs_.find(m.ref)) return Status::DuplicateRef;
        const Status s = b->add(m.ref, m.side, m.shares, m.price);
        if (s == Status::Ok) refs_.insert(m.ref, m.locate);
        return s;
      }
      case 'E':
      case 'C':
      case 'X': {
        const std::uint32_t* loc = refs_.find(m.ref);
        if (!loc) return Status::UnknownRef;
        OrderBook& b = *books_[*loc];
        const Status s = m.type == 'X' ? b.cancel(m.ref, m.shares) : b.execute(m.ref, m.shares);
        if (s == Status::Removed) refs_.erase(m.ref);
        return s;
      }
      case 'D': {
        const std::uint32_t* loc = refs_.find(m.ref);
        if (!loc) return Status::UnknownRef;
        const Status s = books_[*loc]->remove(m.ref);
        if (s == Status::Removed) refs_.erase(m.ref);
        return s;
      }
      case 'U': {
        const std::uint32_t* loc = refs_.find(m.ref);
        if (!loc) return Status::UnknownRef;
        if (refs_.find(m.new_ref)) return Status::DuplicateRef;  // reference already live in some book
        const std::uint32_t locate = *loc;
        const Status s = books_[locate]->replace(m.ref, m.new_ref, m.shares, m.price);
        if (s == Status::Ok) {
          refs_.erase(m.ref);
          refs_.insert(m.new_ref, locate);
        }
        return s;
      }
      default:
        return Status::Ok;  // not a book message
    }
  }

  const OrderBook* book(std::uint16_t locate) const noexcept { return books_[locate].get(); }
  const std::string& name(std::uint16_t locate) const noexcept { return names_[locate]; }
  std::size_t symbol_count() const noexcept { return symbols_; }
  std::size_t live_orders() const noexcept { return refs_.size(); }

  // Order-independent digest of every book's full state (all orders, in
  // priority order). Used to check that different replay paths agree.
  std::uint64_t checksum() const {
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&h](std::uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (std::size_t l = 0; l < books_.size(); ++l) {
      if (!books_[l]) continue;
      mix(l);
      for (Side s : {Side::Buy, Side::Sell}) {
        mix(static_cast<std::uint64_t>(s) + 77);
        books_[l]->visit(s, [&](Price p, Ref r, Qty q) { mix(p); mix(r); mix(q); });
      }
    }
    return h;
  }

 private:
  Config cfg_;
  std::vector<std::unique_ptr<OrderBook>> books_;  // indexed by stock locate
  std::vector<std::string> names_;
  detail::RefMap refs_;  // order reference -> stock locate
  std::size_t symbols_ = 0;
};

}  // namespace ob
