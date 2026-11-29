// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <isoline/component/binary/Component.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>

namespace isoline::component::concurrency
{

// Where a guest may block, and so which runtime a store needs (D1): a guest that suspends inside core
// code needs its native stack kept, so a fiber; a callback-ABI guest returns to the event loop instead,
// and runs on its caller's stack. Each built-in's row says which it is, and a component's definitions
// together with the host functions its imports resolve to give the store's ConcurrencyProfile.

/// Whether a canonical built-in may suspend the guest that calls it.
enum class MayBlock : uint8_t
{
    Never,              ///< It returns without waiting.
    Always,             ///< It waits, or lets other tasks run, before it returns.
    WithoutAsyncOption, ///< It waits unless called `async` (an `async` option or immediate).
};

/// One row of BlockingTable: a built-in and whether it may block.
struct BlockingRow
{
    binary::CanonBuiltin builtin; ///< The built-in; equal to its enumerator, past Lift and Lower.
    MayBlock mayBlock;            ///< Whether it may suspend its caller.
};

/// The first built-in BlockingTable holds: `lift` and `lower` are how functions cross, classified by
/// their options and types instead.
inline constexpr auto FirstBlockingBuiltin = binary::CanonBuiltin::ResourceNew;

/// Every canonical built-in past `lift` and `lower`, in enumerator order, with where it may block
/// (definitions.py: each `wait_until`, `suspend` and `yield_` its canon_ function reaches). The ➡️ and 🧵
/// rows are classified though validation refuses them, so that enabling a gate is a row elsewhere.
inline constexpr auto BlockingTable = std::to_array<BlockingRow>({
    { .builtin = binary::CanonBuiltin::ResourceNew, .mayBlock = MayBlock::Never },
    // A destructor runs as a synchronous lift of a synchronous type: whatever it blocks on is its own
    // component's definitions'.
    { .builtin = binary::CanonBuiltin::ResourceDrop, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ResourceRep, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::BackpressureInc, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::BackpressureDec, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::TaskReturn, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::TaskCancel, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ContextGet, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ContextSet, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::SubtaskCancel, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::SubtaskDrop, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::StreamNew, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::StreamRead, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::StreamWrite, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::StreamCancelRead, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::StreamCancelWrite, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::StreamDropReadable, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::StreamDropWritable, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::StreamForward, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::FutureNew, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::FutureRead, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::FutureWrite, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::FutureCancelRead, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::FutureCancelWrite, .mayBlock = MayBlock::WithoutAsyncOption },
    { .builtin = binary::CanonBuiltin::FutureDropReadable, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::FutureDropWritable, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::FutureForward, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ErrorContextNew, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ErrorContextDebugMessage, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ErrorContextDrop, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::WaitableSetNew, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::WaitableSetWait, .mayBlock = MayBlock::Always },
    { .builtin = binary::CanonBuiltin::WaitableSetPoll, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::WaitableSetDrop, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::WaitableJoin, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ThreadIndex, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ThreadNewIndirect, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ThreadResumeLater, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ThreadSuspend, .mayBlock = MayBlock::Always },
    { .builtin = binary::CanonBuiltin::ThreadYield, .mayBlock = MayBlock::Always },
    { .builtin = binary::CanonBuiltin::ThreadSuspendThenResume, .mayBlock = MayBlock::Always },
    { .builtin = binary::CanonBuiltin::ThreadYieldThenResume, .mayBlock = MayBlock::Always },
    { .builtin = binary::CanonBuiltin::ThreadSuspendThenPromote, .mayBlock = MayBlock::Always },
    { .builtin = binary::CanonBuiltin::ThreadYieldThenPromote, .mayBlock = MayBlock::Always },
    { .builtin = binary::CanonBuiltin::ThreadSpawnRef, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ThreadSpawnIndirect, .mayBlock = MayBlock::Never },
    { .builtin = binary::CanonBuiltin::ThreadAvailableParallelism, .mayBlock = MayBlock::Never },
});

static_assert(
    [] {
        auto expected = static_cast<std::size_t>(FirstBlockingBuiltin);
        for (auto const& row: BlockingTable)
        {
            if (static_cast<std::size_t>(row.builtin) != expected)
                return false;
            ++expected;
        }
        return expected == static_cast<std::size_t>(binary::LastCanonBuiltin) + 1;
    }(),
    "BlockingTable must hold one row per built-in past lift and lower, in enumerator order");

/// The row of @p builtin.
/// @param builtin A built-in past `lift` and `lower` (checked).
/// @return Its BlockingTable row.
[[nodiscard]] BlockingRow const& blockingRow(binary::CanonBuiltin builtin) noexcept;

/// What a store runs its guests on, ordered: a store runs at the maximum its components need.
enum class ConcurrencyProfile : uint8_t
{
    Synchronous, ///< No 🔀 and no asynchronous host import: P11's runtime, no fiber ever.
    Stackless,   ///< 🔀 that never suspends core code: callbacks and async lowers on the caller's stack.
    Stackful,    ///< A guest may suspend inside core code: task entries run on pooled fibers.
};

/// How a built-in is called: with `async` (an `async` option or a set `async` immediate), or without.
enum class BuiltinCall : uint8_t
{
    Synchronous,  ///< Without `async`: a built-in that may block waits for its operation.
    Asynchronous, ///< With it: the operation returns Blocked and completes as an event.
};

/// What a canonical built-in past `lift` and `lower` needs of the store: nothing for one without a gate
/// (P11's resource built-ins), else its BlockingTable row's profile, a WithoutAsyncOption row's by @p call.
/// @param builtin A built-in; `lift` and `lower`, which have no gate, need nothing of their own.
/// @param call How it is called.
/// @return The profile.
[[nodiscard]] constexpr ConcurrencyProfile builtinProfile(binary::CanonBuiltin builtin,
                                                          BuiltinCall call) noexcept
{
    auto const row = std::ranges::find(binary::CanonBuiltinTable, builtin, &binary::CanonBuiltinRow::builtin);
    if (!row->gate)
        return ConcurrencyProfile::Synchronous;
    // A gated built-in is past lift and lower, so it has its BlockingTable row.
    auto const& blocking =
        BlockingTable[static_cast<std::size_t>(builtin) - static_cast<std::size_t>(FirstBlockingBuiltin)];
    switch (blocking.mayBlock)
    {
        case MayBlock::Never: return ConcurrencyProfile::Stackless;
        case MayBlock::Always: return ConcurrencyProfile::Stackful;
        case MayBlock::WithoutAsyncOption:
            return call == BuiltinCall::Asynchronous ? ConcurrencyProfile::Stackless
                                                     : ConcurrencyProfile::Stackful;
    }
    return ConcurrencyProfile::Stackful; // uncovered(exhaustive-switch)
}

static_assert(
    [] {
        for (auto const& row: binary::CanonBuiltinTable)
            if (row.gate
                && builtinProfile(row.builtin, BuiltinCall::Asynchronous) == ConcurrencyProfile::Synchronous)
                return false;
        return true;
    }(),
    "every gated built-in needs the concurrency runtime, called `async` or not");

/// What the host function an import resolves to does: returns at once, or may complete later.
enum class ImportConcurrency : uint8_t
{
    Synchronous,  ///< It returns before the guest's call does.
    Asynchronous, ///< It may suspend: a synchronous lower of it waits inside core code.
};

/// How a component lowers the functions of one import, ordered by what it needs: the maximum of every
/// lowering of them.
enum class ImportLowering : uint8_t
{
    NotLowered,   ///< None of its functions is lowered.
    Asynchronous, ///< Every lowering of them is `async`.
    Synchronous,  ///< One is lowered without `async`: it waits for the host function to complete.
};

/// What a component's definitions need, before its imports are resolved: computed once per validated
/// component, combined with each instantiation's resolved imports by profileOf().
struct ConcurrencyDemand
{
    /// What the definitions need on their own: each lift, lower and built-in by its type and options.
    ConcurrencyProfile definitions = ConcurrencyProfile::Synchronous;
    /// Per import of the root, in definition order (the root plan's imports): how its functions are
    /// lowered, the functions of an imported instance included.
    std::vector<ImportLowering> imports {};
    /// How the functions not traced to one root import are lowered: a nested component's imports, and
    /// the exports of an instance that is instantiated or synthesized, which may pass any import on.
    ImportLowering untraced = ImportLowering::NotLowered;

    /// Two demands are equal when every member is.
    bool operator==(ConcurrencyDemand const&) const = default;
};

/// What @p validated's definitions need: one walk over every component scope's definitions.
/// @param validated The component.
/// @return Its demand.
/// @throws std::bad_alloc When it cannot be stored.
[[nodiscard]] ConcurrencyDemand demandOf(validate::ValidatedComponent const& validated);

/// The profile a component needs with its imports resolved: Stackful if a built-in that always blocks is
/// defined, one that blocks without `async` is defined without it, an async-typed function is lowered
/// synchronously, a function is lifted `async` without a callback, or an asynchronous host function is
/// lowered synchronously; else Stackless if 🔀 is used or an import is asynchronous; else Synchronous.
///
/// It over-approximates, never under: a function the walk cannot trace to one root import (a nested
/// component's import, an export of an instantiated or synthesized instance) is taken to be any of them, so a
/// synchronous lowering of one is Stackful as soon as any root import is asynchronous, though the argument
/// that reaches it may be a synchronous one. A component supplied for an import is not seen here:
/// instantiation refuses one whose own profile is above Synchronous
/// (InstantiationFailureKind::RequiresConcurrency).
/// @param demand What its definitions need.
/// @param resolvedImports Per import of the root, in definition order: what its host function does
///                        (checked: one per import).
/// @return The profile.
[[nodiscard]] ConcurrencyProfile profileOf(ConcurrencyDemand const& demand,
                                           std::span<ImportConcurrency const> resolvedImports) noexcept;

/// The profile a component needs with its imports resolved: profileOf(demandOf(validated), …).
/// @param validated The component.
/// @param resolvedImports Per import of the root, in definition order: what its host function does
///                        (checked: one per import).
/// @return The profile.
/// @throws std::bad_alloc When the demand cannot be stored.
[[nodiscard]] ConcurrencyProfile profileOf(validate::ValidatedComponent const& validated,
                                           std::span<ImportConcurrency const> resolvedImports);

} // namespace isoline::component::concurrency
