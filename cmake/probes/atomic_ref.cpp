// SPDX-License-Identifier: Apache-2.0
//
// The std::atomic_ref probe (cmake/IsolineLanguageFeatures.cmake, runtime/AtomicAccess.hpp): what Isoline's
// shared-memory primitives use, in the forms they use it. An atomic_ref of each width, always lock-free and
// needing no more than its size as alignment, over bytes of a buffer; a relaxed and a sequentially consistent
// load and store, an exchange, a compare-exchange and each fetch operation. It compiles and links an
// expression of each: no feature macro decides (a library may define it before it has every width lock-free).

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace probe
{
template <typename T>
T exercise(std::byte* address)
{
    static_assert(std::atomic_ref<T>::is_always_lock_free);
    static_assert(std::atomic_ref<T>::required_alignment <= sizeof(T));
    auto cell = std::atomic_ref<T> { *reinterpret_cast<T*>(address) };
    cell.store(T { 1 }, std::memory_order_relaxed);
    cell.store(T { 2 }, std::memory_order_seq_cst);
    auto expected = cell.load(std::memory_order_relaxed);
    cell.compare_exchange_strong(expected, T { 3 });
    return static_cast<T>(cell.exchange(T { 4 }) + cell.fetch_add(T { 1 }) + cell.fetch_sub(T { 1 })
                          + cell.fetch_and(T { 7 }) + cell.fetch_or(T { 8 }) + cell.fetch_xor(T { 9 })
                          + cell.load(std::memory_order_seq_cst));
}
} // namespace probe

int main()
{
    alignas(8) std::byte bytes[8] {};
    return static_cast<int>(probe::exercise<std::uint8_t>(bytes) + probe::exercise<std::uint16_t>(bytes)
                            + probe::exercise<std::uint32_t>(bytes) + probe::exercise<std::uint64_t>(bytes));
}
