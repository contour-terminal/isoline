// SPDX-License-Identifier: Apache-2.0
//
// What component.h's objects are (plan P17b, Task 1): a loaded api::Component with the engine that loaded it,
// and the options it is loaded with. The keyed features and caps are rows over the component model's own
// tables, one per ComponentFeature and per ComponentLimit, so a new feature or cap is a row here, and a C key
// without a row is refused, never cast.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/c/component.h>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::c::detail
{

// --- keyed features ------------------------------------------------------------

/// One gated feature's key.
struct CComponentFeatureRow
{
    isoline_component_feature_t key;     ///< The C key; the enumerator's number plus one.
    component::ComponentFeature feature; ///< The feature.
};

/// The feature keys, one row per ComponentFeature, in enumerator order.
inline constexpr auto CComponentFeatureRows = std::to_array<CComponentFeatureRow>({
    { ISOLINE_COMPONENT_FEATURE_ASYNC, component::ComponentFeature::Async },
    { ISOLINE_COMPONENT_FEATURE_MAP, component::ComponentFeature::Map },
    { ISOLINE_COMPONENT_FEATURE_IMPLEMENTS, component::ComponentFeature::Implements },
    { ISOLINE_COMPONENT_FEATURE_VALUES, component::ComponentFeature::Values },
    { ISOLINE_COMPONENT_FEATURE_NESTED_NAMESPACES, component::ComponentFeature::NestedNamespaces },
    { ISOLINE_COMPONENT_FEATURE_MORE_ASYNC_BUILTINS, component::ComponentFeature::MoreAsyncBuiltins },
    { ISOLINE_COMPONENT_FEATURE_STACKFUL_ASYNC, component::ComponentFeature::StackfulAsync },
    { ISOLINE_COMPONENT_FEATURE_THREADING, component::ComponentFeature::Threading },
    { ISOLINE_COMPONENT_FEATURE_SHARED_THREADING, component::ComponentFeature::SharedThreading },
    { ISOLINE_COMPONENT_FEATURE_FIXED_LENGTH_LISTS, component::ComponentFeature::FixedLengthLists },
    { ISOLINE_COMPONENT_FEATURE_ERROR_CONTEXT, component::ComponentFeature::ErrorContext },
    { ISOLINE_COMPONENT_FEATURE_CANONICAL_INTERFACE_NAMES,
      component::ComponentFeature::CanonicalInterfaceNames },
    { ISOLINE_COMPONENT_FEATURE_MEMORY64, component::ComponentFeature::Memory64 },
    { ISOLINE_COMPONENT_FEATURE_GETTERS_SETTERS, component::ComponentFeature::GettersSetters },
    { ISOLINE_COMPONENT_FEATURE_FORWARD, component::ComponentFeature::Forward },
    { ISOLINE_COMPONENT_FEATURE_UNION, component::ComponentFeature::Union },
});
static_assert(meta::rowsAtEnumeratorIndex<component::LastComponentFeature>(CComponentFeatureRows,
                                                                           &CComponentFeatureRow::feature),
              "CComponentFeatureRows: one row per ComponentFeature, at its enumerator's index");
static_assert(std::ranges::all_of(CComponentFeatureRows,
                                  [](CComponentFeatureRow const& row) {
                                      return row.key
                                             == static_cast<isoline_component_feature_t>(row.feature) + 1;
                                  }),
              "a component feature's key is its enumerator's number plus one");

/// The row of the feature key @p key, or null for a key the C API does not know.
[[nodiscard]] constexpr auto componentFeatureRow(isoline_component_feature_t key) noexcept
    -> CComponentFeatureRow const*
{
    return key >= 1 && key <= CComponentFeatureRows.size() ? &CComponentFeatureRows[key - 1] : nullptr;
}

// --- keyed caps ----------------------------------------------------------------

/// One cap's key.
struct CComponentLimitRow
{
    isoline_component_limit_t key;   ///< The C key; the enumerator's number plus one.
    component::ComponentLimit limit; ///< The cap.
    uint64_t maximum;                ///< The largest value it takes: its member's width.
    void (*set)(component::ComponentLimits& limits, uint64_t value) noexcept; ///< Writes it, at most maximum.
};

/// A row's setter and maximum for the ComponentLimits member @p Field, whose width bounds its values.
template <auto Field>
struct ComponentLimitField
{
    using Value = std::remove_cvref_t<decltype(std::declval<component::ComponentLimits&>().*Field)>;
    static constexpr auto Maximum = uint64_t { std::numeric_limits<Value>::max() };
    static constexpr void set(component::ComponentLimits& limits, uint64_t value) noexcept
    {
        limits.*Field = static_cast<Value>(value);
    }
};

/// The row of the cap @p Limit, set through the ComponentLimits member @p Field.
template <component::ComponentLimit Limit, auto Field>
[[nodiscard]] consteval auto componentLimitRow(isoline_component_limit_t key) -> CComponentLimitRow
{
    return CComponentLimitRow { .key = key,
                                .limit = Limit,
                                .maximum = ComponentLimitField<Field>::Maximum,
                                .set = &ComponentLimitField<Field>::set };
}

/// The cap keys, one row per ComponentLimit, in enumerator order.
inline constexpr auto CComponentLimitRows = std::to_array<CComponentLimitRow>({
    componentLimitRow<component::ComponentLimit::ComponentBytes,
                      &component::ComponentLimits::maxComponentBytes>(
        ISOLINE_COMPONENT_LIMIT_COMPONENT_BYTES),
    componentLimitRow<component::ComponentLimit::Nesting, &component::ComponentLimits::maxNesting>(
        ISOLINE_COMPONENT_LIMIT_NESTING),
    componentLimitRow<component::ComponentLimit::TypeDepth, &component::ComponentLimits::maxTypeDepth>(
        ISOLINE_COMPONENT_LIMIT_TYPE_DEPTH),
    componentLimitRow<component::ComponentLimit::TypeSize, &component::ComponentLimits::maxTypeSize>(
        ISOLINE_COMPONENT_LIMIT_TYPE_SIZE),
    componentLimitRow<component::ComponentLimit::Types, &component::ComponentLimits::maxTypes>(
        ISOLINE_COMPONENT_LIMIT_TYPES),
    componentLimitRow<component::ComponentLimit::Definitions, &component::ComponentLimits::maxDefinitions>(
        ISOLINE_COMPONENT_LIMIT_DEFINITIONS),
    componentLimitRow<component::ComponentLimit::DecodedItems, &component::ComponentLimits::maxDecodedItems>(
        ISOLINE_COMPONENT_LIMIT_DECODED_ITEMS),
    componentLimitRow<component::ComponentLimit::NameBytes, &component::ComponentLimits::maxNameBytes>(
        ISOLINE_COMPONENT_LIMIT_NAME_BYTES),
    componentLimitRow<component::ComponentLimit::CoreInstances,
                      &component::ComponentLimits::maxCoreInstances>(ISOLINE_COMPONENT_LIMIT_CORE_INSTANCES),
    componentLimitRow<component::ComponentLimit::ComponentInstances,
                      &component::ComponentLimits::maxComponentInstances>(
        ISOLINE_COMPONENT_LIMIT_COMPONENT_INSTANCES),
    componentLimitRow<component::ComponentLimit::InstantiationSteps,
                      &component::ComponentLimits::maxInstantiationSteps>(
        ISOLINE_COMPONENT_LIMIT_INSTANTIATION_STEPS),
    componentLimitRow<component::ComponentLimit::ResourceTypes,
                      &component::ComponentLimits::maxResourceTypes>(ISOLINE_COMPONENT_LIMIT_RESOURCE_TYPES),
    componentLimitRow<component::ComponentLimit::Handles, &component::ComponentLimits::maxHandles>(
        ISOLINE_COMPONENT_LIMIT_HANDLES),
    componentLimitRow<component::ComponentLimit::LiveValueBytes,
                      &component::ComponentLimits::maxLiveValueBytes>(
        ISOLINE_COMPONENT_LIMIT_LIVE_VALUE_BYTES),
    componentLimitRow<component::ComponentLimit::SubtypingSteps,
                      &component::ComponentLimits::maxSubtypingSteps>(
        ISOLINE_COMPONENT_LIMIT_SUBTYPING_STEPS),
    componentLimitRow<component::ComponentLimit::SubstitutedTypes,
                      &component::ComponentLimits::maxSubstitutedTypes>(
        ISOLINE_COMPONENT_LIMIT_SUBSTITUTED_TYPES),
    componentLimitRow<component::ComponentLimit::Modules, &component::ComponentLimits::maxModules>(
        ISOLINE_COMPONENT_LIMIT_MODULES),
    componentLimitRow<component::ComponentLimit::Components, &component::ComponentLimits::maxComponents>(
        ISOLINE_COMPONENT_LIMIT_COMPONENTS),
    componentLimitRow<component::ComponentLimit::Instances, &component::ComponentLimits::maxInstances>(
        ISOLINE_COMPONENT_LIMIT_INSTANCES),
    componentLimitRow<component::ComponentLimit::Functions, &component::ComponentLimits::maxFunctions>(
        ISOLINE_COMPONENT_LIMIT_FUNCTIONS),
    componentLimitRow<component::ComponentLimit::Exports, &component::ComponentLimits::maxExports>(
        ISOLINE_COMPONENT_LIMIT_EXPORTS),
    componentLimitRow<component::ComponentLimit::CoreTables, &component::ComponentLimits::maxCoreTables>(
        ISOLINE_COMPONENT_LIMIT_CORE_TABLES),
    componentLimitRow<component::ComponentLimit::CoreMemories, &component::ComponentLimits::maxCoreMemories>(
        ISOLINE_COMPONENT_LIMIT_CORE_MEMORIES),
    componentLimitRow<component::ComponentLimit::CoreGlobals, &component::ComponentLimits::maxCoreGlobals>(
        ISOLINE_COMPONENT_LIMIT_CORE_GLOBALS),
    componentLimitRow<component::ComponentLimit::CoreTags, &component::ComponentLimits::maxCoreTags>(
        ISOLINE_COMPONENT_LIMIT_CORE_TAGS),
    componentLimitRow<component::ComponentLimit::CoreMatchingSteps,
                      &component::ComponentLimits::maxCoreMatchingSteps>(
        ISOLINE_COMPONENT_LIMIT_CORE_MATCHING_STEPS),
    componentLimitRow<component::ComponentLimit::NestedCalls, &component::ComponentLimits::maxNestedCalls>(
        ISOLINE_COMPONENT_LIMIT_NESTED_CALLS),
    componentLimitRow<component::ComponentLimit::HostOwns, &component::ComponentLimits::maxHostOwns>(
        ISOLINE_COMPONENT_LIMIT_HOST_OWNS),
    componentLimitRow<component::ComponentLimit::Threads, &component::ComponentLimits::maxThreads>(
        ISOLINE_COMPONENT_LIMIT_THREADS),
    componentLimitRow<component::ComponentLimit::FiberHostReserve,
                      &component::ComponentLimits::fiberHostReserveBytes>(
        ISOLINE_COMPONENT_LIMIT_FIBER_HOST_RESERVE),
    componentLimitRow<component::ComponentLimit::FiberStackBytes,
                      &component::ComponentLimits::maxFiberStackBytes>(
        ISOLINE_COMPONENT_LIMIT_FIBER_STACK_BYTES),
});

/// Whether the rows are keyed 1, 2, … in enumerator order, one per ComponentLimit, each row's setter writing
/// the member LimitTable reads for its cap.
[[nodiscard]] consteval auto componentLimitRowsAreComplete() -> bool
{
    if (CComponentLimitRows.size() != component::ComponentLimitCount)
        return false;
    for (auto const index: std::views::iota(std::size_t { 0 }, CComponentLimitRows.size()))
    {
        auto const& row = CComponentLimitRows[index];
        if (row.key != index + 1 || static_cast<std::size_t>(row.limit) != index)
            return false;
        auto limits = component::ComponentLimits {};
        row.set(limits, 7);
        if (component::limitValue(limits, row.limit) != 7)
            return false;
    }
    return true;
}
static_assert(componentLimitRowsAreComplete(), "CComponentLimitRows: one row per ComponentLimit, in order");

/// The row of the cap key @p key, or null for a key the C API does not know.
[[nodiscard]] constexpr auto componentLimitRow(isoline_component_limit_t key) noexcept
    -> CComponentLimitRow const*
{
    return key >= 1 && key <= CComponentLimitRows.size() ? &CComponentLimitRows[key - 1] : nullptr;
}

// --- loading -------------------------------------------------------------------

/// Loads @p bytes as a component of @p engine with @p config, its core modules through @p loader and
/// validated by the engine's own validator: the one load path of isoline_component_new(), with the loader as
/// the seam a cache (or a test) serves modules through.
/// @return The component; or why it was refused, owned by the caller. Never throws.
[[nodiscard]] auto loadComponent(api::Engine const& engine,
                                 component::api::ComponentConfig const& config,
                                 std::span<std::byte const> bytes,
                                 component::api::ICoreModuleLoader& loader) noexcept
    -> std::expected<component::api::Component, isoline_error_t*>;

} // namespace isoline::c::detail

/// How components are loaded (component.h): the component model's configuration, and the cache their core
/// modules are compiled through, if any (borrowed).
struct isoline_component_options_t
{
    isoline::component::api::ComponentConfig config {}; ///< Features and caps.
    isoline_cache_t* cache = nullptr;                   ///< The cache; borrowed, null for none.
};

/// A loaded component (component.h): immutable, shared by every store that instantiates it, and the engine
/// that loaded it, kept alive with it.
struct isoline_component_t
{
    isoline::component::api::Component component;                  ///< The component.
    std::shared_ptr<isoline::c::detail::EngineState const> engine; ///< Its engine; never null.
    isoline::component::api::ComponentConfig config;               ///< What it was loaded with.
};
