// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's pseudo-instruction constraint tables as they were before #541's E18 derived them from the
// contracts (PseudoContracts.def): a verbatim copy, for
// X86_64Contracts.constraintsDerivedFromContractsEqualTheOld only, which holds the derived constraints to
// them for every pseudo and every host convention. Never edited.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

namespace isoline::compiler::x86_64::testing
{

namespace oldRows
{
    /// A row at a position that is not read: an Immediate's or a label's.
    inline constexpr auto NotRead = machine::OperandConstraint {};

    /// A General operand of @p role.
    constexpr machine::OperandConstraint general(machine::OperandRole role) noexcept
    {
        return machine::OperandConstraint { .role = role, .registerClass = machine::RegisterClass::General };
    }

    /// A Float operand of @p role in xmm0 to xmm15: a pseudo-instruction's whose expansion names it in a form
    /// without an EVEX one (P5b D26).
    constexpr machine::OperandConstraint lowFloat(machine::OperandRole role) noexcept
    {
        return machine::OperandConstraint { .role = role,
                                            .registerClass = machine::RegisterClass::Float,
                                            .subset = machine::RegisterSubset::Low16 };
    }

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

    /// Whether a call's rows give its convention's argument or result registers positions.
    enum class Positions : uint8_t
    {
        None, ///< None: a poll passes nothing and returns nothing.
        Each, ///< One per register of the row, General then Float.
    };

    /// The rows of an instruction of @p lead leading rows, then a fixed Use per argument register of @p row
    /// (General, then Float) when @p arguments says so, then the clobber row, then a fixed Def per result
    /// register of @p row (General, then Float) when @p results says so.
    template <std::size_t Count, std::size_t Lead>
    constexpr std::array<machine::OperandConstraint, Count> callRows(
        std::array<machine::OperandConstraint, Lead> const& lead,
        machine::ConventionRow const& row,
        Positions arguments,
        Positions results) noexcept
    {
        auto rows = std::array<machine::OperandConstraint, Count> {};
        auto next = std::size_t { 0 };
        for (auto const& constraint: lead)
            rows[next++] = constraint;
        if (arguments == Positions::Each)
            for (auto const files: { row.integerArguments, row.floatArguments })
                for (auto const reg: files)
                    rows[next++] = fixedTo(machine::OperandRole::Use, reg);
        rows[next++] = ClobberRow;
        if (results == Positions::Each)
            for (auto const files: { row.integerResults, row.floatResults })
                for (auto const reg: files)
                    rows[next++] = fixedTo(machine::OperandRole::Def, reg);
        return rows;
    }

    /// How many argument registers @p row has, both classes.
    constexpr std::size_t argumentCount(machine::ConventionRow const& row) noexcept
    {
        return row.integerArguments.size() + row.floatArguments.size();
    }

    /// How many result registers @p row has, both classes.
    constexpr std::size_t resultCount(machine::ConventionRow const& row) noexcept
    {
        return row.integerResults.size() + row.floatResults.size();
    }
} // namespace oldRows

/// The pseudo-instructions' rows when the host convention is @p Host, as they were.
template <machine::ConventionRow const& Host>
struct OldPseudoConstraints
{
    /// A Wasm call's layout: its leading operands, the internal convention's arguments and clobbers.
    static constexpr auto wasmCall(std::size_t lead) noexcept
    {
        return CallLayout { .lead = lead,
                            .arguments = oldRows::argumentCount(WasmInternalConvention),
                            .results = oldRows::resultCount(WasmInternalConvention) };
    }

    /// CallDirect's layout: the code index, the bytes it pops and the callee's ContextOnReturn, then a Wasm
    /// call's.
    static constexpr auto DirectLayout = wasmCall(3);
    /// A Wasm tail call's layout: its leading operands, the internal convention's arguments and clobbers, no
    /// result (the callee returns to the caller's caller).
    static constexpr auto tailCall(std::size_t lead) noexcept
    {
        return CallLayout { .lead = lead,
                            .arguments = oldRows::argumentCount(WasmInternalConvention),
                            .results = 0 };
    }
    /// TailCallDirect's layout.
    static constexpr auto TailDirectLayout = tailCall(TailDirectLead);
    /// TailCallDispatched's layout.
    static constexpr auto TailDispatchedLayout = tailCall(TailDispatchedLead);
    /// CallDispatched's layout: the row (r10), then a Wasm call's.
    static constexpr auto DispatchedLayout = wasmCall(DispatchedLead);
    /// CallStub's layout: the stub, the host convention's General arguments, its clobbers, its General
    /// results.
    static constexpr auto StubLayout = CallLayout { .lead = 1,
                                                    .arguments = Host.integerArguments.size(),
                                                    .results = Host.integerResults.size() };
    /// Poll's layout: its countdown, the interrupt flag's address and its site, the host convention's
    /// clobbers.
    static constexpr auto PollLayout = CallLayout { .lead = 3, .arguments = 0, .results = 0 };
    /// PollCountdown's layout: its countdown and its site, the host convention's clobbers.
    static constexpr auto PollCountdownLayout = CallLayout { .lead = 2, .arguments = 0, .results = 0 };
    /// PollStored's layout: its site, the host convention's clobbers.
    static constexpr auto PollStoredLayout = CallLayout { .lead = 1, .arguments = 0, .results = 0 };

    static constexpr auto Branch =
        std::to_array({ oldRows::general(machine::OperandRole::Use), oldRows::NotRead, oldRows::NotRead });
    static constexpr auto CompareBranch = std::to_array({ oldRows::NotRead,
                                                          oldRows::NotRead,
                                                          oldRows::general(machine::OperandRole::Use),
                                                          oldRows::general(machine::OperandRole::Use),
                                                          oldRows::NotRead,
                                                          oldRows::NotRead });
    // ucomiss and ucomisd, legacy forms without a VEX one of the same operands: xmm0 to xmm15 (P5b D26).
    static constexpr auto FloatCompareBranch = std::to_array({ oldRows::NotRead,
                                                               oldRows::NotRead,
                                                               oldRows::lowFloat(machine::OperandRole::Use),
                                                               oldRows::lowFloat(machine::OperandRole::Use),
                                                               oldRows::NotRead,
                                                               oldRows::NotRead });
    static constexpr auto Switch = std::to_array({ oldRows::general(machine::OperandRole::Use),
                                                   oldRows::general(machine::OperandRole::Early),
                                                   oldRows::general(machine::OperandRole::Early),
                                                   oldRows::NotRead,
                                                   oldRows::NotRead,
                                                   oldRows::NotRead });
    static constexpr auto Return = std::to_array({
        oldRows::fixedTo(machine::OperandRole::Use, WasmInternalConvention.integerResults[0]),
        oldRows::fixedTo(machine::OperandRole::Use, WasmInternalConvention.integerResults[1]),
        oldRows::fixedTo(machine::OperandRole::Use, WasmInternalConvention.floatResults[0]),
        oldRows::fixedTo(machine::OperandRole::Use, WasmInternalConvention.floatResults[1]),
        oldRows::NotRead,
    });
    // A trap site's last row: the step countdown its trap path stores, when the selection named one
    // (Writer::trapsStore()); a site without it has the row's operands but that one.
    static constexpr auto Trap =
        std::to_array({ oldRows::NotRead, oldRows::general(machine::OperandRole::Use) });
    static constexpr auto TrapIf =
        std::to_array({ oldRows::NotRead, oldRows::NotRead, oldRows::general(machine::OperandRole::Use) });
    static constexpr auto TrapIfSubject = std::to_array({ oldRows::NotRead,
                                                          oldRows::NotRead,
                                                          oldRows::general(machine::OperandRole::Use),
                                                          oldRows::general(machine::OperandRole::Use) });
    static constexpr auto TrapIfPending = std::to_array({ oldRows::NotRead });
    static constexpr auto LoadIncomingGeneral =
        std::to_array({ oldRows::general(machine::OperandRole::Def), oldRows::NotRead });
    static constexpr auto LoadIncomingFloat =
        std::to_array({ machine::OperandConstraint { .role = machine::OperandRole::Def,
                                                     .registerClass = machine::RegisterClass::Float },
                        oldRows::NotRead });
    static constexpr auto LoadIncomingVector = LoadIncomingFloat;
    static constexpr auto Poll =
        oldRows::callRows<PollLayout.size()>(std::array { oldRows::general(machine::OperandRole::UseDef),
                                                          oldRows::general(machine::OperandRole::Use),
                                                          oldRows::NotRead },
                                             Host,
                                             oldRows::Positions::None,
                                             oldRows::Positions::None);
    static constexpr auto PollCountdown = oldRows::callRows<PollCountdownLayout.size()>(
        std::array { oldRows::general(machine::OperandRole::UseDef), oldRows::NotRead },
        Host,
        oldRows::Positions::None,
        oldRows::Positions::None);
    static constexpr auto PollStored = oldRows::callRows<PollStoredLayout.size()>(
        std::array { oldRows::NotRead }, Host, oldRows::Positions::None, oldRows::Positions::None);
    static constexpr auto CallDirect = oldRows::callRows<DirectLayout.size()>(
        std::array { oldRows::NotRead, oldRows::NotRead, oldRows::NotRead },
        WasmInternalConvention,
        oldRows::Positions::Each,
        oldRows::Positions::Each);
    static constexpr auto CallDispatched = oldRows::callRows<DispatchedLayout.size()>(
        std::array { oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)) },
        WasmInternalConvention,
        oldRows::Positions::Each,
        oldRows::Positions::Each);
    static constexpr auto CallStub = [] {
        auto rows = std::array<machine::OperandConstraint, StubLayout.size()> {};
        auto next = std::size_t { 0 };
        rows[next++] = oldRows::NotRead;
        for (auto const reg: Host.integerArguments)
            rows[next++] = oldRows::fixedTo(machine::OperandRole::Use, reg);
        rows[next++] = oldRows::ClobberRow;
        for (auto const reg: Host.integerResults)
            rows[next++] = oldRows::fixedTo(machine::OperandRole::Def, reg);
        return rows;
    }();
    static constexpr auto TailCallDirect = oldRows::callRows<TailDirectLayout.size()>(
        std::array { oldRows::NotRead, oldRows::NotRead, oldRows::NotRead, oldRows::NotRead },
        WasmInternalConvention,
        oldRows::Positions::Each,
        oldRows::Positions::None);
    // Its signature's Immediates follow its clobbers: one row past them, not read, which they all take.
    static constexpr auto TailCallDispatched = oldRows::callRows<TailDispatchedLayout.size() + 1>(
        std::array { oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
                     oldRows::NotRead,
                     oldRows::NotRead },
        WasmInternalConvention,
        oldRows::Positions::Each,
        oldRows::Positions::None);
    static constexpr auto Entry = std::to_array({ oldRows::NotRead, oldRows::NotRead, oldRows::NotRead });
    static constexpr auto ThrowExit =
        std::to_array({ oldRows::fixedTo(machine::OperandRole::Use, Host.integerResults[0]) });
    // movdqu, pxor or pcmpeqd, whose VEX forms have no EVEX one: xmm0 to xmm15 (P5b D26).
    static constexpr auto LoadVectorConstant =
        std::to_array({ oldRows::lowFloat(machine::OperandRole::Def), oldRows::NotRead, oldRows::NotRead });
    static constexpr auto CopyMemory =
        std::to_array({ oldRows::NotRead,
                        oldRows::NotRead,
                        oldRows::NotRead,
                        oldRows::NotRead,
                        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
                        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R11)),
                        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::Rax)),
                        oldRows::ClobberRow });
    static constexpr auto SharedCopyMemory = std::to_array({
        oldRows::NotRead,
        oldRows::NotRead,
        oldRows::NotRead,
        oldRows::NotRead,
        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R11)),
        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::Rax)),
        oldRows::ClobberRow,
        oldRows::fixedTo(machine::OperandRole::Def, physical(Gpr::Rdi)),
        oldRows::fixedTo(machine::OperandRole::Def, physical(Gpr::Rsi)),
    });
    static constexpr auto FillMemory =
        std::to_array({ oldRows::NotRead,
                        oldRows::NotRead,
                        oldRows::NotRead,
                        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R10)),
                        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::R11)),
                        oldRows::fixedTo(machine::OperandRole::Use, physical(Gpr::Rax)),
                        oldRows::ClobberRow });
    static constexpr auto SharedFillMemory = FillMemory;
    static constexpr auto RestoreInstanceContext =
        std::to_array({ oldRows::general(machine::OperandRole::Use) });
    static constexpr auto AtomicLoop =
        std::to_array({ oldRows::NotRead,
                        oldRows::NotRead,
                        machine::OperandConstraint { .role = machine::OperandRole::Use,
                                                     .registerClass = machine::RegisterClass::General,
                                                     .memory = machine::AllowsMemory::Yes },
                        oldRows::general(machine::OperandRole::Use),
                        oldRows::fixedTo(machine::OperandRole::UseDef, physical(Gpr::Rax)),
                        oldRows::general(machine::OperandRole::Early) });

    /// Every pseudo-instruction's rows, in Pseudo order.
    static constexpr auto Table = std::to_array<std::span<machine::OperandConstraint const>>({
        Branch,
        CompareBranch,
        FloatCompareBranch,
        Switch,
        Return,
        Trap,
        TrapIf,
        TrapIfSubject,
        TrapIfPending,
        LoadIncomingGeneral,
        LoadIncomingFloat,
        LoadIncomingVector,
        Poll,
        PollCountdown,
        PollStored,
        CallDirect,
        CallDispatched,
        CallStub,
        RestoreInstanceContext,
        CopyMemory,
        SharedCopyMemory,
        FillMemory,
        SharedFillMemory,
        AtomicLoop,
        TailCallDirect,
        TailCallDispatched,
        Entry,
        ThrowExit,
        LoadVectorConstant,
    });
    static_assert(Table.size() == PseudoCount, "OldPseudoConstraints::Table must hold one row per Pseudo");
};

} // namespace isoline::compiler::x86_64::testing
