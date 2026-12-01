// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>

#include <isoline/Inline.hpp>
#include <isoline/component/canonical/Trap.hpp>

namespace isoline::component::canonical
{

/// The trap of a range of guest memory past the memory's end.
/// @param address The range's first byte.
/// @param length Its length.
/// @param memorySize The memory's size.
/// @return OutOfBounds, naming the three.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] Trap outOfBounds(uint32_t address, uint64_t length, uint64_t memorySize);

/// checkRange()'s failing side, out of line: for a range checkRange() does not admit (its caller's
/// precondition), the alignment's precondition (checked: a power of two), then the trap.
/// @param address The range's first byte.
/// @param length Its length.
/// @param alignment The alignment @p address must have.
/// @param memorySize The memory's size.
/// @return UnalignedPointer, or OutOfBounds; alignment is checked first.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] std::expected<void, Trap> rangeTrap(uint32_t address,
                                                  uint64_t length,
                                                  uint32_t alignment,
                                                  uint64_t memorySize);

/// Checks that @p length bytes at @p address are aligned to @p alignment and lie in a memory of
/// @p memorySize bytes (definitions.py's two trap_if of lift_flat_values and lower_flat_values), in
/// 64-bit arithmetic, so no range wraps.
/// @param address The range's first byte.
/// @param length Its length.
/// @param alignment The alignment @p address must have, a power of two (checked).
/// @param memorySize The memory's size.
/// @return Nothing, or UnalignedPointer, or OutOfBounds; alignment is checked first.
/// @throws std::bad_alloc When the trap's message cannot be stored.
[[nodiscard]] inline std::expected<void, Trap> checkRange(uint32_t address,
                                                          uint64_t length,
                                                          uint32_t alignment,
                                                          uint64_t memorySize)
{
    // The common case inline; the precondition and the traps out of line (rangeTrap()).
    if (std::has_single_bit(alignment) && address % alignment == 0 && length <= memorySize
        && address <= memorySize - length)
        return {};
    return rangeTrap(address, length, alignment, memorySize);
}

/// A component instance's linear memory and its `realloc`, as lifting and lowering reach them: by
/// copies only, every read or write bounds-checked against the memory's size at that moment. Task 15's
/// GuestMemory implements it through the store (A2); tests use a fake (canonical/testing/GuestDoubles.hpp).
///
/// An implementation may hand it a view of the whole memory (view()): then read(), write() and size() copy
/// and bound against that view with no call of the implementation (Task 23b), which the implementation
/// keeps current, renewing it after any guest code that may have grown and moved the memory. Without one
/// they reach the implementation's readAccess(), writeAccess() and sizeAccess().
class IGuestMemoryAccess
{
  public:
    virtual ~IGuestMemoryAccess() = default;

    /// Copies `out.size()` bytes from @p address into @p out, once.
    /// @param address The first byte's address.
    /// @param out Receives the bytes.
    /// @return Nothing, or OutOfBounds when a byte lies past the memory's end (nothing copied).
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, Trap> read(uint32_t address,
                                                                       std::span<std::byte> out)
    {
        if (_view.empty())
            return readAccess(address, out);
        if (out.empty() || out.size() > _view.size() || address > _view.size() - out.size())
            return checkRange(address, out.size(), 1, _view.size());
        std::memcpy(out.data(), _view.data() + address, out.size());
        return {};
    }

    /// Copies @p bytes into the memory at @p address.
    /// @param address The first byte's address.
    /// @param bytes The bytes.
    /// @return Nothing, or OutOfBounds when a byte lies past the memory's end (nothing written).
    /// @throws std::bad_alloc When the trap's message cannot be stored.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE std::expected<void, Trap> write(uint32_t address,
                                                                        std::span<std::byte const> bytes)
    {
        if (_view.empty())
            return writeAccess(address, bytes);
        if (bytes.empty() || bytes.size() > _view.size() || address > _view.size() - bytes.size())
            return checkRange(address, bytes.size(), 1, _view.size());
        std::memcpy(_view.data() + address, bytes.data(), bytes.size());
        return {};
    }

    /// The memory's size now: a `realloc` may have grown it.
    /// @return Its size in bytes.
    [[nodiscard]] uint64_t size()
    {
        if (_view.empty())
            return sizeAccess();
        return _view.size();
    }

    /// Calls the instance's `cabi_realloc` with `may_leave` cleared.
    /// @param old The block to resize, or 0 for a new one.
    /// @param oldSize Its size, or 0.
    /// @param alignment The alignment the result must have.
    /// @param newSize The size wanted.
    /// @return The block's address; or a trap: the guest's, CannotLeave, UnalignedPointer or OutOfBounds
    ///         for a misaligned, out-of-bounds or wrapping result, CannotEnter when the store locked
    ///         down meanwhile.
    [[nodiscard]] virtual std::expected<uint32_t, Trap> reallocate(uint32_t old,
                                                                   uint32_t oldSize,
                                                                   uint32_t alignment,
                                                                   uint32_t newSize) = 0;

    /// Polls the store (Store::poll(), PollSite::HostBulk) for one api::BulkPollBytes granule of host
    /// work: lifting and lowering call it after every api::BulkPollBytes bytes they copy.
    /// @return Nothing, or Interrupted, or the core trap the step charge ended in.
    [[nodiscard]] virtual std::expected<void, Trap> poll() = 0;

    /// Drops the view: guest code may have run since it was given, and grown and moved the memory. The next
    /// access asks the implementation, which may give a new one.
    void dropView() noexcept { _view = {}; }

  protected:
    IGuestMemoryAccess() = default;
    IGuestMemoryAccess(IGuestMemoryAccess const&) = default;
    IGuestMemoryAccess& operator=(IGuestMemoryAccess const&) = default;
    IGuestMemoryAccess(IGuestMemoryAccess&&) = default;
    IGuestMemoryAccess& operator=(IGuestMemoryAccess&&) = default;

    /// read() without a view.
    [[nodiscard]] virtual std::expected<void, Trap> readAccess(uint32_t address,
                                                               std::span<std::byte> out) = 0;

    /// write() without a view.
    [[nodiscard]] virtual std::expected<void, Trap> writeAccess(uint32_t address,
                                                                std::span<std::byte const> bytes) = 0;

    /// size() without a view, asked afresh each time.
    [[nodiscard]] virtual uint64_t sizeAccess() = 0;

    /// Hands the accesses a view of the whole memory, or none (empty), until the next view(): the
    /// implementation's promise that the memory is these bytes until guest code runs again.
    /// @param bytes The memory's bytes.
    void view(std::span<std::byte> bytes) noexcept { _view = bytes; }

    /// Whether the accesses go through a view.
    [[nodiscard]] bool hasView() const noexcept { return !_view.empty(); }

  private:
    std::span<std::byte> _view {}; ///< The whole memory, while the implementation keeps it current.
};

/// definitions.py's LiftLowerContext.reallocate: calls @p memory's `realloc`, then traps on a result not
/// aligned to @p alignment or whose @p newSize bytes pass the memory's end, its size asked after the
/// call, which may have grown it; in 64-bit arithmetic, so no result wraps.
/// @param memory The memory and its `realloc`.
/// @param old The block to resize, or 0 for a new one.
/// @param oldSize Its size, or 0.
/// @param alignment The alignment the result must have, a power of two (checked).
/// @param newSize The size wanted.
/// @return The block's address; or the trap of the call, UnalignedPointer, or OutOfBounds.
/// @throws std::bad_alloc When a trap's message cannot be stored.
[[nodiscard]] ISOLINE_HOT std::expected<uint32_t, Trap> reallocate(
    IGuestMemoryAccess& memory, uint32_t old, uint32_t oldSize, uint32_t alignment, uint32_t newSize);

} // namespace isoline::component::canonical
