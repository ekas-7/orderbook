// Nasdaq TotalView-ITCH 5.0 parser (and the matching encoders used by the
// feed generator and the tests).
//
// Framing: every message is preceded by a 2-byte big-endian length that
// counts the payload only (the "BinaryFILE" layout). Byte 0 of the payload is
// the message type. All integers are big-endian.
//
// Supported (affect the book): R, A, F, E, C, X, D, U.
// Any other non-empty frame is "Skipped" using its length prefix.
//
// Zero copy: parse_frame() reads straight from the caller's buffer and does
// not allocate. The only reference into the buffer is Message::stock, a
// string_view, so the buffer must outlive any Message you keep.
//
// Safety: parse_frame() never reads outside [data, data + size). It checks the
// length prefix against the bytes available, then checks the exact payload
// length of each known type before touching any field.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "ob/types.hpp"

namespace ob::itch {

enum class ParseStatus : std::uint8_t {
  Ok,         // a supported message was decoded
  Skipped,    // well-formed frame of a type we do not model
  Truncated,  // fewer bytes than the length prefix promises; nothing consumed
  Malformed   // framing is intact but the payload is invalid; frame consumed
};

struct Message {
  char type = 0;           // 'R','A','F','E','C','X','D','U'; 0 is used as end-of-stream by the pipeline
  Side side = Side::Buy;   // A, F
  std::uint16_t locate = 0;
  std::uint64_t timestamp = 0;  // nanoseconds since midnight (48 bit on the wire)
  Ref ref = 0;                  // order reference (original reference for U)
  Ref new_ref = 0;              // U only
  Qty shares = 0;               // A, F, E, C, X, U
  Price price = 0;              // A, F, C, U
  std::string_view stock;       // R, A, F; 8 bytes, space padded, points into the input
};

struct Frame {
  ParseStatus status;
  std::size_t consumed;  // bytes to advance; 0 only for Truncated
};

namespace wire {
// Payload sizes from the ITCH 5.0 specification.
inline constexpr std::size_t kStockDirectory = 39;
inline constexpr std::size_t kAdd = 36;
inline constexpr std::size_t kAddMpid = 40;
inline constexpr std::size_t kExecuted = 31;
inline constexpr std::size_t kExecutedPrice = 36;
inline constexpr std::size_t kCancel = 23;
inline constexpr std::size_t kDelete = 19;
inline constexpr std::size_t kReplace = 35;
}  // namespace wire

namespace detail {
inline std::uint16_t be16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}
inline std::uint32_t be32(const std::uint8_t* p) noexcept {
  return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
}
inline std::uint64_t be48(const std::uint8_t* p) noexcept {
  return (std::uint64_t{be16(p)} << 32) | be32(p + 2);
}
inline std::uint64_t be64(const std::uint8_t* p) noexcept {
  return (std::uint64_t{be32(p)} << 32) | be32(p + 4);
}
}  // namespace detail

inline Frame parse_frame(const std::uint8_t* data, std::size_t size, Message& out) noexcept {
  using namespace detail;
  if (size < 2) return {ParseStatus::Truncated, 0};
  const std::size_t len = be16(data);
  if (len == 0) return {ParseStatus::Malformed, 2};  // no room for even a type byte
  if (size - 2 < len) return {ParseStatus::Truncated, 0};
  const std::uint8_t* m = data + 2;
  const Frame ok{ParseStatus::Ok, 2 + len};
  const Frame bad{ParseStatus::Malformed, 2 + len};

  auto side_of = [](std::uint8_t c, Side& s) {
    if (c == 'B') { s = Side::Buy; return true; }
    if (c == 'S') { s = Side::Sell; return true; }
    return false;
  };
  auto stock_at = [](const std::uint8_t* p) {
    return std::string_view(reinterpret_cast<const char*>(p), 8);
  };

  Message msg;
  msg.type = static_cast<char>(m[0]);
  switch (m[0]) {
    case 'R':
      if (len != wire::kStockDirectory) return bad;
      msg.locate = be16(m + 1);
      msg.timestamp = be48(m + 5);
      msg.stock = stock_at(m + 11);
      break;
    case 'A':
    case 'F':
      if (len != (m[0] == 'A' ? wire::kAdd : wire::kAddMpid)) return bad;
      msg.locate = be16(m + 1);
      msg.timestamp = be48(m + 5);
      msg.ref = be64(m + 11);
      if (!side_of(m[19], msg.side)) return bad;
      msg.shares = be32(m + 20);
      msg.stock = stock_at(m + 24);
      msg.price = be32(m + 32);
      break;
    case 'E':
      if (len != wire::kExecuted) return bad;
      msg.locate = be16(m + 1);
      msg.timestamp = be48(m + 5);
      msg.ref = be64(m + 11);
      msg.shares = be32(m + 19);
      break;
    case 'C':
      if (len != wire::kExecutedPrice) return bad;
      msg.locate = be16(m + 1);
      msg.timestamp = be48(m + 5);
      msg.ref = be64(m + 11);
      msg.shares = be32(m + 19);
      msg.price = be32(m + 32);
      break;
    case 'X':
      if (len != wire::kCancel) return bad;
      msg.locate = be16(m + 1);
      msg.timestamp = be48(m + 5);
      msg.ref = be64(m + 11);
      msg.shares = be32(m + 19);
      break;
    case 'D':
      if (len != wire::kDelete) return bad;
      msg.locate = be16(m + 1);
      msg.timestamp = be48(m + 5);
      msg.ref = be64(m + 11);
      break;
    case 'U':
      if (len != wire::kReplace) return bad;
      msg.locate = be16(m + 1);
      msg.timestamp = be48(m + 5);
      msg.ref = be64(m + 11);
      msg.new_ref = be64(m + 19);
      msg.shares = be32(m + 27);
      msg.price = be32(m + 31);
      break;
    default:
      return {ParseStatus::Skipped, 2 + len};
  }
  out = msg;
  return ok;
}

// ---------------------------------------------------------------- encoders
// Each encode_* writes length prefix + payload at dst and returns the total
// bytes written. dst must have room for 2 + payload bytes (at most 42).
namespace encode {

inline void put16(std::uint8_t* p, std::uint16_t v) noexcept {
  p[0] = static_cast<std::uint8_t>(v >> 8);
  p[1] = static_cast<std::uint8_t>(v);
}
inline void put32(std::uint8_t* p, std::uint32_t v) noexcept {
  put16(p, static_cast<std::uint16_t>(v >> 16));
  put16(p + 2, static_cast<std::uint16_t>(v));
}
inline void put48(std::uint8_t* p, std::uint64_t v) noexcept {
  put16(p, static_cast<std::uint16_t>(v >> 32));
  put32(p + 2, static_cast<std::uint32_t>(v));
}
inline void put64(std::uint8_t* p, std::uint64_t v) noexcept {
  put32(p, static_cast<std::uint32_t>(v >> 32));
  put32(p + 4, static_cast<std::uint32_t>(v));
}

// Writes the header common to all order messages: type, locate, tracking, timestamp.
inline std::uint8_t* header(std::uint8_t* dst, std::size_t payload, char type, std::uint16_t locate,
                            std::uint64_t ts) noexcept {
  put16(dst, static_cast<std::uint16_t>(payload));
  std::uint8_t* m = dst + 2;
  for (std::size_t i = 0; i < payload; ++i) m[i] = 0;
  m[0] = static_cast<std::uint8_t>(type);
  put16(m + 1, locate);
  put16(m + 3, 0);  // tracking number
  put48(m + 5, ts);
  return m;
}

inline void put_stock(std::uint8_t* p, std::string_view name) noexcept {
  for (std::size_t i = 0; i < 8; ++i) p[i] = i < name.size() ? static_cast<std::uint8_t>(name[i]) : ' ';
}

inline std::size_t stock_directory(std::uint8_t* dst, std::uint16_t locate, std::uint64_t ts,
                                   std::string_view stock) noexcept {
  std::uint8_t* m = header(dst, wire::kStockDirectory, 'R', locate, ts);
  put_stock(m + 11, stock);
  m[19] = 'Q';  // market category
  m[20] = 'N';  // financial status: normal
  put32(m + 21, 100);  // round lot size
  return 2 + wire::kStockDirectory;
}

inline std::size_t add(std::uint8_t* dst, std::uint16_t locate, std::uint64_t ts, Ref ref, Side side,
                       Qty shares, std::string_view stock, Price price, bool with_mpid = false) noexcept {
  const std::size_t n = with_mpid ? wire::kAddMpid : wire::kAdd;
  std::uint8_t* m = header(dst, n, with_mpid ? 'F' : 'A', locate, ts);
  put64(m + 11, ref);
  m[19] = side == Side::Buy ? 'B' : 'S';
  put32(m + 20, shares);
  put_stock(m + 24, stock);
  put32(m + 32, price);
  if (with_mpid) {  // 4-byte attribution at offsets 36..39
    m[36] = 'M'; m[37] = 'P'; m[38] = 'I'; m[39] = 'D';
  }
  return 2 + n;
}

inline std::size_t executed(std::uint8_t* dst, std::uint16_t locate, std::uint64_t ts, Ref ref, Qty shares,
                            std::uint64_t match) noexcept {
  std::uint8_t* m = header(dst, wire::kExecuted, 'E', locate, ts);
  put64(m + 11, ref);
  put32(m + 19, shares);
  put64(m + 23, match);
  return 2 + wire::kExecuted;
}

inline std::size_t executed_price(std::uint8_t* dst, std::uint16_t locate, std::uint64_t ts, Ref ref,
                                  Qty shares, std::uint64_t match, Price price) noexcept {
  std::uint8_t* m = header(dst, wire::kExecutedPrice, 'C', locate, ts);
  put64(m + 11, ref);
  put32(m + 19, shares);
  put64(m + 23, match);
  m[31] = 'Y';  // printable
  put32(m + 32, price);
  return 2 + wire::kExecutedPrice;
}

inline std::size_t cancel(std::uint8_t* dst, std::uint16_t locate, std::uint64_t ts, Ref ref,
                          Qty shares) noexcept {
  std::uint8_t* m = header(dst, wire::kCancel, 'X', locate, ts);
  put64(m + 11, ref);
  put32(m + 19, shares);
  return 2 + wire::kCancel;
}

inline std::size_t del(std::uint8_t* dst, std::uint16_t locate, std::uint64_t ts, Ref ref) noexcept {
  std::uint8_t* m = header(dst, wire::kDelete, 'D', locate, ts);
  put64(m + 11, ref);
  return 2 + wire::kDelete;
}

inline std::size_t replace(std::uint8_t* dst, std::uint16_t locate, std::uint64_t ts, Ref old_ref,
                           Ref new_ref, Qty shares, Price price) noexcept {
  std::uint8_t* m = header(dst, wire::kReplace, 'U', locate, ts);
  put64(m + 11, old_ref);
  put64(m + 19, new_ref);
  put32(m + 27, shares);
  put32(m + 31, price);
  return 2 + wire::kReplace;
}

// System Event ('S', 12 bytes): a valid type the parser skips by length.
inline std::size_t system_event(std::uint8_t* dst, std::uint64_t ts, char event_code) noexcept {
  std::uint8_t* m = header(dst, 12, 'S', 0, ts);
  m[11] = static_cast<std::uint8_t>(event_code);
  return 2 + 12;
}

}  // namespace encode
}  // namespace ob::itch
