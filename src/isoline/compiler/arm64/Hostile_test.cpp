// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/validate/ValidatedModule.hpp>

// arm64's hostile shapes past what Arm64Target_test compiles: a function past the ±1 MiB reach of its
// conditional branches, run; the largest br_table, run; and the code limit's published block. P5's shapes and
// arm64's weight column are Hostile_test.cpp's (Arm64Hostile.hostileShapesStayWithinTheBudget,
// Arm64Hostile.eachWeightClassStaysWithinItsWeight), beside the checks they share with x86-64. Every case
// compiles on every host; the code runs where the host runs arm64 code (qemu included).

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Every arm64 ABI row: its hardening (and so its landing pads) differs by row.
constexpr auto Arm64Abis =
    std::to_array({ OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple, OperatingSystemAbi::Windows });

/// A Deterministic arm64 compile under @p abi, on every host.
[[nodiscard]] isoline::compiler::CompileConfig arm64Config(OperatingSystemAbi abi)
{
    auto config = configFor(Architecture::Arm64, isoline::runtime::ExecutionMode::Deterministic, {});
    config.target.abi = abi;
    return config;
}

/// The trap code of @p outcome; none where it returned or ended otherwise.
[[nodiscard]] std::optional<TrapCode> trapOf(
    std::expected<std::vector<Value>, isoline::runtime::Abrupt> const& outcome)
{
    if (outcome)
        return std::nullopt;
    auto const* trap = std::get_if<isoline::runtime::Trap>(&outcome.error());
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// One function of more than 3 MiB of arm64 code (Review Focus 4): its entry poll and the countdown loop at
/// its start branch to their slow paths, and its first division (7 by the first parameter) to its trap sites,
/// all placed after the body, more than 1 MiB past the b.cond and cbz that reach them; its last division (100
/// by the first parameter less 1) traps from the far end. So those branches are relaxed (the inverse over a
/// b).
[[nodiscard]] std::shared_ptr<isoline::validate::ValidatedModule const> threeMebibyteModule()
{
    constexpr auto Xors = uint64_t { 170'000 };
    auto wat = std::string { "(module (func (param i32 i64) (result i64) (local i32)"
                             " (local.set 2 (i32.const 3))"
                             " (loop $countdown (local.set 2 (i32.sub (local.get 2) (i32.const 1)))"
                             "   (br_if $countdown (local.get 2)))"
                             " (local.set 1 (i64.add (local.get 1)"
                             "   (i64.extend_i32_s (i32.div_s (i32.const 7) (local.get 0)))))" };
    for (auto const index: std::views::iota(uint64_t { 0 }, Xors))
        wat +=
            std::format(" (local.set 1 (i64.xor (local.get 1) (i64.const {})))",
                        static_cast<int64_t>(0x0123'4567'89AB'CDEFULL ^ (index * 0x9E37'79B9'7F4A'7C15ULL)));
    wat += " (i64.add (local.get 1) (i64.extend_i32_s"
           "   (i32.div_s (i32.const 100) (i32.sub (local.get 0) (i32.const 1)))))))";
    return moduleOf(wat);
}

/// Checks that @p code is past 3 MiB, so that every branch from the start to a site after the body relaxes.
void checkPastThreeMebibytes(isoline::execution::CompiledModuleCode const& code)
{
    CHECK(code.compiled().code.size() > (uint64_t { 3 } << 20));
}

/// Compiles threeMebibyteModule() under @p abi, on every host, and checks its size.
void checkThreeMebibyteFunctionCompiles(OperatingSystemAbi abi)
{
    auto const module = threeMebibyteModule();
    auto const compiled = isoline::execution::testing::compileModule(*module, arm64Config(abi));
    if (!compiled)
        FAIL(isoline::compiler::describe(compiled.error()));
    checkPastThreeMebibytes(**compiled);
}

} // namespace

// threeMebibyteModule() under each arm64 ABI, its hardening (and so its landing pads) differing by row: a
// case and ctest entry each, as one compile of it takes a minute under a sanitizer. SystemV's is
// threeMebibyteFunctionRuns, which runs what it compiles.
TEST_CASE("Arm64Hostile.threeMebibyteFunctionCompiles.Apple", "[.hostile]")
{
    checkThreeMebibyteFunctionCompiles(OperatingSystemAbi::Apple);
}

TEST_CASE("Arm64Hostile.threeMebibyteFunctionCompiles.Windows", "[.hostile]")
{
    checkThreeMebibyteFunctionCompiles(OperatingSystemAbi::Windows);
}

TEST_CASE("Arm64Hostile.threeMebibyteFunctionRuns", "[.hostile]")
{
    // threeMebibyteModule() under SystemV, compiled once, and where the host runs arm64 code run, so each
    // relaxed branch is taken: a divisor of 7 returns the reference interpreter's result, one of 0 traps at
    // the start and one of 1 at the far end (a division by zero each, stated directly: where it traps is the
    // compiled code's to get right, not the reference's), and an interrupted store's first poll ends the call
    // through the entry poll's slow path.
    if (!hostRuns(Architecture::Arm64))
    {
        checkThreeMebibyteFunctionCompiles(OperatingSystemAbi::SystemV);
        return;
    }
    auto const module = threeMebibyteModule();
    auto instance = CompiledInstance::create(module, arm64Config(OperatingSystemAbi::SystemV));
    REQUIRE(instance.has_value());
    checkPastThreeMebibytes((*instance)->code());
    auto const argumentsFor = [](uint32_t divisor) {
        return std::vector<Value> { I32 { divisor }, I64 { 0x5555'AAAA'0000'FFFFULL } };
    };
    auto const returned = (*instance)->call(0, argumentsFor(7U));
    REQUIRE(returned.has_value());
    CHECK(returned == runReference(module, 0, argumentsFor(7U)).outcome);
    for (auto const divisor: { 0U, 1U })
    {
        INFO("divisor " << divisor);
        CHECK(trapOf((*instance)->call(0, argumentsFor(divisor))) == TrapCode::IntegerDivideByZero);
    }
    // Interrupted as Interruption::Pending interrupts a store once set up: the same code, not compiled again.
    (*instance)->store().interrupter()->interrupt();
    CHECK(trapOf((*instance)->call(0, std::vector<Value> { I32 { 7U }, I64 { 1U } }))
          == TrapCode::Interrupted);
}

TEST_CASE("Arm64Hostile.largestBrTable", "[.hostile]")
{
    // The largest br_table a body takes, 65'520 labels, each a block of its own (nested flat, so at any
    // depth) whose end branches its own label out of $exit: its adr reaches the table four words on and each
    // entry its own block from there, every target emitted (a table entry and at least a word each); under
    // SystemV each of the 65'520 targets is a BTI landing pad, which the production verifier checks on every
    // compile (a target without one is refused InternalVerificationFailed). Run at the last label (65'519,
    // the default's), its neighbour, the first, and 2^32 − 1 (the default): on the reference interpreter on
    // every host, compiled where arm64 code runs.
    constexpr auto Labels = uint32_t { 65'520 };
    auto wat = std::string { "(module (func (param i32) (result i32) block $exit (result i32)" };
    wat.reserve(std::size_t { Labels } * 32);
    for ([[maybe_unused]] auto const label: std::views::iota(uint32_t { 0 }, Labels))
        wat += " block";
    wat += " local.get 0 br_table";
    for (auto const label: std::views::iota(uint32_t { 0 }, Labels))
        wat += std::format(" {}", label);
    for (auto const label: std::views::iota(uint32_t { 0 }, Labels))
        wat += std::format(" end i32.const {} br $exit", label);
    wat += " end))";
    auto const module = moduleOf(wat);
    for (auto const abi: Arm64Abis)
    {
        INFO("ABI " << static_cast<int>(abi));
        auto const compiled = isoline::execution::testing::compileModule(*module, arm64Config(abi));
        if (!compiled)
            FAIL(isoline::compiler::describe(compiled.error()));
        CHECK((*compiled)->compiled().code.size() > uint64_t { Labels } * 8);
    }
    // A frame of 65'520 open labels is past HarnessLimits' 4'096 stack values (CallStackExhausted in either
    // engine): a store sized for them, on every host the reference interpreter's.
    auto const options =
        InstanceOptions { .limits = isoline::runtime::StoreLimits {
                              .maxCallDepth = isoline::execution::testing::HarnessLimits.maxCallDepth,
                              .maxStackValues = uint64_t { 2 } * Labels,
                              .maxNestedInvocations =
                                  isoline::execution::testing::HarnessLimits.maxNestedInvocations } };
    auto const indices = std::to_array({ Labels - 1, Labels - 2, 0U, 0xFFFF'FFFFU });
    for (auto const index: indices)
    {
        INFO("index " << index);
        auto const arguments = std::vector<Value> { I32 { index } };
        auto const reference = runReference(module, 0, arguments, options);
        INFO("trap " << static_cast<int>(trapOf(reference.outcome).value_or(TrapCode {})));
        CHECK(reference.outcome == std::vector<Value> { I32 { std::min(index, Labels - 1) } });
    }
    if (!hostRuns(Architecture::Arm64))
        return;
    auto instance = CompiledInstance::create(module, arm64Config(OperatingSystemAbi::SystemV), options);
    REQUIRE(instance.has_value());
    // The store's grant, about 4 MiB for its 131'040 stack values, is past a Windows main thread's 1 MiB,
    // where a Deterministic call is refused before it starts: the calls run on a thread with room for it.
    auto const grant = isoline::execution::requiredNativeStack(
        isoline::compiler::arm64::FrameRuleRow, options.limits, isoline::compiler::machine::WideValues::No);
    auto outcomes = std::vector<std::expected<std::vector<Value>, isoline::runtime::Abrupt>> {};
    auto const ran = isoline::runtime::testing::runOnSmallStack(grant + (std::size_t { 4 } << 20U), [&] {
        for (auto const index: indices)
            outcomes.push_back((*instance)->call(0, std::vector<Value> { I32 { index } }));
    });
    REQUIRE(ran.has_value());
    REQUIRE(outcomes.size() == indices.size());
    for (auto const position: std::views::iota(std::size_t { 0 }, indices.size()))
    {
        auto const index = indices[position];
        INFO("index " << index);
        CHECK(outcomes[position] == std::vector<Value> { I32 { std::min(index, Labels - 1) } });
    }
}

TEST_CASE("Arm64Hostile.codeLimitIsPublished")
{
    // docs/conformance.md's code-limits block names each architecture's ITarget::codeLimit(): x86-64's
    // 2 GiB − 1, arm64's Arm64CodeLimit, the reach of its b and bl.
    auto expected = std::vector<std::string> {};
    for (auto const [column, name]: core::views::enumerate(isoline::compiler::CompileArchitectureNames))
    {
        auto description =
            configFor(static_cast<Architecture>(column), isoline::runtime::ExecutionMode::Production, {})
                .target;
        auto const target = isoline::compiler::machine::createTarget(description);
        REQUIRE(target.has_value());
        expected.push_back(std::format("- {}: {} bytes.", name, (*target)->codeLimit()));
    }
    CHECK(expected.back() == std::format("- arm64: {} bytes.", isoline::compiler::arm64::Arm64CodeLimit));
    auto file = std::ifstream { std::string { ISOLINE_SOURCE_DIR "/docs/conformance.md" } };
    REQUIRE(file.good());
    auto lines = std::vector<std::string> {};
    auto inBlock = false;
    for (auto line = std::string {}; std::getline(file, line);)
    {
        if (line == "<!-- code-limits:end -->")
            break;
        if (inBlock)
            lines.push_back(line);
        inBlock = inBlock || line == "<!-- code-limits:begin -->";
    }
    auto joined = std::string {};
    for (auto const& line: expected)
        joined += line + '\n';
    INFO("docs/conformance.md's code-limits block should read:\n" << joined);
    CHECK(lines == expected);
}
