// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's pseudo-instruction constraint rows as PseudoTable held them before #541's E18 derived them from the
// contracts (PseudoContracts.def): a verbatim copy, for
// Arm64Contracts.constraintsDerivedFromContractsEqualTheOld only, which holds the derived constraints to them
// for every pseudo. Never edited.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Registers.hpp>

namespace isoline::compiler::arm64::testing
{

namespace oldRows
{
    /// A row at a position that is not read: an Immediate's or a label's.
    inline constexpr auto NotRead = machine::OperandConstraint {};

    /// An operand of @p role in @p registerClass.
    constexpr machine::OperandConstraint ofClass(machine::OperandRole role,
                                                 machine::RegisterClass registerClass) noexcept
    {
        return machine::OperandConstraint { .role = role, .registerClass = registerClass };
    }

    /// A General operand of @p role.
    constexpr machine::OperandConstraint general(machine::OperandRole role) noexcept
    {
        return ofClass(role, machine::RegisterClass::General);
    }

    /// A memory operand, its registers read: an access a pseudo-instruction's expansion makes.
    inline constexpr auto MemoryRow =
        machine::OperandConstraint { .role = machine::OperandRole::Use,
                                     .registerClass = machine::RegisterClass::General,
                                     .memory = machine::AllowsMemory::Yes };

    /// An operand of @p role fixed to @p reg.
    constexpr machine::OperandConstraint fixedTo(machine::OperandRole role,
                                                 machine::PhysicalRegister reg) noexcept
    {
        return machine::OperandConstraint { .role = role,
                                            .registerClass = reg.registerClass,
                                            .fixed = reg.number };
    }

    /// The row of a call's clobber position: it takes a ClobberOperand.
    inline constexpr auto ClobberRow = machine::OperandConstraint { .role = machine::OperandRole::Clobber };

    /// The rows of a call laid out by @p layout: @p lead, a fixed Use per argument register of @p row
    /// (General, then Float when the layout has room for them), x8 when the layout has its position, the
    /// clobber row, then a fixed Def per result register of @p row (General, then Float when the layout has
    /// room for them).
    template <std::size_t Count, std::size_t Lead>
    constexpr std::array<machine::OperandConstraint, Count> callRows(
        CallLayout layout,
        std::array<machine::OperandConstraint, Lead> const& lead,
        machine::ConventionRow const& arguments) noexcept
    {
        auto rows = std::array<machine::OperandConstraint, Count> {};
        auto next = std::size_t { 0 };
        for (auto const& constraint: lead)
            rows[next++] = constraint;
        for (auto const reg: arguments.integerArguments)
            if (next < layout.pointer())
                rows[next++] = fixedTo(machine::OperandRole::Use, reg);
        for (auto const reg: arguments.floatArguments)
            if (next < layout.pointer())
                rows[next++] = fixedTo(machine::OperandRole::Use, reg);
        if (layout.resultPointer != 0)
            rows[next++] = fixedTo(machine::OperandRole::Use, *arguments.resultAreaPointer);
        rows[next++] = ClobberRow;
        for (auto const files: { arguments.integerResults, arguments.floatResults })
            for (auto const reg: files)
                if (next < layout.size())
                    rows[next++] = fixedTo(machine::OperandRole::Def, reg);
        return rows;
    }
} // namespace oldRows

/// The pseudo-instructions' operand rows, as they were.
namespace oldPseudoRows
{
    inline constexpr auto& Internal = ConventionRows[0];  ///< WasmInternal.
    inline constexpr auto& Host = ConventionRows[1];      ///< Aapcs64.
    inline constexpr auto& Safepoint = ConventionRows[2]; ///< A poll's.

    /// A Wasm call's layout after @p lead leading operands: every argument register, x8, the clobbers, every
    /// result register.
    constexpr CallLayout wasmCall(std::size_t lead) noexcept
    {
        return CallLayout { .lead = lead,
                            .arguments = Internal.integerArguments.size() + Internal.floatArguments.size(),
                            .resultPointer = 1,
                            .results = Internal.integerResults.size() + Internal.floatResults.size() };
    }

    inline constexpr auto DirectLayout = wasmCall(1);     ///< CallDirect's: the code index first.
    inline constexpr auto DispatchedLayout = wasmCall(1); ///< CallDispatched's: the row.

    /// A tail call's layout after @p lead leading operands: a Wasm call's without results, which are the
    /// caller's (its result area's pointer, x8, the caller's own, passed on).
    constexpr CallLayout wasmTailCall(std::size_t lead) noexcept
    {
        auto layout = wasmCall(lead);
        layout.results = 0;
        return layout;
    }

    /// TailCallDirect's: the code index, then the caller's frame cost whose release it leaves to the callee's
    /// tail entry (NoPendingRelease where the frame was released before it), then the callee's frame cost,
    /// then the step countdown it hands that tail entry (TailCountdown; an Immediate where it leaves no
    /// release).
    inline constexpr auto TailDirectLayout = wasmTailCall(4);
    /// TailCallDispatched's: the row, then the caller's frame cost whose release it leaves to the callee's
    /// Dispatched tail entry (NoPendingRelease where the frame was released before it), then the step
    /// countdown it hands that entry (TailCountdown; an Immediate where it leaves no release).
    inline constexpr auto TailDispatchedLayout = wasmTailCall(3);
    /// CallStub's: the stub, the host's General argument registers, its clobbers, its General results
    /// (StubResult in x0:x1).
    inline constexpr auto StubLayout = CallLayout { .lead = 1,
                                                    .arguments = Host.integerArguments.size(),
                                                    .resultPointer = 0,
                                                    .results = Host.integerResults.size() };
    /// Poll's: its countdown, the interrupt flag's address and its site, the Safepoint's clobbers.
    inline constexpr auto PollLayout = CallLayout { .lead = 3 };
    /// PollCountdown's: its countdown and its site, the Safepoint's clobbers.
    inline constexpr auto PollCountdownLayout = CallLayout { .lead = 2 };
    /// PollStored's: its site, the Safepoint's clobbers.
    inline constexpr auto PollStoredLayout = CallLayout { .lead = 1 };

    using machine::OperandRole;
    inline constexpr auto MoveConstant = std::to_array({ oldRows::general(OperandRole::Def) });
    inline constexpr auto AllocateStack = std::to_array({ oldRows::NotRead });
    inline constexpr auto Entry = std::to_array({ oldRows::NotRead, oldRows::NotRead, oldRows::NotRead });
    inline constexpr auto LoadIncomingGeneral =
        std::to_array({ oldRows::general(OperandRole::Def), oldRows::NotRead });
    inline constexpr auto LoadIncomingFloat = std::to_array(
        { oldRows::ofClass(OperandRole::Def, machine::RegisterClass::Float), oldRows::NotRead });
    inline constexpr auto LoadVectorConstant =
        std::to_array({ oldRows::ofClass(OperandRole::Def, machine::RegisterClass::Float),
                        oldRows::NotRead,
                        oldRows::NotRead });
    inline constexpr auto Poll = oldRows::callRows<PollLayout.size()>(
        PollLayout,
        std::array {
            oldRows::general(OperandRole::UseDef), oldRows::general(OperandRole::Use), oldRows::NotRead },
        Safepoint);
    inline constexpr auto PollCountdown = oldRows::callRows<PollCountdownLayout.size()>(
        PollCountdownLayout,
        std::array { oldRows::general(OperandRole::UseDef), oldRows::NotRead },
        Safepoint);
    inline constexpr auto PollStored = oldRows::callRows<PollStoredLayout.size()>(
        PollStoredLayout, std::array { oldRows::NotRead }, Safepoint);
    // A trap site's last row: the step countdown its trap path stores, when the selection named one
    // (Writer::trapsStore()); a site without it has the row's operands but that one.
    inline constexpr auto TrapIf =
        std::to_array({ oldRows::NotRead, oldRows::NotRead, oldRows::general(OperandRole::Use) });
    inline constexpr auto TrapIfSubject = std::to_array({ oldRows::NotRead,
                                                          oldRows::NotRead,
                                                          oldRows::general(OperandRole::Use),
                                                          oldRows::general(OperandRole::Use) });
    inline constexpr auto TrapIfPending = std::to_array({ oldRows::general(OperandRole::Use) });
    inline constexpr auto TrapIfZero = std::to_array({ oldRows::general(OperandRole::Use),
                                                       oldRows::NotRead,
                                                       oldRows::NotRead,
                                                       oldRows::general(OperandRole::Use) });
    inline constexpr auto TrapIfZeroSubject = std::to_array({ oldRows::general(OperandRole::Use),
                                                              oldRows::NotRead,
                                                              oldRows::general(OperandRole::Use),
                                                              oldRows::NotRead, // its subject's width (#576)
                                                              oldRows::general(OperandRole::Use) });
    inline constexpr auto Trap = std::to_array({ oldRows::NotRead, oldRows::general(OperandRole::Use) });
    /// The index, then the count, the guard and the labels, none of which is read.
    inline constexpr auto Switch = std::to_array({ oldRows::general(OperandRole::Use), oldRows::NotRead });
    inline constexpr auto Return = std::to_array({
        oldRows::fixedTo(OperandRole::Use, Internal.integerResults[0]),
        oldRows::fixedTo(OperandRole::Use, Internal.integerResults[1]),
        oldRows::fixedTo(OperandRole::Use, Internal.floatResults[0]),
        oldRows::fixedTo(OperandRole::Use, Internal.floatResults[1]),
    });
    inline constexpr auto CallDirect =
        oldRows::callRows<DirectLayout.size()>(DirectLayout, std::array { oldRows::NotRead }, Internal);
    inline constexpr auto CallDispatched = oldRows::callRows<DispatchedLayout.size()>(
        DispatchedLayout, std::array { oldRows::fixedTo(OperandRole::Use, DispatchRowRegister) }, Internal);
    inline constexpr auto CallStub =
        oldRows::callRows<StubLayout.size()>(StubLayout, std::array { oldRows::NotRead }, Host);
    inline constexpr auto RestoreInstanceContext = std::to_array({ oldRows::general(OperandRole::Use) });
    // A tail call's rows end in one that is not read: its trailing Immediates (the stack arguments' bytes,
    // a dispatched one's types) follow the clobber set, whose row takes nothing else.
    inline constexpr auto TailCallDirect = oldRows::callRows<TailDirectLayout.size() + 1>(
        TailDirectLayout,
        std::array { oldRows::NotRead,
                     oldRows::NotRead,
                     oldRows::NotRead,
                     oldRows::fixedTo(OperandRole::Use, TailCountdown) },
        Internal);
    inline constexpr auto TailCallDispatched = oldRows::callRows<TailDispatchedLayout.size() + 1>(
        TailDispatchedLayout,
        std::array { oldRows::fixedTo(OperandRole::Use, DispatchRowRegister),
                     oldRows::NotRead,
                     oldRows::fixedTo(OperandRole::Use, TailCountdown) },
        Internal);
    inline constexpr auto ThrowExit =
        std::to_array({ oldRows::fixedTo(OperandRole::Use, Host.integerResults[0]) });
    // The loop writes its result before it reads its operands again, on a retry: Early, so that it shares
    // no register with them.
    inline constexpr auto ExclusiveReadModifyWrite = std::to_array({ oldRows::general(OperandRole::Early),
                                                                     oldRows::general(OperandRole::Use),
                                                                     oldRows::general(OperandRole::Use),
                                                                     oldRows::NotRead,
                                                                     oldRows::NotRead,
                                                                     oldRows::MemoryRow });
    inline constexpr auto ExclusiveCompareExchange = std::to_array({ oldRows::general(OperandRole::Early),
                                                                     oldRows::general(OperandRole::Use),
                                                                     oldRows::general(OperandRole::Use),
                                                                     oldRows::general(OperandRole::Use),
                                                                     oldRows::NotRead,
                                                                     oldRows::MemoryRow });
} // namespace oldPseudoRows

/// Every pseudo-instruction's constraints, in Pseudo order, as PseudoTable held them.
inline constexpr auto OldPseudoConstraintTable = std::to_array<std::span<machine::OperandConstraint const>>({
    oldPseudoRows::MoveConstant,
    oldPseudoRows::AllocateStack,
    oldPseudoRows::Entry,
    oldPseudoRows::LoadIncomingGeneral,
    oldPseudoRows::LoadIncomingFloat,
    oldPseudoRows::LoadIncomingFloat,
    oldPseudoRows::LoadVectorConstant,
    oldPseudoRows::Poll,
    oldPseudoRows::PollCountdown,
    oldPseudoRows::PollStored,
    oldPseudoRows::TrapIf,
    oldPseudoRows::TrapIfSubject,
    oldPseudoRows::TrapIfPending,
    oldPseudoRows::TrapIfZero,
    oldPseudoRows::TrapIfZeroSubject,
    oldPseudoRows::Trap,
    oldPseudoRows::Switch,
    oldPseudoRows::Return,
    oldPseudoRows::CallDirect,
    oldPseudoRows::CallDispatched,
    oldPseudoRows::CallStub,
    oldPseudoRows::RestoreInstanceContext,
    oldPseudoRows::ExclusiveReadModifyWrite,
    oldPseudoRows::ExclusiveCompareExchange,
    oldPseudoRows::TailCallDirect,
    oldPseudoRows::TailCallDispatched,
    oldPseudoRows::ThrowExit,
});

static_assert(OldPseudoConstraintTable.size() == PseudoCount,
              "OldPseudoConstraintTable must hold one row per Pseudo");

} // namespace isoline::compiler::arm64::testing
