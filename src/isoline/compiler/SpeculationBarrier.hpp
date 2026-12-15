// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler
{

/// Whether a Spectre clamp (SpectreGuard::Enabled) is followed by a speculation barrier, so that no later
/// instruction consumes a value speculated ahead of the select (ruling
/// docs/design/rulings/p5b/2026-12-12-arm64-clamp-without-csdb.md). A barrier without a clamp guards
/// nothing: under SpectreGuard::Disabled the value is ignored.
///
/// arm64 alone reads it: its clamp's `csel` is followed by `csdb` under AfterClamp, and a call through a
/// dispatch row loads x27 from the row unconditionally under it instead of keeping a same-instance caller's
/// (arm64::RowContextEntryTable; ruling
/// docs/design/rulings/p5b/2026-12-13-same-instance-calls-keep-the-context.md). x86-64 ignores it: its clamp
/// is a `cmov`, which x86-64 does not predict, and it never emitted a barrier after one.
enum class SpeculationBarrier : uint8_t
{
    /// The select alone, as Cranelift emits it (its `use_csdb` is off by default): the default. Apple's
    /// cores make a `csdb` a barrier costing tens of cycles, which a checked access in a loop pays each time.
    None,
    /// The select and then the architecture's barrier (arm64's `csdb`), for an embedder that wants Arm's
    /// strict sequence on cores that speculate a select's flags; and no speculation window across instances
    /// at a call through a dispatch row.
    AfterClamp,
};

/// The last SpeculationBarrier enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSpeculationBarrier = SpeculationBarrier::AfterClamp;

} // namespace isoline::compiler
