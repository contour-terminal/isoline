// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/intermediate/OperationMeanings.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Contracts.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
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
    // callee: a stub row's stub, or a StubCall step of its step row.
    auto checked = std::size_t { 0 };
    for (auto const& row: x64::SelectionTable)
    {
        auto const meaning = isoline::compiler::intermediate::meaningOf(row.root);
        if (!meaning || !meaning->contract)
            continue;
        INFO(row.name);
        auto const callee = std::to_underlying(meaning->contract->callee);
        if (row.emitter.kind == x64::EmitterKind::StubCall)
            CHECK(std::to_underlying(x64::stubRow(static_cast<x64::StubRowId>(row.emitter.parameter)).stub)
                  == callee);
        else
        {
            REQUIRE(row.emitter.kind == x64::EmitterKind::Steps);
            CHECK(std::ranges::any_of(
                x64::StepRowTable[row.emitter.parameter].steps, [callee](machine::Step const& step) {
                    return step.kind == machine::StepKind::StubCall && step.form == callee;
                }));
        }
        ++checked;
    }
    CHECK(checked == 4);
}
