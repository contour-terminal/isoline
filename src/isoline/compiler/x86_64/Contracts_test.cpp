// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Contracts.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>
#include <isoline/compiler/x86_64/FrameRows.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>
#include <isoline/compiler/x86_64/StubRows.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/compiler/x86_64/testing/OldPseudoConstraints.hpp>

namespace
{
namespace x64 = isoline::compiler::x86_64;
namespace machine = isoline::compiler::machine;

/// The constraint tables of every pseudo-instruction under the host convention @p convention, as they were
/// before the contracts.
[[nodiscard]] std::span<std::span<machine::OperandConstraint const> const> oldTableOf(
    machine::Convention convention)
{
    if (convention == machine::Convention::Windows64)
        return x64::testing::OldPseudoConstraints<x64::Windows64Convention>::Table;
    REQUIRE(convention == machine::Convention::SystemV);
    return x64::testing::OldPseudoConstraints<x64::SystemVConvention>::Table;
}
} // namespace

TEST_CASE("X86_64Contracts.constraintsDerivedFromContractsEqualTheOld")
{
    // Every pseudo-instruction's constraints, derived from its contract under the host convention of every OS
    // ABI, are the rows the old PseudoConstraints held for it: the ones the target gives the allocator and
    // the verifier, and the ones constraintsOf() derives at run time.
    for (auto const abi: { machine::OperatingSystemAbi::SystemV,
                           machine::OperatingSystemAbi::Windows,
                           machine::OperatingSystemAbi::Apple })
    {
        auto const description =
            machine::TargetDescription { .architecture = machine::Architecture::X64, .abi = abi };
        auto const convention = machine::hostConvention(description);
        auto const& host = x64::conventionRow(convention);
        auto const target = x64::X64Target::create(description);
        REQUIRE(target.has_value());
        auto const old = oldTableOf(convention);
        REQUIRE(old.size() == x64::PseudoCount);
        REQUIRE(x64::PseudoContractTable.size() == x64::PseudoCount);
        for (auto const index: std::views::iota(std::size_t { 0 }, x64::PseudoCount))
        {
            auto const pseudo = static_cast<x64::Pseudo>(index);
            INFO(x64::nameOf(pseudo) << " under ABI " << static_cast<int>(std::to_underlying(abi)));
            auto const derived = machine::constraintsOf(x64::PseudoContractTable[index], host);
            CHECK(std::ranges::equal(derived.view(), old[index]));
            CHECK(std::ranges::equal(target->constraints(x64::opcodeOf(pseudo)), old[index]));
        }
    }
}

TEST_CASE("X86_64Contracts.callsNameTheirConventions")
{
    // A call's contract names the convention its clobber operand does: the internal one for a Wasm call, the
    // host's for a stub, a poll's own for a poll; and the stub a CallStub calls is its first operand's.
    using enum x64::Pseudo;
    auto const contractOf = [](x64::Pseudo pseudo) -> machine::PseudoContract const& {
        return x64::PseudoContractTable[std::to_underlying(pseudo)];
    };
    CHECK(contractOf(CallDirect).clobbers.convention.row == &x64::WasmInternalConvention);
    CHECK(contractOf(CallStub).clobbers.convention.row == nullptr);
    CHECK(contractOf(CallStub).stubs.operand == 0);
    CHECK(contractOf(Poll).clobbers.convention.row == &x64::SafepointConvention);
    CHECK(contractOf(Poll).stubs.calls(isoline::compiler::RuntimeStub::PollSlow));
    CHECK(contractOf(Branch).clobbers.kind == machine::ClobberKind::None);
    CHECK(contractOf(AtomicLoop).records.contains(machine::ContractRecord::FaultSite));
}

TEST_CASE("X86_64Contracts.stubCallRowsCallTheirMeaningsCallee")
{
    // Every selection row of an operation whose meaning is a contract's (#541's E19) calls that contract's
    // callee: a stub row's stub, a StubCall step of its step row, or the stub a throw's StubWord step names,
    // which L4's CallStub row calls (#541's L6).
    auto checked = std::size_t { 0 };
    auto calls = std::size_t { 0 };
    for (auto const& row: x64::SelectionTable)
    {
        auto const meaning = isoline::compiler::intermediate::meaningOf(row.root);
        if (!meaning || !meaning->contract)
            continue;
        INFO(row.name);
        // A call's callee its operands name, no fixed stub (#541's L4): a call row of its own.
        if (meaning->contract->calleeKind != isoline::compiler::intermediate::CalleeKind::Stub)
        {
            ++calls;
            continue;
        }
        auto const callee = std::to_underlying(meaning->contract->callee);
        if (row.emitter.kind == x64::EmitterKind::StubCall)
            CHECK(std::to_underlying(x64::stubRow(static_cast<x64::StubRowId>(row.emitter.parameter)).stub)
                  == callee);
        else
        {
            REQUIRE(row.emitter.kind == x64::EmitterKind::Steps);
            CHECK(std::ranges::any_of(
                x64::StepRowTable[row.emitter.parameter].steps, [callee](machine::Step const& step) {
                    auto const namesStub = step.kind == machine::StepKind::Derive
                                           && step.derive == std::to_underlying(x64::StepProvider::StubWord)
                                           && std::cmp_equal(step.operands[1].value, callee);
                    return namesStub || (step.kind == machine::StepKind::StubCall && step.form == callee);
                }));
        }
        ++checked;
    }
    CHECK(checked == 6); // the four stub rows' and the two throws'
    // call, call_indirect, call_reference, call_import, call_stub, bulk memory's four and the four tail
    // calls
    CHECK(calls == 13);
}

namespace
{
/// Whether @p steps leave their function by a call: a pseudo-instruction that releases the frame and hands
/// its callee the countdown (a tail call's), where a call's falls through to the code after it.
[[nodiscard]] bool leavesTheFunction(std::span<machine::Step const> steps)
{
    return std::ranges::any_of(steps, [](machine::Step const& step) {
        if (step.kind != machine::StepKind::Pseudo)
            return false;
        auto const& contract = x64::PseudoContractTable[step.form];
        return contract.stack == machine::ContractStack::ReleasesFrame
               && contract.countdown == machine::ContractCountdown::Settles;
    });
}
} // namespace

TEST_CASE("X86_64Contracts.tailCallRowsLeaveTheFunction")
{
    // A tail call's meaning leaves its function (ContractEffect::LeavesFunction, #541's L5): every selection
    // row of such an operation leaves by its call, and a lowering that calls and falls through, a call's, is
    // refused.
    using isoline::compiler::intermediate::ContractEffect;
    auto leaving = std::size_t { 0 };
    for (auto const& row: x64::SelectionTable)
    {
        auto const meaning = isoline::compiler::intermediate::meaningOf(row.root);
        if (!meaning || !meaning->contract
            || !meaning->contract->effects.contains(ContractEffect::LeavesFunction))
            continue;
        INFO(row.name);
        REQUIRE(row.emitter.kind == x64::EmitterKind::Steps);
        CHECK(leavesTheFunction(x64::StepRowTable[row.emitter.parameter].steps));
        ++leaving;
    }
    CHECK(leaving == 4); // return_call, return_call_import, return_call_indirect, return_call_reference
    // return_call lowered as call's row, which returns to the code after it: refused.
    CHECK_FALSE(leavesTheFunction(x64::StepRowTable[std::to_underlying(x64::StepRowId::Call)].steps));
    CHECK_FALSE(leavesTheFunction(x64::StepRowTable[std::to_underlying(x64::StepRowId::CallImport)].steps));
    // So is the row's own return, which leaves by no call.
    CHECK_FALSE(leavesTheFunction(x64::StepRowTable[std::to_underlying(x64::StepRowId::Return)].steps));
    CHECK(leavesTheFunction(x64::StepRowTable[std::to_underlying(x64::StepRowId::TailCallImport)].steps));
}

namespace
{
/// Whether every record a step of @p steps makes is one @p contract names (a frame's record an unwind step),
/// and every stub a step calls one it calls.
[[nodiscard]] bool stepsKeepTo(std::span<machine::ExpansionStep const> steps,
                               machine::PseudoContract const& contract)
{
    return std::ranges::all_of(steps, [&](machine::ExpansionStep const& step) {
        if (step.kind == machine::ExpansionStepKind::StubCall)
            return contract.stubs.calls(static_cast<isoline::compiler::RuntimeStub>(step.form));
        if (step.kind != machine::ExpansionStepKind::Record)
            return true;
        auto const record = static_cast<machine::ExpansionRecord>(step.form);
        return (record == machine::ExpansionRecord::UnwindStep
                || record == machine::ExpansionRecord::FrameRecord)
               && contract.records.contains(machine::ContractRecord::UnwindStep);
    });
}
} // namespace

TEST_CASE("X86_64Contracts.entryContract")
{
    // The Entry pseudo-instruction stands for the prologue (FrameRows.def, #541's L3): its contract states
    // what every OS ABI's prologue does. It builds the frame, records each step of it, polls (PollSlow, the
    // entry poll's slow path, a failed status through the trap exit) and charges the countdown; a check of
    // the call depth or the native stack traps at a pre-frame trap site. It reads no operand: the prologue
    // reads its immediates. A return's epilogue releases the frame and records nothing.
    auto const& entry = x64::PseudoContractTable[std::to_underlying(x64::Pseudo::Entry)];
    CHECK(entry.stack == machine::ContractStack::BuildsFrame);
    CHECK(entry.countdown == machine::ContractCountdown::Charges);
    CHECK(entry.traps == machine::ContractTraps::TrapExit);
    CHECK(entry.stubs.calls(isoline::compiler::RuntimeStub::PollSlow));
    CHECK(entry.records.contains(machine::ContractRecord::UnwindStep));
    CHECK(entry.clobbers.kind == machine::ClobberKind::None);
    auto const& ret = x64::PseudoContractTable[std::to_underlying(x64::Pseudo::Return)];
    CHECK(ret.stack == machine::ContractStack::ReleasesFrame);
    for (auto const& row: x64::FrameRowTable)
    {
        INFO(static_cast<int>(std::to_underlying(row.abi)));
        CHECK(stepsKeepTo(row.prologue, entry));
        CHECK(stepsKeepTo(row.bodyEntry, entry));
        CHECK(stepsKeepTo(row.epilogue, ret));
        CHECK(std::ranges::none_of(row.epilogue, [](machine::ExpansionStep const& step) {
            return step.kind == machine::ExpansionStepKind::Record
                   || step.kind == machine::ExpansionStepKind::StubCall;
        }));
        // The prologue polls and builds the frame: a PollSlow call, and a record of each step it builds.
        CHECK(std::ranges::any_of(row.prologue, [](machine::ExpansionStep const& step) {
            return step.kind == machine::ExpansionStepKind::StubCall;
        }));
    }
    // Its row is empty: nothing of the entry is left in the body.
    CHECK(x64::hasExpansionRow(x64::Pseudo::Entry));
    CHECK(x64::expansionRowOf(x64::Pseudo::Entry).used().empty());
}

TEST_CASE("X86_64Contracts.bulkMemoryNamesTheHelpersItCalls")
{
    // memory.copy's and memory.fill's paths call the execution state's helpers through their fields, their
    // BulkMemoryRow's (#541's L7): the copy or fill in line, the stored one out of line, no runtime stub.
    for (auto const& row: x64::BulkMemoryTable)
    {
        INFO(std::to_underlying(row.pseudo));
        auto const& stubs = x64::PseudoContractTable[std::to_underlying(row.pseudo)].stubs;
        CHECK(stubs.fixed == 0);
        CHECK_FALSE(stubs.operand.has_value());
        CHECK(stubs.callsHelper(row.helper));
        CHECK(stubs.callsHelper(row.stored));
        CHECK(stubs.helpers
              == ((uint64_t { 1 } << std::to_underlying(row.helper))
                  | (uint64_t { 1 } << std::to_underlying(row.stored))));
    }
}
