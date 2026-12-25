// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/arm64/StubRows.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/arm64/testing/OldPseudoTable.hpp>
#include <isoline/compiler/intermediate/OperationMeanings.hpp>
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
    // callee: a stub row's stub, or a StubCall step of its step row. CopyArrayInline's row is still C++ (its
    // lane's, [emitter]): its emitter calls CopyElements, its contract's callee.
    auto checked = std::size_t { 0 };
    for (auto const& row: arm64::SelectionTable)
    {
        auto const meaning = isoline::compiler::intermediate::meaningOf(row.root);
        if (!meaning || !meaning->contract)
            continue;
        INFO(row.name);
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
                    return step.kind == machine::StepKind::StubCall && step.form == callee;
                }));
        }
        else
        {
            CHECK(row.emitter.kind == arm64::EmitterKind::CopyArrayInline);
            CHECK(meaning->contract->callee == isoline::compiler::RuntimeStub::CopyElements);
        }
        ++checked;
    }
    CHECK(checked == 4);
}
