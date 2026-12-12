// Basic vocabulary types shared by every component.
#pragma once

#include <cstdint>

namespace ob {

using Ref = std::uint64_t;    // exchange order reference number
using Qty = std::uint32_t;    // shares
using Price = std::uint32_t;  // integer price; ITCH uses 4 implied decimals

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };

constexpr Side opposite(Side s) noexcept { return s == Side::Buy ? Side::Sell : Side::Buy; }
constexpr int idx(Side s) noexcept { return static_cast<int>(s); }

// Result of every book mutation. Ok and Removed are the two success codes:
// Removed means the order no longer exists after the call (fully executed,
// fully cancelled or deleted), so callers that keep a side index can drop it.
enum class Status : std::uint8_t {
  Ok,
  Removed,
  DuplicateRef,
  UnknownRef,
  BadRef,
  BadQty,
  BadPrice,
  PoolFull,
  UnknownSymbol,
  kCount
};

constexpr bool succeeded(Status s) noexcept { return s == Status::Ok || s == Status::Removed; }

constexpr const char* to_string(Status s) noexcept {
  switch (s) {
    case Status::Ok: return "Ok";
    case Status::Removed: return "Removed";
    case Status::DuplicateRef: return "DuplicateRef";
    case Status::UnknownRef: return "UnknownRef";
    case Status::BadRef: return "BadRef";
    case Status::BadQty: return "BadQty";
    case Status::BadPrice: return "BadPrice";
    case Status::PoolFull: return "PoolFull";
    case Status::UnknownSymbol: return "UnknownSymbol";
    case Status::kCount: break;
  }
  return "?";
}

}  // namespace ob
