// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/ExecutionContext.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <isoline/fiber/FiberStack.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::runtime
{

namespace
{
    /// The build flavours whose frames differ enough to need a hop cost of their own.
    enum class BuildFlavour : uint8_t
    {
        Optimized,    ///< NDEBUG, no sanitizer: the release presets.
        Instrumented, ///< A sanitizer, or no optimization: the debug presets, whose frames are larger.
    };

    /// One flavour's hop cost: Calls.stackPerHop's and Typed.stackPerDirectReentryHop's largest bytesPerHop
    /// and base, times 2 (P12 reconciliation item 22), measured on x86-64 Linux with Clang 22. The recipe:
    /// `isoline_component_test "Calls.stackPerHop"` and `"Typed.stackPerDirectReentryHop"` (hidden,
    /// [measure]) in the flavour's preset, the largest of each column printed, doubled; the test
    /// Calls.hopCostTableCoversThisBuild holds the row to what the build measures. Per hop and base, in
    /// bytes, the compiled engine's the largest of each: Optimized is clang-release (Calls 5712 and 6272,
    /// direct re-entry 4592 and 4336); Instrumented is clang-asan (Calls 12768 and 14752, direct re-entry
    /// 16288 and 15872). GCC, MSVC and arm64 have no measurement of their own yet and read the same rows: a
    /// GCC or MSVC frame larger than twice Clang's would fail that test on its lane. Both measure every
    /// engine the build runs: the reference, the interpreter and, where the host runs compiled code, the
    /// compiled one (component::runtime::testing::enginesWithCompiled()).
    struct HopCostRow
    {
        BuildFlavour flavour; ///< The flavour; equal to the row's index.
        HopCost cost;         ///< Its cost.
    };

    constexpr auto HopCostTable = std::to_array<HopCostRow>({
        { .flavour = BuildFlavour::Optimized, .cost = HopCost { .bytesPerHop = 11424, .base = 12544 } },
        { .flavour = BuildFlavour::Instrumented, .cost = HopCost { .bytesPerHop = 32576, .base = 31744 } },
    });

// A sanitizer (Clang's and GCC 14's spelling, then older GCC's), or a build without NDEBUG: the instrumented
// row.
#ifdef __has_feature
    #if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
    constexpr auto SanitizedBuild = BuildFlavour::Instrumented;
    #else
    constexpr auto SanitizedBuild = BuildFlavour::Optimized;
    #endif
#elif defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    constexpr auto SanitizedBuild = BuildFlavour::Instrumented;
#else
    constexpr auto SanitizedBuild = BuildFlavour::Optimized;
#endif
#ifdef NDEBUG
    constexpr auto AssertingBuild = BuildFlavour::Optimized;
#else
    constexpr auto AssertingBuild = BuildFlavour::Instrumented;
#endif
    // Instrumented, the larger frames, wins.
    constexpr auto ThisBuild = std::max(SanitizedBuild, AssertingBuild);
} // namespace

HopCost buildHopCost() noexcept
{
    return HopCostTable[static_cast<std::size_t>(ThisBuild)].cost;
}

ExecutionContext ExecutionContext::ofFiberStack(Store const& store,
                                                fiber::FiberStack const& stack,
                                                std::optional<uint32_t> nestingCap) noexcept
{
    if (stack.placement() == fiber::StackPlacement::System)
        return ExecutionContext { store, std::nullopt, nestingCap };
    return ExecutionContext { store,
                              StackRange { .lowest = stack.lowest(), .top = stack.top() },
                              nestingCap };
}

ExecutionContext::~ExecutionContext()
{
    ISOLINE_PRECONDITION(_use == Use::Idle && _invocationDepth == 0 && !_heldDepth.has_value());
}

ExecutionContextSwitch::ExecutionContextSwitch(Store& store, ExecutionContext& context) noexcept:
    _store { &store },
    _previous { &store.switchExecutionContext(context) },
    _floatEnvironment { *store._roundingMode, FloatRestorePolicy::Always }
{
}

ExecutionContextSwitch::~ExecutionContextSwitch()
{
    _store->switchExecutionContext(*_previous);
}

} // namespace isoline::runtime
