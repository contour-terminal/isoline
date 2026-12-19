// SPDX-License-Identifier: Apache-2.0
#pragma once

// What translation decides about the threads proposal's instructions (D3, D4, D10), apart from the emitting
// itself (Translator.cpp): which IR operation an atomic access becomes on a shared and on an unshared memory,
// which inline check each of runtime::AtomicTrapOrderTable's checks is, which polls are emitted under
// CompileConfig::observerPolls, and after which of them the shared memories' bounds are loaded again. Tables
// and predicates, standard library and the IR only, so that each decision is tested on its own.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/Interrupt.hpp>

namespace isoline::compiler::translation
{

/// How an atomic check of runtime::AtomicTrapOrderTable is made in compiled code.
enum class InlineCheck : uint8_t
{
    Operation, ///< Inline, by its row's IR operation, which traps.
    Stub,      ///< By the runtime stub the instruction calls: a wait's sharing check, which only it makes.
};

/// One check of an atomic instruction's effective address, as compiled code makes it.
struct AtomicCheckLoweringRow
{
    runtime::AtomicCheck check;      ///< The check; equal to the row's index.
    InlineCheck inlineCheck;         ///< Where it is made.
    intermediate::Operation emitted; ///< The IR operation that makes it inline; Removed for a stub's.
};

/// Every check, in runtime::AtomicCheck order: alignment is checkAlignment, bounds the memory's checkMemory
/// (whose address the access then takes; in guard mode the guard of the access's bounds strategy, which
/// may leave the check to the access's fault), sharing the wait stub's.
inline constexpr auto AtomicCheckLoweringTable = std::to_array<AtomicCheckLoweringRow>({
    { .check = runtime::AtomicCheck::Alignment,
      .inlineCheck = InlineCheck::Operation,
      .emitted = intermediate::Operation::CheckAlignment },
    { .check = runtime::AtomicCheck::Sharing,
      .inlineCheck = InlineCheck::Stub,
      .emitted = intermediate::Operation::Removed },
    { .check = runtime::AtomicCheck::Bounds,
      .inlineCheck = InlineCheck::Operation,
      .emitted = intermediate::Operation::CheckMemory },
});

static_assert(meta::firstMisplacedRow<runtime::LastAtomicCheck>(AtomicCheckLoweringTable,
                                                                &AtomicCheckLoweringRow::check)
                  == meta::NoMisplacedRow,
              "AtomicCheckLoweringTable must hold one row per AtomicCheck, at the index of its enumerator");

/// The inline checks of an atomic access, in runtime::AtomicTrapOrderTable's order: what translation emits
/// before the access, the first failing one its trap. An access makes no stub check, so every check is
/// inline.
/// @return The IR operations, first to last.
[[nodiscard]] constexpr auto accessChecks() noexcept
{
    constexpr auto Order =
        runtime::AtomicTrapOrderTable[static_cast<std::size_t>(runtime::AtomicAddressUse::Access)];
    auto checks = std::array<intermediate::Operation, Order.checks.size()> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { Order.count }))
        checks[index] = AtomicCheckLoweringTable[static_cast<std::size_t>(Order.checks[index])].emitted;
    return std::pair { checks, std::size_t { Order.count } };
}

static_assert(
    [] {
        auto const [checks, count] = accessChecks();
        constexpr auto Order =
            runtime::AtomicTrapOrderTable[static_cast<std::size_t>(runtime::AtomicAddressUse::Access)];
        for (auto const index: std::views::iota(std::size_t { 0 }, count))
        {
            auto const& row = AtomicCheckLoweringTable[static_cast<std::size_t>(Order.checks[index])];
            if (row.inlineCheck != InlineCheck::Operation
                || checks[index] == intermediate::Operation::Removed)
                return false;
        }
        return true;
    }(),
    "an atomic access makes every check of its AtomicTrapOrderTable row inline");

static_assert(
    [] {
        constexpr auto Order =
            runtime::AtomicTrapOrderTable[static_cast<std::size_t>(runtime::AtomicAddressUse::Access)]
                .order();
        auto const alignment = std::ranges::find(Order, runtime::AtomicCheck::Alignment);
        auto const bounds = std::ranges::find(Order, runtime::AtomicCheck::Bounds);
        return alignment != Order.end() && bounds != Order.end() && alignment < bounds;
    }(),
    "an atomic access checks its alignment before its bounds: guard mode leaves the bounds to the access's "
    "fault, which comes after the inline alignment check (D9); an order with bounds first needs a slow path "
    "that checks the bounds inline before the alignment");

static_assert(std::ranges::all_of(AtomicCheckLoweringTable,
                                  [](AtomicCheckLoweringRow const& row) {
                                      return (row.inlineCheck == InlineCheck::Stub)
                                             == (row.emitted == intermediate::Operation::Removed);
                                  }),
              "an AtomicCheckLoweringTable row names an IR operation exactly when the check is made inline");

/// The IR operation an atomic access becomes on a shared memory: a sequentially consistent one (D3).
/// @param operation What the access does to its bytes.
/// @return atomicLoad, atomicStore, atomicCompareExchange, or atomicReadModifyWrite for the others.
[[nodiscard]] constexpr intermediate::Operation sharedOperationOf(binary::AtomicOperation operation) noexcept
{
    switch (operation)
    {
        case binary::AtomicOperation::Load: return intermediate::Operation::AtomicLoad;
        case binary::AtomicOperation::Store: return intermediate::Operation::AtomicStore;
        case binary::AtomicOperation::CompareExchange: return intermediate::Operation::AtomicCompareExchange;
        case binary::AtomicOperation::Add:
        case binary::AtomicOperation::Sub:
        case binary::AtomicOperation::And:
        case binary::AtomicOperation::Or:
        case binary::AtomicOperation::Xor:
        case binary::AtomicOperation::Exchange: return intermediate::Operation::AtomicReadModifyWrite;
    }
    return intermediate::Operation::AtomicReadModifyWrite; // uncovered(atomic-operation-without-case)
}

/// The plain IR operation that computes what a read-modify-write @p operation writes, from what the bytes
/// held and its operand, on an unshared memory (binary::UnsharedLowering::Plain): an integer operation of
/// @p type, or none for an exchange, which writes its operand as it is. Only the read-modify-writes have one.
/// @param operation The read-modify-write.
/// @param type I32 or I64: the access's value type.
/// @return The operation; none for an exchange, a load, a store or a compare-exchange.
[[nodiscard]] std::optional<intermediate::Operation> plainOperationOf(binary::AtomicOperation operation,
                                                                      intermediate::Type type) noexcept;

/// Whether compiled code emits a poll at @p site: always for a PollEmission::Always site, and for an
/// ObserverOnly one only under ObserverPolls::Emitted (D10).
/// @param site The poll site.
/// @param polls The compile's setting.
[[nodiscard]] constexpr bool emitsPoll(runtime::PollSite site, ObserverPolls polls) noexcept
{
    return runtime::PollSiteTable[static_cast<std::size_t>(site)].emission == runtime::PollEmission::Always
           || polls == ObserverPolls::Emitted;
}

/// Whether a poll at @p site loads the shared memories' bounds again after it: under ObserverPolls::Emitted,
/// every schedule point does, since a deterministic scheduler may run another agent there, and that agent
/// may grow a shared memory (D4, D10). Without an observer no other agent runs at a poll as such.
/// @param site The poll site.
/// @param polls The compile's setting.
[[nodiscard]] constexpr bool reloadsSharedBounds(runtime::PollSite site, ObserverPolls polls) noexcept
{
    return polls == ObserverPolls::Emitted
           && runtime::PollSiteTable[static_cast<std::size_t>(site)].schedulePoint
                  == runtime::SchedulePoint::Yes;
}

/// Whether translation polls before calling an atomic stub, or the stub polls itself.
enum class StubPoll : uint8_t
{
    InStub, ///< The stub polls (a wait's PollSite::AtomicWait, after its checks).
    Inline, ///< Translation emits the PollSite::Atomic poll before the call, as before any atomic.
};

/// Whether an atomic stub's call may suspend the calling fiber (WaitPolicy::Suspend), so that another fiber
/// of the store runs guest code, and sweeps the exceptions, meanwhile.
enum class StubSuspension : uint8_t
{
    Never, ///< It returns without running other guest code: no site.
    /// It may suspend (a wait): where the function's calls are sites, its call is one too, a safepoint whose
    /// roots a sweep reads meanwhile, its exit frame recorded (compiler::recordsExitFrame()).
    MaySuspend,
};

/// A threads instruction compiled code makes by a call (D7): its stub takes (memory, address, offset,
/// operands...), each I32 zero-extended, and returns an I64 wrapped to the instruction's I32 result.
struct AtomicStubRow
{
    binary::Opcode opcode;     ///< The instruction.
    RuntimeStub stub;          ///< The stub it calls.
    uint32_t operands;         ///< Its WebAssembly operands, the address first.
    StubPoll poll;             ///< Who polls.
    StubSuspension suspension; ///< Whether its call may suspend the fiber.
};

/// Every threads instruction translation makes by a stub call.
inline constexpr auto AtomicStubTable = std::to_array<AtomicStubRow>({
    { .opcode = binary::Opcode::MemoryAtomicWait32,
      .stub = RuntimeStub::AtomicWait32,
      .operands = 3,
      .poll = StubPoll::InStub,
      .suspension = StubSuspension::MaySuspend },
    { .opcode = binary::Opcode::MemoryAtomicWait64,
      .stub = RuntimeStub::AtomicWait64,
      .operands = 3,
      .poll = StubPoll::InStub,
      .suspension = StubSuspension::MaySuspend },
    { .opcode = binary::Opcode::MemoryAtomicNotify,
      .stub = RuntimeStub::AtomicNotify,
      .operands = 2,
      .poll = StubPoll::Inline,
      .suspension = StubSuspension::Never },
});

/// The arguments an atomic stub takes besides the WebAssembly operands: the memory and the offset.
inline constexpr auto AtomicStubImmediates = uint32_t { 2 };

/// The most arguments an atomic stub call passes.
inline constexpr auto MaxAtomicStubArguments =
    std::ranges::max(AtomicStubTable, {}, &AtomicStubRow::operands).operands + AtomicStubImmediates;

static_assert(std::ranges::all_of(AtomicStubTable,
                                  [](AtomicStubRow const& row) {
                                      return (row.suspension == StubSuspension::MaySuspend)
                                             == recordsExitFrame(std::to_underlying(row.stub));
                                  }),
              "an atomic stub may suspend exactly where its call records the exit frame");

/// The stub row of @p opcode.
/// @param opcode Any instruction.
/// @return Its row in AtomicStubTable, or nullptr when it is not made by a stub call.
[[nodiscard]] constexpr AtomicStubRow const* atomicStubOf(binary::Opcode opcode) noexcept
{
    auto const row = std::ranges::find(AtomicStubTable, opcode, &AtomicStubRow::opcode);
    return row == AtomicStubTable.end() ? nullptr : &*row;
}

} // namespace isoline::compiler::translation
