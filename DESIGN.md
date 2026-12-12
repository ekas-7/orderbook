# Design notes

Each section gives the decision, what was rejected, and why. Where a choice costs something, the cost is stated.

## 1. Parser (`include/ob/itch.hpp`)

* **Decision.** `parse_frame(data, size, out)` reads the 2-byte big-endian length, checks it against the bytes
  available, checks that the payload length equals the specification's length for that type, and only then reads
  fields. Four outcomes: `Ok`, `Skipped` (unknown type, framing fine), `Truncated` (consumes nothing; caller may
  wait for more bytes or stop), `Malformed` (framing fine, payload wrong; frame is consumed so the caller can
  continue). Fields are read with shifts, not by casting the buffer to a struct.
* **Rejected: `reinterpret_cast` to packed structs plus `ntohl`.** It reads unaligned data, depends on struct
  layout and is undefined behaviour in standard C++. Byte shifts compile to the same loads and byte swaps with
  clang at `-O3`, and are well-defined. I did not inspect the generated assembly, so "the same" is the usual
  expectation, not something I measured.
* **Rejected: copying the stock symbol into the message.** `Message::stock` is a `string_view` into the input. The
  price is a lifetime rule (the buffer must outlive the message), documented in the header. The pipeline obeys it
  because the input buffer outlives both threads.
* **Why exact-length checks.** A length prefix is untrusted. If a type says 36 bytes and the frame says 20, reading
  field offsets up to 35 would over-read. Requiring `len == expected` makes every later offset in bounds.
* **Gap.** There is no recovery from a corrupted *length prefix*: after a bad length the stream is out of sync, and
  the parser will interpret later bytes as frames. It stays memory-safe (tested), but the results are garbage until
  it happens to stop. Real feeds resynchronise through MoldUDP64 sequence numbers, which are not implemented.

## 2. Order book (`include/ob/order_book.hpp`)

* **Decision: dense level array indexed by `price / tick`, with an occupancy bitmap per side.**
  Add, cancel and execute at a known price do no search at all. Best price is a cached index; when the best level
  empties, the next one is found with `countr_zero`/`countl_zero` over the bitmap.
* **Rejected: `std::map<Price, Level>`.** It allocates a node per level, chases pointers, and its allocator calls
  conflict with "no heap allocation after warm-up". It does allow any price. The cost of my choice: the price range
  must be bounded (`tick * max_ticks`), and each symbol pays for the whole range in memory (about 3 MB of levels
  at 65,536 ticks). Out-of-range or off-tick prices are rejected with `BadPrice`.
* **Rejected: sorted `std::vector` of levels with binary search.** Memory is compact and top-of-book is cache
  friendly, but inserting a new level is a memmove, which is O(levels) on a hot path. With a bounded range the dense
  array makes that cost zero.
* **Weak spot of the bitmap.** If the best level empties and the next occupied level is far away, the scan walks
  many words (at most `max_ticks / 64`, i.e. 1024 words at the default range). In normal books the next level is a
  few ticks away and the scan ends in the first word. A two-level bitmap would make the worst case 16 words; I did
  not build it because I have not seen the worst case matter.
* **Orders: fixed pool, 32-bit slots, intrusive doubly linked list per level.** Linking is by slot index, not by
  pointer, so records stay small (32 bytes) and the pool can be one `std::vector` allocated at construction.
  A doubly linked list makes removal of an arbitrary order O(1), which cancels and deletes need. The free list
  reuses the `next` field of unused records.
* **Rejected: `std::list` per level.** One heap node per order, allocation on every add.
* **Reference to slot: open-addressing hash map, Fibonacci hashing, linear probing, backward-shift deletion.**
  Backward shift avoids tombstones, so heavy churn does not lengthen probe sequences. It is kept at most 50% full by
  sizing it to twice the pool. Rejected `std::unordered_map`: node allocation per insert.
* **Replace.** ITCH `U` creates a new order (new reference) at the back of the queue. The book checks every
  precondition before mutating, so a rejected replace leaves the book unchanged. The old slot is freed before the
  new one is taken, so replace cannot fail with `PoolFull` even when the pool is full.
* **Status codes, not exceptions.** Bad input from a feed is expected, not exceptional. `Removed` is a second
  success code that tells the caller the order no longer exists (used by `Market` to keep its reference index in
  sync).
* **Not done.** No cross-thread access to a book; no attempt to repair crossed books.

## 3. Matching engine (`include/ob/matching_engine.hpp`)

* **Decision: the engine wraps `OrderBook` rather than duplicating it.** It uses two hooks: `front(side)` (the
  next order in priority) and `execute_front(side, qty)`. The loop is: look at the best opposite order, stop if the
  limit does not cross, trade `min(remaining, front.qty)` at the maker's price, repeat. Priority therefore comes
  from the book's structure, not from engine logic.
* **Trade order is deterministic** because the book's iteration order is a pure function of the input sequence;
  nothing depends on pointer values, hashing order or time.
* **Validation before matching.** A limit order with an invalid price is rejected before any trade, so a rejected
  order never partially executes.
* **Trades go to a callback** (`Sink`), so the engine allocates nothing. Rejected: returning a `std::vector<Trade>`.
* **Rejected: an engine with its own book.** Two copies of the priority logic would need two sets of tests and
  could disagree. The reference implementation in `tests/` is the independent second implementation.
* **Not modelled:** self-trade prevention, fill-or-kill, stop and iceberg orders, auctions, price bands, fees.

## 4. Single-producer single-consumer queue (`include/ob/spsc_queue.hpp`)

* **Structure.** Power-of-two ring. `tail_` (next write index) is written only by the producer; `head_` (next
  read index) only by the consumer. Both are free-running counters; the slot is `index & mask`. Full is
  `tail - head == capacity`, empty is `head == tail`. No slot is wasted.
* **Cached indices.** The producer keeps `cached_head_`, a private copy of the last `head_` it read, and checks
  fullness against it first. It reloads the shared `head_` only when the cached value says "full". The consumer
  mirrors this with `cached_tail_`. While the queue is neither empty nor full from a side's point of view, that
  side does not read the other side's cache line.
* **Cache-line separation.** The producer's fields (`tail_`, `cached_head_`) and the consumer's fields (`head_`,
  `cached_tail_`) each start on their own 128-byte boundary (the cache line size on Apple silicon). Without this,
  a store to `tail_` would invalidate the line holding `head_` in the other core (false sharing).
* **Memory-ordering argument.**
  1. *Data is visible before the index that announces it.* The producer writes the slot, then does
     `tail_.store(t + 1, release)`. The consumer does `tail_.load(acquire)`; if it sees `t + 1`, the
     release/acquire pair guarantees that every write the producer did before the store, including the slot
     contents, is visible. So the consumer never reads a half-written slot.
  2. *A slot is reused only after it has been read.* The consumer copies the slot out, then does
     `head_.store(h + 1, release)`. Before overwriting a slot, the producer must have seen (via
     `head_.load(acquire)`) a head that has moved past it; the release/acquire pair guarantees the consumer's read
     of the slot happened-before the producer's later write. So the producer never overwrites a slot still being
     read.
  3. *Why relaxed is enough for the owner's own index.* Only the producer ever writes `tail_`, so its own relaxed
     load returns its latest value; the same holds for `head_` and the consumer. No ordering is needed to read a
     value you wrote yourself.
  4. *Why the cached copies are safe.* A cached index is only ever stale in the safe direction. A stale
     `cached_head_` is at most the true head, so the producer may think the queue is fuller than it is and
     re-check, but never thinks there is room that does not exist. A stale `cached_tail_` is at most the true
     tail, so the consumer may think the queue is emptier than it is and re-check, but never reads a slot that has
     not been published.
  5. *Why not `seq_cst`.* Nothing here needs a single total order across the two indices. Each index has one writer
     and each hand-off is a one-way release/acquire edge. `seq_cst` would add a full barrier on every store on
     ARM for no benefit.
  What this argument does not cover: more than one producer or consumer. That breaks point 3 and is not supported.
  ThreadSanitizer passes the two-thread stress and the pipeline tests; that is evidence, not proof.
* **Rejected: a mutex and condition variable.** Blocking and syscalls on the hand-off path.
* **Rejected: `std::hardware_destructive_interference_size`.** Its value can differ between compilers and targets,
  and the layout of a shared structure should not. `kCacheLine = 128` is explicit; it is also a multiple of the
  64-byte line on x86, at the cost of some padding there.
* **Cost of the design.** Both threads spin when idle (`yield`/`pause` hint only); the queue never sleeps. That
  burns a core and is acceptable for a benchmark, not for a shared machine.
* **Measured outcome.** On this workload the two-thread pipeline was slower than one thread (README, "Measured
  results"). The queue is correct, but splitting parse from apply does not pay when the parse stage is this cheap.

## 5. Market routing (`include/ob/market.hpp`)

ITCH execute, cancel, delete and replace messages carry an order reference but no symbol, so `Market` keeps a
second hash map, reference to stock locate. This costs one extra lookup per non-add message. The alternative, one
global pool shared by all symbols, would remove it, but then a book would no longer be self-contained and the
differential test could not drive a single book in isolation. I chose testability.

## 6. Testing strategy

* The reference implementation (`tests/reference_book.hpp`) is deliberately naive: `std::map` and `std::list`. It
  shares no code with the real book, apart from the types and the validation rules, which it restates.
* Random operations are biased to hit edge cases: duplicates, zero and oversized quantities, off-tick and
  out-of-range prices, pool exhaustion, executing exactly the remaining size.
* Full-state comparison is every 1000 operations, not every operation, because it is O(book size). Statuses,
  best prices and counts are compared every operation, so a divergence is caught at or soon after the operation
  that causes it, and the seed reproduces it.
* A test that cannot fail proves nothing, so the differential tests assert that the pool limit was reached
  (book) and that many trades occurred (matching).

## 7. Benchmark design

See README "Measurement method". The main decision: single-operation percentiles are reported only from
single-operation timing, with the timer's overhead and tick printed beside them; batch timing is a separate,
differently-named row. The cost is that single-op numbers for fast operations bottom out at the clock tick.
