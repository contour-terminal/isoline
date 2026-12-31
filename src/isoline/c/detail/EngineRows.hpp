// SPDX-License-Identifier: Apache-2.0
//
// The keys and values of engine and store options (engine.h, store.h) against the C++ they stand for, one row
// per key or value (plan P17a, I1): the engines, the modes, the named feature sets, the CPU-feature choices,
// and the keyed limits, features and CPU features. Every option function reads these rows and nothing else,
// so a new limit, feature or CPU feature is a row here, and a C key without a row is refused, never cast.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <string_view>
#include <type_traits>
#include <utility>

#include <isoline/Features.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/c/detail/EnumRows.hpp>
#include <isoline/c/engine.h>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Limits.hpp>

namespace isoline::c::detail
{

// --- engines, modes, feature sets and CPU-feature choices ----------------------

/// One engine an embedder may ask for.
struct ExecutionEngineRow
{
    isoline_execution_engine_t cEngine;             ///< The C constant.
    std::optional<runtime::ExecutionEngine> engine; ///< The engine; none for the default, resolved per host.
};

/// The engines, the default first, then one row per runtime::ExecutionEngine in enumerator order.
inline constexpr auto ExecutionEngineRows = std::to_array<ExecutionEngineRow>({
    { ISOLINE_EXECUTION_ENGINE_DEFAULT, std::nullopt },
    { ISOLINE_EXECUTION_ENGINE_REFERENCE, runtime::ExecutionEngine::Reference },
    { ISOLINE_EXECUTION_ENGINE_INTERPRETER, runtime::ExecutionEngine::Interpreter },
    { ISOLINE_EXECUTION_ENGINE_COMPILED, runtime::ExecutionEngine::Compiled },
});
static_assert(ExecutionEngineRows.size() == meta::EnumeratorCount<runtime::LastExecutionEngine> + 1,
              "one row per ExecutionEngine, and the default");
static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, ExecutionEngineRows.size()))
        {
            auto const& row = ExecutionEngineRows[index];
            if (row.cEngine != index || row.engine.has_value() != (index != 0)
                || (index != 0 && static_cast<std::size_t>(*row.engine) != index - 1))
                return false;
        }
        return true;
    }(),
    "ExecutionEngineRows: the default, then each engine at its enumerator's index plus one");

/// One mode.
struct ExecutionModeRow
{
    isoline_execution_mode_t cMode; ///< The C constant.
    runtime::ExecutionMode mode;    ///< The mode.
};

/// The modes, one row per runtime::ExecutionMode, in enumerator order.
inline constexpr auto ExecutionModeRows = std::to_array<ExecutionModeRow>({
    { ISOLINE_EXECUTION_MODE_PRODUCTION, runtime::ExecutionMode::Production },
    { ISOLINE_EXECUTION_MODE_DETERMINISTIC, runtime::ExecutionMode::Deterministic },
});
static_assert(rowsAtTheirIndex(ExecutionModeRows, &ExecutionModeRow::mode));

/// One named set of proposals.
struct FeatureSetRow
{
    isoline_feature_set_t cSet; ///< The C constant; equal to the row's index.
    FeatureSet set;             ///< The proposals.
};

/// The named sets.
inline constexpr auto FeatureSetRows = std::to_array<FeatureSetRow>({
    { ISOLINE_FEATURE_SET_WASM3, FeatureSet::wasm3() },
    { ISOLINE_FEATURE_SET_ALL, FeatureSet::all() },
});
static_assert(rowsAtTheirIndex(FeatureSetRows, &FeatureSetRow::cSet));

/// Whose CPU features the compiled engine uses, as the C API asks it.
enum class CpuFeatureSource : uint8_t
{
    Choice,   ///< The engine choice's own (api::CpuFeatureChoice).
    Explicit, ///< Exactly the features given, which the engine choice has no form of.
};

/// One CPU-feature choice.
struct CpuFeatureChoiceRow
{
    isoline_cpu_feature_choice_t cChoice; ///< The C constant; equal to the row's index.
    CpuFeatureSource source;              ///< Where the features come from.
    api::CpuFeatureChoice choice;         ///< The engine choice's, for CpuFeatureSource::Choice.
};

/// The CPU-feature choices.
inline constexpr auto CpuFeatureChoiceRows = std::to_array<CpuFeatureChoiceRow>({
    { ISOLINE_CPU_FEATURES_HOST_PROBE, CpuFeatureSource::Choice, api::CpuFeatureChoice::Native },
    { ISOLINE_CPU_FEATURES_BASELINE, CpuFeatureSource::Choice, api::CpuFeatureChoice::Baseline },
    { ISOLINE_CPU_FEATURES_EXPLICIT, CpuFeatureSource::Explicit, api::CpuFeatureChoice::Native },
});
static_assert(rowsAtTheirIndex(CpuFeatureChoiceRows, &CpuFeatureChoiceRow::cChoice));

// --- keyed proposals and CPU features ------------------------------------------

/// One proposal key.
struct CFeatureRow
{
    isoline_feature_t key; ///< The C key; the enumerator's number plus one.
    Feature feature;       ///< The proposal.
};

/// The proposal keys, one row per Feature, in enumerator order.
inline constexpr auto CFeatureRows = std::to_array<CFeatureRow>({
    { ISOLINE_FEATURE_SIGN_EXTENSION, Feature::SignExtension },
    { ISOLINE_FEATURE_NONTRAPPING_FLOAT_TO_INT, Feature::NonTrappingFloatToInt },
    { ISOLINE_FEATURE_MULTI_VALUE, Feature::MultiValue },
    { ISOLINE_FEATURE_REFERENCE_TYPES, Feature::ReferenceTypes },
    { ISOLINE_FEATURE_BULK_MEMORY, Feature::BulkMemory },
    { ISOLINE_FEATURE_SIMD, Feature::Simd },
    { ISOLINE_FEATURE_RELAXED_SIMD, Feature::RelaxedSimd },
    { ISOLINE_FEATURE_TAIL_CALL, Feature::TailCall },
    { ISOLINE_FEATURE_EXTENDED_CONST, Feature::ExtendedConst },
    { ISOLINE_FEATURE_FUNCTION_REFERENCES, Feature::TypedFunctionReferences },
    { ISOLINE_FEATURE_MULTI_MEMORY, Feature::MultiMemory },
    { ISOLINE_FEATURE_EXCEPTION_HANDLING, Feature::ExceptionHandling },
    { ISOLINE_FEATURE_MEMORY64, Feature::Memory64 },
    { ISOLINE_FEATURE_BRANCH_HINTING, Feature::BranchHinting },
    { ISOLINE_FEATURE_ANNOTATIONS, Feature::Annotations },
    { ISOLINE_FEATURE_WIDE_ARITHMETIC, Feature::WideArithmetic },
    { ISOLINE_FEATURE_COMPACT_IMPORTS, Feature::CompactImports },
    { ISOLINE_FEATURE_CUSTOM_PAGE_SIZES, Feature::CustomPageSizes },
    { ISOLINE_FEATURE_THREADS, Feature::Threads },
    { ISOLINE_FEATURE_GARBAGE_COLLECTION, Feature::GarbageCollection },
});
static_assert(meta::rowsAtEnumeratorIndex<LastFeature>(CFeatureRows, &CFeatureRow::feature),
              "CFeatureRows: one row per Feature, at its enumerator's index");
static_assert(std::ranges::all_of(CFeatureRows,
                                  [](CFeatureRow const& row) {
                                      return row.key == static_cast<isoline_feature_t>(row.feature) + 1;
                                  }),
              "a proposal's key is its enumerator's number plus one");

/// One CPU-feature key.
struct CCpuFeatureRow
{
    isoline_cpu_feature_t key;             ///< The C key; the enumerator's number plus one.
    compiler::machine::CpuFeature feature; ///< The feature.
};

/// The CPU-feature keys, of every architecture, one row per CpuFeature, in enumerator order.
inline constexpr auto CCpuFeatureRows = std::to_array<CCpuFeatureRow>({
    { ISOLINE_CPU_FEATURE_SSE41, compiler::machine::CpuFeature::Sse41 },
    { ISOLINE_CPU_FEATURE_SSE42, compiler::machine::CpuFeature::Sse42 },
    { ISOLINE_CPU_FEATURE_POPCNT, compiler::machine::CpuFeature::Popcnt },
    { ISOLINE_CPU_FEATURE_LZCNT, compiler::machine::CpuFeature::Lzcnt },
    { ISOLINE_CPU_FEATURE_BMI1, compiler::machine::CpuFeature::Bmi1 },
    { ISOLINE_CPU_FEATURE_BMI2, compiler::machine::CpuFeature::Bmi2 },
    { ISOLINE_CPU_FEATURE_AVX, compiler::machine::CpuFeature::Avx },
    { ISOLINE_CPU_FEATURE_AVX2, compiler::machine::CpuFeature::Avx2 },
    { ISOLINE_CPU_FEATURE_CSSC, compiler::machine::CpuFeature::Cssc },
    { ISOLINE_CPU_FEATURE_LSE, compiler::machine::CpuFeature::Lse },
    { ISOLINE_CPU_FEATURE_AVX512F, compiler::machine::CpuFeature::Avx512F },
    { ISOLINE_CPU_FEATURE_AVX512BW, compiler::machine::CpuFeature::Avx512Bw },
    { ISOLINE_CPU_FEATURE_AVX512VL, compiler::machine::CpuFeature::Avx512Vl },
    { ISOLINE_CPU_FEATURE_AVXVNNI, compiler::machine::CpuFeature::AvxVnni },
    { ISOLINE_CPU_FEATURE_SSSE3, compiler::machine::CpuFeature::Ssse3 },
    { ISOLINE_CPU_FEATURE_FMA, compiler::machine::CpuFeature::Fma },
    { ISOLINE_CPU_FEATURE_AVX512DQ, compiler::machine::CpuFeature::Avx512Dq },
    { ISOLINE_CPU_FEATURE_AVX512VBMI, compiler::machine::CpuFeature::Avx512Vbmi },
    { ISOLINE_CPU_FEATURE_AVX512BITALG, compiler::machine::CpuFeature::Avx512Bitalg },
    { ISOLINE_CPU_FEATURE_AVX512VNNI, compiler::machine::CpuFeature::Avx512Vnni },
    { ISOLINE_CPU_FEATURE_GFNI, compiler::machine::CpuFeature::Gfni },
});
static_assert(meta::rowsAtEnumeratorIndex<compiler::machine::LastCpuFeature>(CCpuFeatureRows,
                                                                             &CCpuFeatureRow::feature),
              "CCpuFeatureRows: one row per CpuFeature, at its enumerator's index");
static_assert(std::ranges::all_of(CCpuFeatureRows,
                                  [](CCpuFeatureRow const& row) {
                                      return row.key == static_cast<isoline_cpu_feature_t>(row.feature) + 1;
                                  }),
              "a CPU feature's key is its enumerator's number plus one");

// --- keyed limits --------------------------------------------------------------

/// The limits of a store as the C API keys them: the store's own (runtime::StoreLimits), and the C layer's.
struct LimitValues
{
    runtime::StoreLimits store {};          ///< The store's.
    uint64_t maxForeignObjects = 1'000'000; ///< The foreign objects (wasm_foreign_new) of the store.
};

/// One limit key.
struct CLimitRow
{
    isoline_limit_t key;                 ///< The C key.
    std::optional<runtime::Limit> limit; ///< The store's limit; none for the C layer's own.
    std::string_view name;               ///< isoline_limit_name()'s, NUL-terminated.
    uint64_t maximum;                    ///< The largest value it takes.
    void (*set)(LimitValues& values, uint64_t value) noexcept; ///< Writes it; the value at most maximum.
    uint64_t (*get)(LimitValues const& values) noexcept;       ///< Reads it.
};

/// A row's setter, getter and maximum for the StoreLimits member @p Field, whose width bounds its values.
template <auto Field>
struct StoreLimitField
{
    using Value = std::remove_cvref_t<decltype(std::declval<runtime::StoreLimits&>().*Field)>;
    static constexpr auto Maximum = uint64_t { std::numeric_limits<Value>::max() };
    static constexpr void set(LimitValues& values, uint64_t value) noexcept
    {
        values.store.*Field = static_cast<Value>(value);
    }
    static constexpr uint64_t get(LimitValues const& values) noexcept { return values.store.*Field; }
};

/// The row of the store limit @p Limit, set through the StoreLimits member @p Field, its name the LimitTable
/// row's (a string literal, so NUL-terminated), and its maximum @p Maximum, the member's width by default.
template <runtime::Limit Limit, auto Field, uint64_t Maximum = StoreLimitField<Field>::Maximum>
[[nodiscard]] consteval auto storeLimitRow(isoline_limit_t key) -> CLimitRow
{
    return CLimitRow { .key = key,
                       .limit = Limit,
                       .name = runtime::LimitTable[static_cast<std::size_t>(Limit)].name,
                       .maximum = Maximum,
                       .set = &StoreLimitField<Field>::set,
                       .get = &StoreLimitField<Field>::get };
}

/// The limit keys, in key order from 1: one row per runtime::Limit, in its order, and the C layer's own among
/// them, as a key once published keeps its number.
inline constexpr auto CLimitRows = std::to_array<CLimitRow>({
    storeLimitRow<runtime::Limit::CallDepth, &runtime::StoreLimits::maxCallDepth>(ISOLINE_LIMIT_CALL_DEPTH),
    storeLimitRow<runtime::Limit::StackValues, &runtime::StoreLimits::maxStackValues>(
        ISOLINE_LIMIT_STACK_VALUES),
    storeLimitRow<runtime::Limit::NestedInvocations, &runtime::StoreLimits::maxNestedInvocations>(
        ISOLINE_LIMIT_NESTED_INVOCATIONS),
    storeLimitRow<runtime::Limit::MemoryBytes, &runtime::StoreLimits::maxMemoryBytes>(
        ISOLINE_LIMIT_MEMORY_BYTES),
    storeLimitRow<runtime::Limit::TableElements, &runtime::StoreLimits::maxTableElements>(
        ISOLINE_LIMIT_TABLE_ELEMENTS),
    storeLimitRow<runtime::Limit::Memories, &runtime::StoreLimits::maxMemories>(ISOLINE_LIMIT_MEMORIES),
    storeLimitRow<runtime::Limit::Tables, &runtime::StoreLimits::maxTables>(ISOLINE_LIMIT_TABLES),
    storeLimitRow<runtime::Limit::Instances, &runtime::StoreLimits::maxInstances>(ISOLINE_LIMIT_INSTANCES),
    storeLimitRow<runtime::Limit::Exceptions, &runtime::StoreLimits::maxExceptions>(ISOLINE_LIMIT_EXCEPTIONS),
    storeLimitRow<runtime::Limit::ExceptionValues, &runtime::StoreLimits::maxExceptionValues>(
        ISOLINE_LIMIT_EXCEPTION_VALUES),
    storeLimitRow<runtime::Limit::Types, &runtime::StoreLimits::maxTypes>(ISOLINE_LIMIT_TYPES),
    storeLimitRow<runtime::Limit::Tags, &runtime::StoreLimits::maxTags>(ISOLINE_LIMIT_TAGS),
    storeLimitRow<runtime::Limit::Steps, &runtime::StoreLimits::maxSteps>(ISOLINE_LIMIT_STEPS),
    storeLimitRow<runtime::Limit::Functions, &runtime::StoreLimits::maxFunctionInstances>(
        ISOLINE_LIMIT_FUNCTIONS),
    storeLimitRow<runtime::Limit::GcHeapBytes, &runtime::StoreLimits::maxGcHeapBytes>(
        ISOLINE_LIMIT_GC_HEAP_BYTES),
    // A store refuses more host roots than a handle's slot index holds.
    storeLimitRow<runtime::Limit::HostRoots, &runtime::StoreLimits::maxHostRoots, runtime::MaxHostRoots>(
        ISOLINE_LIMIT_HOST_ROOTS),
    CLimitRow { .key = ISOLINE_LIMIT_FOREIGN_OBJECTS,
                .limit = std::nullopt,
                .name = "foreign objects",
                .maximum = std::numeric_limits<uint64_t>::max(),
                .set = [](LimitValues& values, uint64_t value) noexcept { values.maxForeignObjects = value; },
                .get = [](LimitValues const& values) noexcept { return values.maxForeignObjects; } },
    storeLimitRow<runtime::Limit::InstanceBytes, &runtime::StoreLimits::maxInstanceBytes>(
        ISOLINE_LIMIT_INSTANCE_BYTES),
});

/// Whether the rows are keyed 1, 2, … in order, the store's limits one per runtime::Limit in its order, each
/// row's setter writing the member LimitTable reads for its limit.
[[nodiscard]] consteval auto limitRowsAreComplete() -> bool
{
    auto storeRows = std::size_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, CLimitRows.size()))
    {
        auto const& row = CLimitRows[index];
        if (row.key != index + 1)
            return false;
        if (!row.limit)
            continue;
        if (static_cast<std::size_t>(*row.limit) != storeRows)
            return false;
        ++storeRows;
        // The setter writes what LimitTable reads: a value no default has, read back through the table.
        auto values = LimitValues {};
        row.set(values, 7);
        if (runtime::limitValue(values.store, *row.limit) != 7 || row.get(values) != 7)
            return false;
    }
    return storeRows == meta::EnumeratorCount<runtime::LastLimit>;
}
static_assert(limitRowsAreComplete(), "CLimitRows: one row per runtime::Limit, in order, and the C layer's");

/// The row of the limit key @p key, or null for a key the C API does not know.
[[nodiscard]] constexpr auto limitRow(isoline_limit_t key) noexcept -> CLimitRow const*
{
    return key >= 1 && key <= CLimitRows.size() ? &CLimitRows[key - 1] : nullptr;
}

/// The row of the store limit @p limit: never a miss (limitRowsAreComplete()).
[[nodiscard]] constexpr auto limitRow(runtime::Limit limit) noexcept -> CLimitRow const&
{
    return *std::ranges::find(CLimitRows, std::optional { limit }, &CLimitRow::limit);
}

/// The row of the proposal key @p key, or null for a key the C API does not know.
[[nodiscard]] constexpr auto featureRow(isoline_feature_t key) noexcept -> CFeatureRow const*
{
    return key >= 1 && key <= CFeatureRows.size() ? &CFeatureRows[key - 1] : nullptr;
}

/// The row of the CPU-feature key @p key, or null for a key the C API does not know.
[[nodiscard]] constexpr auto cpuFeatureRow(isoline_cpu_feature_t key) noexcept -> CCpuFeatureRow const*
{
    return key >= 1 && key <= CCpuFeatureRows.size() ? &CCpuFeatureRows[key - 1] : nullptr;
}

} // namespace isoline::c::detail
