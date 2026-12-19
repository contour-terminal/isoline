// SPDX-License-Identifier: Apache-2.0
#pragma once
// A fiber's own shadow stack (P12 D5): where the process runs on one (Intel CET's on x86-64, the Guarded
// Control Stack on arm64), each fiber stack gets its own, mapped by the kernel with a restore (x86-64) or cap
// (arm64) token at its top, which the switch's rstorssp or gcsss1 consumes on the fiber's first entry.

#include <array>
#include <cstdint>
#include <expected>
#include <utility>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>

namespace isoline::fiber
{

/// A shadow stack the kernel mapped.
struct ShadowStackRegion
{
    std::uintptr_t base = 0; ///< Its lowest address.
    uint64_t bytes = 0;      ///< Its size, a multiple of the page size.

    /// One past its highest address: where its token lies just below.
    /// @return base + bytes.
    [[nodiscard]] constexpr std::uintptr_t top() const noexcept { return base + bytes; }

    /// Regions are equal when they span the same bytes.
    [[nodiscard]] friend constexpr bool operator==(ShadowStackRegion const&,
                                                   ShadowStackRegion const&) noexcept = default;
};

/// Where a fresh shadow stack's first switch-in pointer lies relative to its top, per architecture: what the
/// switch hands rstorssp (x86-64, the token at the pointer − 8) or gcsss1 (arm64, the cap token itself). One
/// row of FiberShadowStackTable.
struct FiberShadowStackRow
{
    platform::Architecture architecture = platform::Architecture::X64; ///< The architecture.
    /// The pointer's offset from ShadowStackRegion::top(): x86-64's SSP is the top, its restore token at the
    /// top − 8; arm64's GCSPR is the cap token's address, the top − 8 (map_shadow_stack(2) with
    /// SHADOW_STACK_SET_TOKEN puts either token there).
    int64_t initialFromTop = 0;
};

/// Every platform::Architecture, at its enumerator's index. Other has no shadow stack: never read.
inline constexpr auto FiberShadowStackTable = std::to_array<FiberShadowStackRow>({
    { .architecture = platform::Architecture::X64, .initialFromTop = 0 },
    { .architecture = platform::Architecture::Arm64, .initialFromTop = -8 },
    { .architecture = platform::Architecture::Other, .initialFromTop = 0 },
});

static_assert(meta::firstMisplacedRow<platform::LastArchitecture>(FiberShadowStackTable,
                                                                  &FiberShadowStackRow::architecture)
                  == meta::NoMisplacedRow,
              "FiberShadowStackTable has one row per enumerator, at its index");

/// Where a fresh shadow stack's first switch-in pointer lies on @p architecture.
/// @param region The fresh shadow stack.
/// @param architecture The architecture.
/// @return The pointer the switch loads for its first entry.
[[nodiscard]] constexpr std::uintptr_t initialShadowStackPointer(ShadowStackRegion const& region,
                                                                 platform::Architecture architecture) noexcept
{
    auto const offset = FiberShadowStackTable[std::to_underlying(architecture)].initialFromTop;
    return static_cast<std::uintptr_t>(static_cast<int64_t>(region.top()) + offset);
}

namespace detail
{
    /// What map_shadow_stack(2) answered, as map()'s result.
    /// @param address What the system call returned: the region's address, or -1.
    /// @param bytes The size it was asked for.
    /// @return The region; or ShadowStackUnavailable.
    [[nodiscard]] constexpr std::expected<ShadowStackRegion, FiberError> shadowStackOfCall(
        int64_t address, uint64_t bytes) noexcept
    {
        if (address == -1)
            return std::unexpected { FiberError::ShadowStackUnavailable };
        return ShadowStackRegion { .base = static_cast<std::uintptr_t>(address), .bytes = bytes };
    }
} // namespace detail

/// Maps and unmaps fibers' shadow stacks. Reached only through this interface, so that a test can refuse a
/// map or record the calls.
class IShadowStackAllocator
{
  public:
    virtual ~IShadowStackAllocator() = default;

    /// Whether this process runs on a shadow stack: whether a fiber needs one.
    /// @return The enforcement.
    [[nodiscard]] virtual platform::ShadowStackEnforcement enforcement() const noexcept = 0;

    /// Maps a shadow stack: map_shadow_stack(0, bytes, SHADOW_STACK_SET_TOKEN), the token at base + bytes
    /// − 8.
    /// @param bytes Its size, a non-zero multiple of the page size.
    /// @return The region; or ShadowStackUnavailable.
    [[nodiscard]] virtual std::expected<ShadowStackRegion, FiberError> map(uint64_t bytes) noexcept = 0;

    /// Unmaps a shadow stack map() returned.
    /// @param region It.
    virtual void unmap(ShadowStackRegion region) noexcept = 0;
};

/// The system's shadow stacks: map_shadow_stack(2) and munmap on Linux (ShadowStackAllocatorLinux.cpp); none
/// elsewhere (ShadowStackAllocatorNone.cpp), where map() refuses. Windows' fibers get theirs from the OS
/// (Task 2's WindowsFiber).
class SystemShadowStackAllocator final: public IShadowStackAllocator
{
  public:
    /// @param enforcement Whether this process runs on a shadow stack
    ///        (platform::IShadowStackStatus::enforcement()).
    explicit SystemShadowStackAllocator(platform::ShadowStackEnforcement enforcement) noexcept:
        _enforcement { enforcement }
    {
    }

    /// @copydoc IShadowStackAllocator::enforcement
    [[nodiscard]] platform::ShadowStackEnforcement enforcement() const noexcept override
    {
        return _enforcement;
    }

    /// @copydoc IShadowStackAllocator::map
    [[nodiscard]] std::expected<ShadowStackRegion, FiberError> map(uint64_t bytes) noexcept override;

    /// @copydoc IShadowStackAllocator::unmap
    void unmap(ShadowStackRegion region) noexcept override;

  private:
    platform::ShadowStackEnforcement _enforcement; ///< Whether this process runs on a shadow stack.
};

} // namespace isoline::fiber
