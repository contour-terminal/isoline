// SPDX-License-Identifier: Apache-2.0
#pragma once
// A fiber's stack (P12 D4): one reservation made through the injected platform::IVirtualMemory, a guard
// region below and the usable stack above, which the OS commits as it is touched; and, where the process runs
// on a shadow stack, the fiber's own shadow stack (D5).

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/platform/VirtualMemory.hpp>

namespace isoline::fiber
{

/// The inaccessible region below every Isoline-placed fiber stack: larger than the largest host frame (lift
/// and lower's ~10 KiB scratch frame), so that no frame steps over it and an overflow faults on it.
inline constexpr uint64_t FiberGuardBytes = uint64_t { 64 } * 1024;

/// What a fiber stack is asked for.
struct FiberStackConfig
{
    uint64_t usableBytes = 0; ///< The usable size, rounded up to the page size; not 0.
};

/// Who placed a fiber stack.
enum class StackPlacement : uint8_t
{
    Isoline, ///< Isoline: a reservation of its own, guard and usable stack (SystemFiberStackAllocator).
    System,  ///< The OS, which keeps its address to itself (WindowsFiber's CreateFiberEx).
};

/// Whether a fiber may start on a stack's shadow stack: its first entry consumes the token the kernel put
/// there (ShadowStackAllocator.hpp).
enum class ShadowStackToken : uint8_t
{
    Fresh, ///< No fiber entered it yet; a stack without a shadow stack has no token to spend.
    Spent, ///< A fiber did: renewShadowStack() before the next one starts.
};

/// A fiber's stack. Move-only; releases what it owns (the reservation, the shadow stack) in its destructor.
class FiberStack
{
  public:
    /// Takes ownership of an Isoline-placed stack: @p reservation's first FiberGuardBytes are its guard, the
    /// @p usableBytes above them its usable stack.
    /// @param memory The memory @p reservation was made from; must outlive this.
    /// @param shadowStacks The allocator @p shadowStack was mapped from; must outlive this.
    /// @param reservation The whole reservation.
    /// @param usableBytes The usable size, a multiple of the page size.
    /// @param shadowStack The fiber's shadow stack, if the process runs on one.
    FiberStack(platform::IVirtualMemory& memory,
               IShadowStackAllocator& shadowStacks,
               platform::Region reservation,
               uint64_t usableBytes,
               std::optional<ShadowStackRegion> shadowStack) noexcept;

    /// A stack the OS places: only its size is known.
    /// @param usableBytes Its usable size.
    /// @return It.
    [[nodiscard]] static FiberStack systemPlaced(uint64_t usableBytes) noexcept;

    FiberStack(FiberStack&& other) noexcept;
    FiberStack& operator=(FiberStack&& other) noexcept;
    FiberStack(FiberStack const&) = delete;
    FiberStack& operator=(FiberStack const&) = delete;
    ~FiberStack();

    /// Who placed it.
    /// @return The placement.
    [[nodiscard]] StackPlacement placement() const noexcept { return _placement; }

    /// The usable stack. Pre (checked): Isoline-placed.
    /// @return Its bytes, lowest() to top().
    [[nodiscard]] std::span<std::byte> usable() const noexcept;

    /// The first usable byte. Pre (checked): Isoline-placed.
    /// @return Its address.
    [[nodiscard]] std::uintptr_t lowest() const noexcept;

    /// One past the last usable byte, 16-aligned: where the first frame starts. Pre (checked):
    /// Isoline-placed.
    /// @return Its address.
    [[nodiscard]] std::uintptr_t top() const noexcept;

    /// The usable size, either placement.
    /// @return It, in bytes.
    [[nodiscard]] uint64_t usableBytes() const noexcept { return _usableBytes; }

    /// Whether a fresh stack for @p config would be exactly this one's size: its usable size rounded up to
    /// the page size is this one's (a system-placed stack's is the size asked for).
    /// @param config What a stack is asked for.
    /// @return Whether this stack serves it exactly.
    [[nodiscard]] bool fits(FiberStackConfig config) const noexcept;

    /// The fiber's shadow stack.
    /// @return It; none where the process runs on none, or the stack is the OS's.
    [[nodiscard]] std::optional<ShadowStackRegion> shadowStack() const noexcept { return _shadowStack; }

    /// Whether a fiber may start on the shadow stack as it is.
    /// @return The token's state.
    [[nodiscard]] ShadowStackToken shadowStackToken() const noexcept { return _shadowStackToken; }

    /// Records that a fiber entered the stack, which consumed its shadow stack's token; nothing without a
    /// shadow stack.
    void markShadowStackEntered() noexcept;

    /// Unmaps the shadow stack and maps a fresh one of the same size, whose token no switch consumed yet (a
    /// reused stack's next fiber needs one, D5); nothing for a stack that never had one. After a refusal, the
    /// next call tries again.
    /// @return Nothing; or ShadowStackUnavailable, after which the stack has no shadow stack and its token is
    ///         Spent.
    [[nodiscard]] std::expected<void, FiberError> renewShadowStack() noexcept;

    /// Decommits the usable pages (protect None) and commits them again (protect ReadWrite): their memory
    /// goes back to the system, and the next touch commits a zeroed page. Pre (checked): Isoline-placed.
    /// @return Nothing; or CommitRefused.
    [[nodiscard]] std::expected<void, FiberError> decommit() noexcept;

  private:
    /// A system-placed stack of @p usableBytes.
    explicit FiberStack(uint64_t usableBytes) noexcept;

    /// Releases what it owns and forgets it.
    void releaseOwned() noexcept;

    /// The usable stack's region of the reservation.
    [[nodiscard]] platform::Region usableRegion() const noexcept;

    platform::IVirtualMemory* _memory;             ///< Where the reservation came from; null when none.
    IShadowStackAllocator* _shadowStacks;          ///< Where the shadow stack came from; null when none.
    platform::Region _reservation;                 ///< The reservation; empty when none.
    uint64_t _usableBytes;                         ///< The usable size.
    std::optional<ShadowStackRegion> _shadowStack; ///< The shadow stack, if any.
    StackPlacement _placement;                     ///< Who placed it.
    /// Whether a fiber may start on the shadow stack.
    ShadowStackToken _shadowStackToken = ShadowStackToken::Fresh;
};

} // namespace isoline::fiber
