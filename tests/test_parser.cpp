#include <vector>

#include "minitest.hpp"
#include "ob/itch.hpp"

using namespace ob;
using namespace ob::itch;


TEST(add_roundtrip) {
  std::vector<std::uint8_t> b(2 + wire::kAdd);
  CHECK_EQ(encode::add(b.data(), 7, 123456789012ull, 0x0102030405060708ull, Side::Sell, 250, "AAPL", 1234500),
           b.size());
  Message m;
  Frame f = parse_frame(b.data(), b.size(), m);
  CHECK(f.status == ParseStatus::Ok);
  CHECK_EQ(f.consumed, b.size());
  CHECK_EQ(m.type, 'A');
  CHECK_EQ(m.locate, 7);
  CHECK_EQ(m.timestamp, 123456789012ull);
  CHECK_EQ(m.ref, 0x0102030405060708ull);
  CHECK(m.side == Side::Sell);
  CHECK_EQ(m.shares, 250u);
  CHECK_EQ(m.price, 1234500u);
  CHECK(m.stock == "AAPL    ");
}

TEST(add_with_mpid) {
  std::vector<std::uint8_t> b(2 + wire::kAddMpid);
  CHECK_EQ(encode::add(b.data(), 1, 5, 9, Side::Buy, 10, "MSFT", 100, true), b.size());
  Message m;
  CHECK(parse_frame(b.data(), b.size(), m).status == ParseStatus::Ok);
  CHECK_EQ(m.type, 'F');
  CHECK(m.side == Side::Buy);
  CHECK_EQ(m.price, 100u);
}

TEST(big_endian_byte_order) {
  // Hand-written bytes, independent of the encoder: a Delete of ref 0x0000000000000102.
  const std::uint8_t raw[] = {0x00, 0x13, 'D', 0x00, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2A,
                              0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02};
  static_assert(sizeof(raw) == 2 + wire::kDelete);
  Message m;
  CHECK(parse_frame(raw, sizeof raw, m).status == ParseStatus::Ok);
  CHECK_EQ(m.locate, 9);
  CHECK_EQ(m.timestamp, 42u);
  CHECK_EQ(m.ref, 0x0102ull);
}

TEST(all_supported_types) {
  std::uint8_t b[64];
  Message m;
  std::size_t n = encode::stock_directory(b, 3, 1, "IBM");
  CHECK(parse_frame(b, n, m).status == ParseStatus::Ok);
  CHECK_EQ(m.type, 'R');
  CHECK(m.stock == "IBM     ");
  n = encode::executed(b, 3, 2, 55, 40, 999);
  CHECK(parse_frame(b, n, m).status == ParseStatus::Ok);
  CHECK_EQ(m.type, 'E'); CHECK_EQ(m.ref, 55u); CHECK_EQ(m.shares, 40u);
  n = encode::executed_price(b, 3, 2, 55, 40, 999, 777);
  CHECK(parse_frame(b, n, m).status == ParseStatus::Ok);
  CHECK_EQ(m.type, 'C'); CHECK_EQ(m.price, 777u);
  n = encode::cancel(b, 3, 2, 55, 15);
  CHECK(parse_frame(b, n, m).status == ParseStatus::Ok);
  CHECK_EQ(m.type, 'X'); CHECK_EQ(m.shares, 15u);
  n = encode::del(b, 3, 2, 55);
  CHECK(parse_frame(b, n, m).status == ParseStatus::Ok);
  CHECK_EQ(m.type, 'D');
  n = encode::replace(b, 3, 2, 55, 56, 90, 321);
  CHECK(parse_frame(b, n, m).status == ParseStatus::Ok);
  CHECK_EQ(m.type, 'U'); CHECK_EQ(m.ref, 55u); CHECK_EQ(m.new_ref, 56u);
  CHECK_EQ(m.shares, 90u); CHECK_EQ(m.price, 321u);
}

TEST(unknown_type_is_skipped_by_length) {
  std::uint8_t b[32];
  std::size_t n = encode::system_event(b, 1, 'O');
  Message m;
  Frame f = parse_frame(b, n, m);
  CHECK(f.status == ParseStatus::Skipped);
  CHECK_EQ(f.consumed, n);
}

TEST(truncated_at_every_length) {
  std::vector<std::uint8_t> b(2 + wire::kReplace);
  encode::replace(b.data(), 1, 1, 2, 3, 4, 5);
  for (std::size_t n = 0; n < b.size(); ++n) {
    // Exact-size heap copy so AddressSanitizer would flag any over-read.
    std::vector<std::uint8_t> prefix(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(n));
    Message m;
    Frame f = parse_frame(prefix.data(), prefix.size(), m);
    CHECK(f.status == ParseStatus::Truncated);
    CHECK_EQ(f.consumed, 0u);
  }
}

TEST(malformed_cases) {
  Message m;
  const std::uint8_t zero_len[] = {0x00, 0x00, 'A'};
  Frame f = parse_frame(zero_len, sizeof zero_len, m);
  CHECK(f.status == ParseStatus::Malformed);
  CHECK_EQ(f.consumed, 2u);

  // Delete message with a payload one byte too long.
  std::vector<std::uint8_t> b(2 + wire::kDelete + 1, 0);
  b[1] = static_cast<std::uint8_t>(wire::kDelete + 1);
  b[2] = 'D';
  f = parse_frame(b.data(), b.size(), m);
  CHECK(f.status == ParseStatus::Malformed);
  CHECK_EQ(f.consumed, b.size());

  // Bad side character.
  std::vector<std::uint8_t> a(2 + wire::kAdd);
  encode::add(a.data(), 1, 1, 1, Side::Buy, 1, "X", 1);
  a[2 + 19] = 'Q';
  CHECK(parse_frame(a.data(), a.size(), m).status == ParseStatus::Malformed);
}

TEST(stream_walk_mixed) {
  std::vector<std::uint8_t> s(256);
  std::size_t off = 0;
  off += encode::system_event(s.data() + off, 1, 'O');
  off += encode::add(s.data() + off, 1, 2, 10, Side::Buy, 5, "ZZ", 50);
  off += encode::del(s.data() + off, 1, 3, 10);
  s.resize(off);
  std::size_t pos = 0;
  int ok = 0, skipped = 0;
  while (pos < s.size()) {
    Message m;
    Frame f = parse_frame(s.data() + pos, s.size() - pos, m);
    REQUIRE(f.consumed > 0);
    ok += f.status == ParseStatus::Ok;
    skipped += f.status == ParseStatus::Skipped;
    pos += f.consumed;
  }
  CHECK_EQ(ok, 2);
  CHECK_EQ(skipped, 1);
  CHECK_EQ(pos, s.size());
}

MINITEST_MAIN()
