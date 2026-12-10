// SPDX-License-Identifier: Apache-2.0
#pragma once
// A shadow-stack allocator that maps nothing: it hands out distinct made-up regions, records every call in
// order, and refuses the maps it is told to. Test support, linked into no shipped binary.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <vector>

#include <isoline/fiber/FiberError.hpp>
#include <isoline/fiber/ShadowStackAllocator.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>

namespace isoline::fiber::testing
{

/// Which IShadowStackAllocator call a ShadowStackCall is.
enum class ShadowStackCallKind : uint8_t
{
    Map,   ///< map(), which succeeded.
    Unmap, ///< unmap().
};

/// One call a FakeShadowStackAllocator saw.
struct ShadowStackCall
{
    ShadowStackCallKind kind = ShadowStackCallKind::Map; ///< Which call.
    ShadowStackRegion region {};                         ///< The region mapped or unmapped.

    /// Calls are equal when both their kind and their region are.
    [[nodiscard]] friend constexpr bool operator==(ShadowStackCall const&,
                                                   ShadowStackCall const&) noexcept = default;
};

/// Records shadow-stack calls; maps nothing.
class FakeShadowStackAllocator final: public IShadowStackAllocator
{
  public:
    /// @param enforcement What enforcement() answers.
    /// @param refusedMap Which map() call, counted from 1, refuses; none when every map succeeds.
    explicit FakeShadowStackAllocator(platform::ShadowStackEnforcement enforcement,
                                      std::optional<std::size_t> refusedMap = std::nullopt) noexcept:
        _enforcement { enforcement }, _refusedMap { refusedMap }
    {
    }

    /// @copydoc IShadowStackAllocator::enforcement
    [[nodiscard]] platform::ShadowStackEnforcement enforcement() const noexcept override
    {
        return _enforcement;
    }

    /// @copydoc IShadowStackAllocator::map
    [[nodiscard]] std::expected<ShadowStackRegion, FiberError> map(uint64_t bytes) noexcept override
    {
        ++_maps;
        if (_refusedMap == _maps)
            return std::unexpected { FiberError::ShadowStackUnavailable };
        auto const region = ShadowStackRegion { .base = _nextBase, .bytes = bytes };
        _nextBase += bytes + RegionGap;
        _calls.push_back({ .kind = ShadowStackCallKind::Map, .region = region });
        return region;
    }

    /// @copydoc IShadowStackAllocator::unmap
    void unmap(ShadowStackRegion region) noexcept override
    {
        _calls.push_back({ .kind = ShadowStackCallKind::Unmap, .region = region });
    }

    /// Every successful map and every unmap, in order.
    /// @return A copy of them.
    [[nodiscard]] std::vector<ShadowStackCall> calls() const { return _calls; }

    /// The regions mapped, in order.
    /// @return Them.
    [[nodiscard]] std::vector<ShadowStackRegion> mapped() const
    {
        return regionsOf(ShadowStackCallKind::Map);
    }

    /// The regions unmapped, in order.
    /// @return Them.
    [[nodiscard]] std::vector<ShadowStackRegion> unmapped() const
    {
        return regionsOf(ShadowStackCallKind::Unmap);
    }

  private:
    /// The space between two made-up regions.
    static constexpr auto RegionGap = std::uintptr_t { 0x10'0000 };

    /// The regions of the calls of @p kind.
    [[nodiscard]] std::vector<ShadowStackRegion> regionsOf(ShadowStackCallKind kind) const
    {
        auto regions = std::vector<ShadowStackRegion> {};
        for (auto const& call: _calls)
            if (call.kind == kind)
                regions.push_back(call.region);
        return regions;
    }

    platform::ShadowStackEnforcement _enforcement; ///< What enforcement() answers.
    std::optional<std::size_t> _refusedMap;        ///< Which map() refuses.
    std::size_t _maps = 0;                         ///< map() calls so far.
    std::uintptr_t _nextBase = 0x7000'0000'0000;   ///< The next made-up region's base.
    std::vector<ShadowStackCall> _calls;           ///< The calls, in order.
};

} // namespace isoline::fiber::testing
