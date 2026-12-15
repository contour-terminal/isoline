// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace isoline::compiler
{

/// How a call or tail call through a dispatch row enters the row's context (arm64's x27), an embedder's
/// choice (ruling docs/design/rulings/p5b/2026-12-15-row-context-always-loaded.md). arm64 alone reads it,
/// through its RowContextEntryTable, under whose strict speculation policy (SpeculationBarrier::AfterClamp)
/// the load is unconditional whatever this says; x86-64 ignores it.
enum class RowContextEntry : uint8_t
{
    /// Loaded into x27 unconditionally (`ldr x27, [x9, #8]`): one instruction, Wasmtime's shape, and no
    /// speculation window across instances. The default.
    AlwaysLoaded,
    /// Loaded into x17 and moved into x27 only where it differs (`ldr x17; cmp x17, x27; b.eq; mov x27, x17`;
    /// ruling docs/design/rulings/p5b/2026-12-13-same-instance-calls-keep-the-context.md): a same-instance
    /// call leaves x27 as it was, so nothing the callee derives from it waits on the row's load. A
    /// mispredicted b.eq runs a cross-instance callee speculatively with its caller's context, within the
    /// caller's own memories and tables. The opt-in.
    SameInstanceKept,
};

/// The last RowContextEntry enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRowContextEntry = RowContextEntry::SameInstanceKept;

} // namespace isoline::compiler
