// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/FrameRows.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/StubRows.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/arm64/testing/OldPseudoTable.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Contracts.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace
{
namespace arm64 = isoline::compiler::arm64;
namespace machine = isoline::compiler::machine;
} // namespace

TEST_CASE("Arm64Contracts.constraintsDerivedFromContractsEqualTheOld")
{
    // Every pseudo-instruction's constraints, derived from its contract under the host convention of every OS
    // ABI (AAPCS64, every one's), are the rows PseudoTable held for it before the contracts: the ones the
    // target gives the allocator and the verifier, and the ones constraintsOf() derives at run time.
    for (auto const abi: { machine::OperatingSystemAbi::SystemV,
                           machine::OperatingSystemAbi::Windows,
                           machine::OperatingSystemAbi::Apple })
    {
        auto const description =
            machine::TargetDescription { .architecture = machine::Architecture::Arm64, .abi = abi };
        auto const& host = arm64::conventionRow(machine::hostConvention(description));
        auto const target = arm64::Arm64Target::create(description);
        REQUIRE(target.has_value());
        REQUIRE(arm64::PseudoContractTable.size() == arm64::PseudoCount);
        for (auto const index: std::views::iota(std::size_t { 0 }, arm64::PseudoCount))
        {
            auto const pseudo = static_cast<arm64::Pseudo>(index);
            INFO(arm64::PseudoTable[index].name << " under ABI "
                                                << static_cast<int>(std::to_underlying(abi)));
            auto const& old = arm64::testing::OldPseudoConstraintTable[index];
            auto const derived = machine::constraintsOf(arm64::PseudoContractTable[index], host);
            CHECK(std::ranges::equal(derived.view(), old));
            CHECK(std::ranges::equal(target->constraints(arm64::opcodeOf(pseudo)), old));
            CHECK(std::ranges::equal(arm64::PseudoTable[index].constraints, old));
        }
    }
}

TEST_CASE("Arm64Contracts.callsNameTheirConventions")
{
    // A call's contract names the convention its clobber operand does: the internal one for a Wasm call, the
    // host's for a stub, a poll's own for a poll; a call of the internal convention passes the result area's
    // pointer in x8.
    using enum arm64::Pseudo;
    auto const contractOf = [](arm64::Pseudo pseudo) -> machine::PseudoContract const& {
        return arm64::PseudoContractTable[std::to_underlying(pseudo)];
    };
    CHECK(contractOf(CallDirect).clobbers.convention.row == &arm64::pseudoRows::Internal);
    CHECK(contractOf(CallStub).clobbers.convention.row == nullptr);
    CHECK(contractOf(CallStub).stubs.operand == 0);
    CHECK(contractOf(Poll).clobbers.convention.row == &arm64::pseudoRows::Safepoint);
    CHECK(contractOf(ExclusiveCompareExchange).records.contains(machine::ContractRecord::FaultSite));
    auto const direct = machine::constraintsOf(contractOf(CallDirect), arm64::pseudoRows::Host);
    CHECK(direct.view()[arm64::pseudoRows::DirectLayout.pointer()].fixed == 8);
}

TEST_CASE("Arm64Contracts.stubCallRowsCallTheirMeaningsCallee")
{
    // Every selection row of an operation whose meaning is a contract's (#541's E19) calls that contract's
    // callee: a stub row's stub, a StubCall step of its step row (CopyArrayInline's, #541's L0), or a throw's
    // Pseudo::CallStub of its stub (#541's L6).
    auto checked = std::size_t { 0 };
    auto calls = std::size_t { 0 };
    for (auto const& row: arm64::SelectionTable)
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
        if (row.emitter.kind == arm64::EmitterKind::StubCall)
            CHECK(
                std::to_underlying(arm64::stubRow(static_cast<arm64::StubRowId>(row.emitter.parameter)).stub)
                == callee);
        else if (row.emitter.kind == arm64::EmitterKind::Steps)
        {
            auto const& stepRow = arm64::StepRowTable[row.emitter.parameter];
            CHECK(std::ranges::any_of(
                std::span { stepRow.steps }.first(stepRow.count), [callee](machine::Step const& step) {
                    auto const callsStub = step.kind == machine::StepKind::Pseudo
                                           && step.form == std::to_underlying(arm64::Pseudo::CallStub)
                                           && step.operands[0].slot == machine::Slot::Immediate
                                           && std::cmp_equal(step.operands[0].value, callee);
                    return callsStub || (step.kind == machine::StepKind::StubCall && step.form == callee);
                }));
        }
        else
            FAIL_CHECK("a contract meaning's row is a stub row or steps");
        ++checked;
    }
    CHECK(checked == 6); // the four stub rows' and the two throws'
    // call, call_indirect, call_reference, call_import, call_stub and the four tail calls
    CHECK(calls == 9);
}

namespace
{
/// Whether @p row leaves its function by a call: a pseudo-instruction that releases the frame and hands its
/// callee the countdown (a tail call's), where a call's falls through to the code after it.
[[nodiscard]] bool leavesTheFunction(arm64::StepRow const& row)
{
    return std::ranges::any_of(std::span { row.steps }.first(row.count), [](machine::Step const& step) {
        if (step.kind != machine::StepKind::Pseudo)
            return false;
        auto const& contract = arm64::PseudoContractTable[step.form];
        return contract.stack == machine::ContractStack::ReleasesFrame
               && contract.countdown == machine::ContractCountdown::Settles;
    });
}

/// The step row @p id.
[[nodiscard]] arm64::StepRow const& stepRowOf(arm64::StepRowId id)
{
    return arm64::StepRowTable[std::to_underlying(id)];
}
} // namespace

TEST_CASE("Arm64Contracts.tailCallRowsLeaveTheFunction")
{
    // A tail call's meaning leaves its function (ContractEffect::LeavesFunction, #541's L5): every selection
    // row of such an operation leaves by its call, and a lowering that calls and falls through, a call's, is
    // refused.
    using isoline::compiler::intermediate::ContractEffect;
    auto leaving = std::size_t { 0 };
    for (auto const& row: arm64::SelectionTable)
    {
        auto const meaning = isoline::compiler::intermediate::meaningOf(row.root);
        if (!meaning || !meaning->contract
            || !meaning->contract->effects.contains(ContractEffect::LeavesFunction))
            continue;
        INFO(row.name);
        REQUIRE(row.emitter.kind == arm64::EmitterKind::Steps);
        CHECK(leavesTheFunction(arm64::StepRowTable[row.emitter.parameter]));
        ++leaving;
    }
    CHECK(leaving == 4); // return_call, return_call_import, return_call_indirect, return_call_reference
    // return_call lowered as call's row, which returns to the code after it: refused.
    CHECK_FALSE(leavesTheFunction(stepRowOf(arm64::StepRowId::Call)));
    CHECK_FALSE(leavesTheFunction(stepRowOf(arm64::StepRowId::CallImport)));
    // So is the row's own return, which leaves by no call.
    CHECK_FALSE(leavesTheFunction(stepRowOf(arm64::StepRowId::Return)));
    CHECK(leavesTheFunction(stepRowOf(arm64::StepRowId::TailCallImport)));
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

TEST_CASE("Arm64Contracts.entryContract")
{
    // The Entry pseudo-instruction stands for the prologue (FrameRows.def, #541's L3): its contract states
    // what every OS ABI's prologue does. It builds the frame, records each step of it, polls (PollSlow, the
    // entry poll's slow path, a failed status through the trap exit) and charges the countdown; a check of
    // the call depth or the native stack traps at a pre-frame trap site. It reads no operand: the prologue
    // reads its immediates. A return's epilogue releases the frame and records nothing.
    auto const& entry = arm64::PseudoContractTable[std::to_underlying(arm64::Pseudo::Entry)];
    CHECK(entry.stack == machine::ContractStack::BuildsFrame);
    CHECK(entry.countdown == machine::ContractCountdown::Charges);
    CHECK(entry.traps == machine::ContractTraps::TrapExit);
    CHECK(entry.stubs.calls(isoline::compiler::RuntimeStub::PollSlow));
    CHECK(entry.records.contains(machine::ContractRecord::UnwindStep));
    CHECK(entry.clobbers.kind == machine::ClobberKind::None);
    auto const& ret = arm64::PseudoContractTable[std::to_underlying(arm64::Pseudo::Return)];
    CHECK(ret.stack == machine::ContractStack::ReleasesFrame);
    for (auto const& row: arm64::FrameRowTable)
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
    CHECK(arm64::hasExpansionRow(arm64::Pseudo::Entry));
    CHECK(arm64::expansionRowOf(arm64::Pseudo::Entry).used().empty());
}
