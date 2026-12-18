// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include <isoline/compiler/SpeculationBarrier.hpp>

namespace isoline::compiler
{

/// How a call or tail call through a dispatch row enters the row's context (arm64's x27, x86-64's r14), an
/// embedder's choice (ruling docs/design/rulings/p5b/2026-12-17-same-instance-context-kept-by-default.md).
/// Under the strict speculation policy (SpeculationBarrier::AfterClamp) the load is unconditional whatever
/// this says (RowContextEntryTable).
enum class RowContextEntry : uint8_t
{
    /// Loaded unconditionally: one instruction, Wasmtime's shape, and no speculation window across instances.
    /// What a host that runs untrusted code asks for, by itself or through the strict policy.
    AlwaysLoaded,
    /// Moved into the register only where it differs (arm64: `ldr x17; cmp x17, x27; b.eq; mov x27, x17`;
    /// x86-64: `cmp r14, [row]; je; mov r14, [row]`): a same-instance call leaves the register as it was, so
    /// nothing the callee derives from it waits on the row's load. A mispredicted branch runs a
    /// cross-instance callee speculatively with its caller's context, within the caller's own memories and
    /// tables. The default.
    SameInstanceKept,
};

/// The last RowContextEntry enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRowContextEntry = RowContextEntry::SameInstanceKept;

/// One speculation policy's rule for a dispatch row's context entry: the entry it forces whatever the compile
/// asks, or none to take the compile's.
struct RowContextEntryRow
{
    SpeculationBarrier barrier;               ///< The policy (CompileConfig::speculationBarrier).
    std::optional<RowContextEntry> forced {}; ///< The entry it forces; none: the compile's choice.
};

/// Every speculation policy's rule, in SpeculationBarrier order, for every backend: the default (None) takes
/// the compile's CompileConfig::rowContextEntry; the strict policy (AfterClamp) keeps no speculation window
/// open across instances, and so loads unconditionally whatever the compile asks.
inline constexpr auto RowContextEntryTable = std::to_array<RowContextEntryRow>({
    { .barrier = SpeculationBarrier::None, .forced = std::nullopt },
    { .barrier = SpeculationBarrier::AfterClamp, .forced = RowContextEntry::AlwaysLoaded },
});

static_assert(RowContextEntryTable.size() == std::size_t { std::to_underlying(LastSpeculationBarrier) } + 1
                  && std::ranges::all_of(RowContextEntryTable,
                                         [](RowContextEntryRow const& row) {
                                             return &row - RowContextEntryTable.data()
                                                    == std::to_underlying(row.barrier);
                                         }),
              "RowContextEntryTable must have one row per SpeculationBarrier, in its order");

/// How a call through a dispatch row enters its context under @p barrier when the compile asks for
/// @p requested: the policy's forced entry, else the one asked for.
[[nodiscard]] constexpr RowContextEntry rowContextEntryOf(SpeculationBarrier barrier,
                                                          RowContextEntry requested) noexcept
{
    return RowContextEntryTable[std::to_underlying(barrier)].forced.value_or(requested);
}

} // namespace isoline::compiler
