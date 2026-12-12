// Counts calls to global operator new. Include in exactly ONE translation
// unit of an executable (it defines the replacement operators). Used by the
// no-allocation test and by the benchmark to check "no heap allocation on the
// hot path" instead of just asserting it.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>

namespace ob::alloc_counter {
inline std::atomic<std::size_t> g_news{0};
inline std::size_t count() noexcept { return g_news.load(std::memory_order_relaxed); }
}  // namespace ob::alloc_counter

void* operator new(std::size_t n) {
  ob::alloc_counter::g_news.fetch_add(1, std::memory_order_relaxed);
  if (void* p = std::malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
