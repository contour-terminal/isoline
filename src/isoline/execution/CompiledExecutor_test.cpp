// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostArchitecture.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/registerallocation/testing/AssignmentChecker.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/platform/ControlFlowGuard.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/InstructionCache.hpp>
#include <isoline/platform/JitMemory.hpp>
#include <isoline/platform/Membarrier.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/UnwindRegistration.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/RecordingInstructionCache.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/SharedBulk.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>

using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Operation;
using isoline::execution::CompiledExecutor;
using isoline::execution::CompiledExecutorConfig;
using isoline::execution::ExecutorError;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::HarnessLimits;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::IrRewrite;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::ExternValue;
using isoline::runtime::FuncAddr;
using isoline::runtime::HostContext;
using isoline::runtime::I32;
using isoline::runtime::Limit;
using isoline::runtime::PollSite;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::PollCounter;

namespace
{

constexpr auto Deterministic = ExecutionMode::Deterministic;
constexpr auto Production = ExecutionMode::Production;

/// How a host function ends.
using HostOutcome = std::expected<void, Abrupt>;

/// What a host function of a test does.
using HostBody = std::function<HostOutcome(HostContext&, std::span<Value const>, std::span<Value>)>;

/// An i32 argument.
[[nodiscard]] Value i32(uint32_t bits) noexcept
{
    return I32 { .bits = bits };
}

/// The trap @p outcome ended with.
template <typename Outcome>
[[nodiscard]] std::optional<TrapCode> trapOf(Outcome const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&outcome.error());
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// Imports of one host function "host" "f" of @p type running @p body.
[[nodiscard]] std::function<std::vector<ExternValue>(Store&)> hostImport(isoline::binary::FuncType type,
                                                                         HostBody body)
{
    return [type = std::move(type), body = std::move(body)](Store& store) {
        auto const address = store.addHostFunction(
            type,
            isoline::runtime::makeHostFunction([body](HostContext& context,
                                                      std::span<Value const> arguments,
                                                      std::span<Value> results) noexcept -> HostOutcome {
                return body(context, arguments, results);
            }));
        REQUIRE(address.has_value());
        return std::vector { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address } };
    };
}

/// A compiled instance of @p wat in @p mode (Require: created).
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(std::string_view wat,
                                                         InstanceOptions options = {},
                                                         ExecutionMode mode = Deterministic)
{
    auto created = CompiledInstance::create(moduleOf(wat), hostConfig(mode, {}), std::move(options));
    if (!created)
        FAIL(isoline::compiler::describe(created.error()));
    return std::move(*created);
}

/// An observer that records every poll's site, in order.
class PollRecorder final: public isoline::runtime::IPollObserver
{
  public:
    PollRecorder() { _sites.reserve(MaximumSites); }

    void onPoll(PollSite site) noexcept override
    {
        if (_sites.size() < MaximumSites)
            _sites.push_back(site);
    }

    [[nodiscard]] std::vector<PollSite> const& sites() const noexcept { return _sites; }

  private:
    static constexpr auto MaximumSites = std::size_t { 1 } << 20;
    std::vector<PollSite> _sites;
};

/// One program of the contract corpus: a module, the function a test calls and its arguments.
struct ContractProgram
{
    std::string_view name;
    std::string_view wat;
    uint32_t codeIndex = 0;
    std::vector<Value> arguments;
};

/// The contract corpus: every PollSiteTable site a compiled function reaches without a host, in programs
/// whose control flow differs.
std::vector<ContractProgram> const& contractPrograms()
{
    static auto const programs = std::vector<ContractProgram> {
        { "loop",
          R"((module (func (param i32) (result i32)
  (loop $l (local.set 0 (i32.sub (local.get 0) (i32.const 1))) (br_if $l (local.get 0)))
  (local.get 0))))",
          0,
          { i32(20) } },
        { "recursion",
          R"((module (func $fib (param i32) (result i32)
  (if (result i32) (i32.lt_u (local.get 0) (i32.const 2))
    (then (local.get 0))
    (else (i32.add (call $fib (i32.sub (local.get 0) (i32.const 1)))
                   (call $fib (i32.sub (local.get 0) (i32.const 2)))))))))",
          0,
          { i32(10) } },
        { "br_table loop",
          R"((module (func (param i32) (result i32) (local i32)
  (block $done (loop $l
    (local.set 1 (i32.add (local.get 1) (i32.const 3)))
    (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
    (br_table $l $done (i32.eqz (local.get 0)))))
  (local.get 1))))",
          0,
          { i32(9) } },
        { "call_indirect",
          R"((module
  (type $t (func (param i32) (result i32)))
  (table 2 funcref) (elem (i32.const 0) $double $inc)
  (func $double (type $t) (i32.mul (local.get 0) (i32.const 2)))
  (func $inc (type $t) (i32.add (local.get 0) (i32.const 1)))
  (func (param i32) (result i32)
    (call_indirect (type $t) (call_indirect (type $t) (local.get 0) (i32.const 0)) (i32.const 1)))))",
          2,
          { i32(5) } },
        { "memory.fill",
          R"((module (memory 4)
  (func (param i32) (result i32)
    (memory.fill (i32.const 16) (i32.const 7) (local.get 0))
    (i32.load8_u (i32.const 100)))))",
          0,
          { i32(200'000) } },
        { "memory.grow",
          R"((module (memory 1)
  (func (param i32) (result i32)
    (drop (memory.grow (local.get 0)))
    (i32.store (i32.const 70000) (i32.const 11))
    (i32.add (memory.size) (i32.load (i32.const 70000))))))",
          0,
          { i32(2) } },
        { "blocks",
          R"((module (func (param i32) (result i32)
  (block $a (result i32) (block $b (result i32)
    (br_if $a (i32.const 1) (i32.eqz (local.get 0)))
    (br $b (i32.const 2)))
    (i32.const 3) (i32.add)))))",
          0,
          { i32(4) } },
        { "if in a loop",
          R"((module (func (param i32) (result i32) (local i32)
  (loop $l
    (if (i32.and (local.get 0) (i32.const 1))
      (then (local.set 1 (i32.add (local.get 1) (local.get 0))))
      (else (local.set 1 (i32.sub (local.get 1) (i32.const 1)))))
    (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
  (local.get 1))))",
          0,
          { i32(15) } },
        { "calls",
          R"((module
  (func $c (param i32) (result i32) (i32.mul (local.get 0) (local.get 0)))
  (func $b (param i32) (result i32) (i32.add (call $c (local.get 0)) (i32.const 1)))
  (func (param i32) (result i32) (call $b (call $b (local.get 0))))))",
          2,
          { i32(3) } },
        { "globals",
          R"((module
  (global $counter (mut i32) (i32.const 5)) (global $step i64 (i64.const 3))
  (func (param i32) (result i32)
    (global.set $counter (i32.add (global.get $counter) (i32.wrap_i64 (global.get $step))))
    (i32.add (global.get $counter) (local.get 0)))))",
          0,
          { i32(1) } },
        { "trap",
          R"((module (memory 1) (func (param i32) (result i32)
  (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
  (i32.load (i32.const 70000)))))",
          0,
          { i32(6) } },
    };
    return programs;
}

/// A module whose function 0 counts down from its argument through calls, one per step, the stack and
/// the depth charged per frame: what the exhaustion rows cut off.
constexpr auto Countdown = std::string_view { R"((module
  (func $down (param i32) (result i32) (local i64 i64)
    (if (result i32) (local.get 0)
      (then (i32.add (i32.const 1) (call $down (i32.sub (local.get 0) (i32.const 1)))))
      (else (i32.const 0)))))
)" };

/// The same compiled and in the reference: outcome, steps and the stack left charged.
void checkAgainstTheReference(std::string_view wat,
                              uint32_t codeIndex,
                              std::vector<Value> const& arguments,
                              InstanceOptions const& options)
{
    auto const reference = runReference(moduleOf(wat), codeIndex, arguments, options);
    auto instance = compiled(wat, options);
    auto const called = instance->call(codeIndex, arguments);
    CHECK(called == reference.outcome);
    CHECK(instance->store().used(Limit::Steps) == reference.steps);
    CHECK(instance->store().chargedStackValues() == 0);
    CHECK(instance->store().budgetState() == isoline::runtime::BudgetState::Settled);
}

/// Stack bounds that end @p below bytes under the stack's address where it is made.
class BoundsBelowHere final: public isoline::execution::IStackBounds
{
  public:
    explicit BoundsBelowHere(uint64_t below) noexcept:
        _lowest { isoline::execution::currentStackAddress() - static_cast<std::uintptr_t>(below) }
    {
    }

    [[nodiscard]] std::expected<std::uintptr_t, isoline::execution::StackBoundsError> lowestUsableAddress()
        const noexcept override
    {
        return _lowest;
    }

  private:
    std::uintptr_t _lowest;
};

/// The text of a function type of @p count params of @p type, and as many results when @p results.
[[nodiscard]] std::string repeated(std::string_view word, std::size_t count)
{
    auto text = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        text.append(" ").append(word);
    return text;
}

} // namespace

TEST_CASE("Contract.pollsMatchTheReference")
{
    // With an observer every poll goes through the store: the compiled code's sequence of sites is the
    // reference's, as are its results and steps.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    for (auto const& program: contractPrograms())
    {
        INFO(program.name);
        auto referencePolls = PollRecorder {};
        auto const reference = runReference(moduleOf(program.wat),
                                            program.codeIndex,
                                            program.arguments,
                                            InstanceOptions { .observer = &referencePolls });
        auto polls = PollRecorder {};
        auto instance = compiled(program.wat, InstanceOptions { .observer = &polls });
        auto const called = instance->call(program.codeIndex, program.arguments);
        CHECK(called == reference.outcome);
        CHECK(polls.sites() == referencePolls.sites());
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("GuardPages.explicitAndGuardAgreeOnSelftests", "[guardpages]")
{
    // The contract corpus, compiled as explicit code and as guard-page code under each published layout:
    // identical results, traps, poll sites, steps and stack, their memory accesses checked by a guard page
    // where the explicit code compares.
    isoline::execution::testing::requireGuardPageCode();
    auto limits = HarnessLimits;
    limits.maxMemoryBytes = uint64_t { 16 } << 16;
    auto handler = isoline::execution::FaultHandler::install(isoline::execution::FaultHandlerConfig {},
                                                             isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto const pageSize = isoline::platform::SystemVirtualMemory {}.pageSize();
    for (auto const& row: isoline::runtime::MemoryLayoutTable)
        for (auto const& program: contractPrograms())
        {
            INFO(row.name << ": " << program.name);
            auto explicitPolls = PollRecorder {};
            auto explicitInstance =
                compiled(program.wat, InstanceOptions { .limits = limits, .observer = &explicitPolls });
            auto const expected = explicitInstance->call(program.codeIndex, program.arguments);
            auto guardPolls = PollRecorder {};
            auto created = CompiledInstance::create(
                moduleOf(program.wat),
                isoline::execution::testing::guardConfig(
                    Deterministic, isoline::runtime::layoutOf(row.row, limits.maxMemoryBytes, pageSize)),
                InstanceOptions { .limits = limits, .observer = &guardPolls, .faultHandler = *handler });
            REQUIRE(created.has_value());
            auto& guarded = **created;
            CHECK(guarded.call(program.codeIndex, program.arguments) == expected);
            CHECK(guardPolls.sites() == explicitPolls.sites());
            CHECK(guarded.store().used(Limit::Steps) == explicitInstance->store().used(Limit::Steps));
            CHECK(guarded.store().chargedStackValues() == 0);
        }
}

TEST_CASE("Contract.atomicPollReachesTheObserverChargingNoStep")
{
    // Executed on the host's target: a loop whose every poll is rewritten into an Atomic one, the loop's back
    // edge in the register form (Pseudo::Poll) and the entry's in the stored form (Pseudo::PollStored). An
    // observed store lends no step, so each poll must still find the slow path, through which the observer
    // sees it; an unobserved one charges none of them, and at a countdown of 0 goes on rather than trapping
    // StepLimitExceeded (PollSiteTable's charge column, StepCharge::None).
    if (!hostRunsCompiledCode())
        SKIP("no compiled code runs on this host");
    auto const module = moduleOf("(module (func (param i32) (loop $l (br_if $l (local.tee 0 (i32.sub "
                                 "(local.get 0) (i32.const 1)))))))");
    // Every poll of the operations @p polls rewritten into an Atomic one.
    auto const rewritingPolls = [](std::initializer_list<Operation> polls) {
        return IrRewrite { [kinds = std::vector<Operation>(polls)](Function& function) {
            auto rewriter = isoline::compiler::intermediate::Builder { function };
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                if (std::ranges::contains(kinds, function.instruction(index).operation))
                    rewriter.replaceImmediates(
                        index, std::array { static_cast<uint64_t>(std::to_underlying(PollSite::Atomic)) });
        } };
    };
    auto const atomicPolls = rewritingPolls({ Operation::Poll, Operation::PollStored });
    auto const atomicBackEdges = rewritingPolls({ Operation::Poll });
    constexpr auto Iterations = uint32_t { 100 };
    auto const arguments = std::array { Value { I32 { .bits = Iterations } } };
    auto const config = hostConfig(ExecutionMode::Production, {});
    // What a run did: whether it returned, and the steps it used.
    struct Run
    {
        bool returned = false;
        uint64_t steps = 0;
    };
    auto const run = [&](IrRewrite const& rewrite, uint64_t maxSteps, PollCounter* observer) {
        auto options = InstanceOptions { .observer = observer };
        options.limits.maxSteps = maxSteps;
        auto created = CompiledInstance::create(module, config, std::move(options), rewrite);
        REQUIRE(created.has_value());
        auto outcome = Run {};
        outcome.returned = (*created)->call(0, arguments).has_value();
        outcome.steps = (*created)->store().used(Limit::Steps);
        return outcome;
    };
    auto const unlimited = std::numeric_limits<uint64_t>::max();

    auto observed = PollCounter {};
    REQUIRE(run(atomicPolls, unlimited, &observed).returned);
    // The entry's poll, then one per back edge.
    CHECK(observed.count(PollSite::Atomic) == Iterations);
    CHECK(observed.count(PollSite::LoopBackEdge) == 0);

    auto const plain = run({}, unlimited, nullptr);
    auto const atomic = run(atomicPolls, unlimited, nullptr);
    REQUIRE(plain.returned);
    REQUIRE(atomic.returned);
    CHECK(atomic.steps + Iterations == plain.steps);
    // A budget of exactly what the entry charges (instantiation takes one too): every back edge's Atomic poll
    // then meets a countdown of 0, and goes on.
    auto const entryOnly = run(atomicBackEdges, unlimited, nullptr);
    REQUIRE(entryOnly.returned);
    REQUIRE(entryOnly.steps >= 1);
    REQUIRE(entryOnly.steps < Iterations);
    auto const exact = run(atomicBackEdges, entryOnly.steps, nullptr);
    CHECK(exact.returned);
    CHECK(exact.steps == entryOnly.steps);
}

TEST_CASE("Contract.exhaustsAtTheSamePointAsTheReference")
{
    // Review Focus 1: every limit cuts off where the reference's does, ties included: a call refused for its
    // stack or its depth in the same poll that spends the last step.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    struct Row
    {
        std::string_view name;
        StoreLimits limits;
    };
    auto rows = std::vector<Row> {};
    auto const with = [](auto const& adjust) {
        auto limits = HarnessLimits;
        adjust(limits);
        return limits;
    };
    rows.push_back(
        { "maxStackValues 1'000", with([](StoreLimits& limits) { limits.maxStackValues = 1'000; }) });
    rows.push_back({ "maxSteps 777", with([](StoreLimits& limits) { limits.maxSteps = 777; }) });
    rows.push_back({ "depth 50", with([](StoreLimits& limits) { limits.maxCallDepth = 50; }) });
    // Ties: every step budget around where the stack and the depth run out.
    for (auto const steps: std::views::iota(uint64_t { 1 }, uint64_t { 160 }))
        rows.push_back({ "ties", with([steps](StoreLimits& limits) {
                             limits.maxSteps = steps;
                             limits.maxStackValues = 200;
                             limits.maxCallDepth = 45;
                         }) });
    for (auto const& row: rows)
    {
        INFO(row.name << " (steps " << row.limits.maxSteps << ")");
        checkAgainstTheReference(Countdown, 0, { i32(400) }, InstanceOptions { .limits = row.limits });
    }
}

TEST_CASE("Contract.depthSpansNestedInvocations")
{
    // maxCallDepth counts the Wasm frames of every invocation in progress: a recursion through a host import
    // that invokes the guest again ends at the reference's depth and step, not once per invocation.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Reentering = std::string_view { R"((module
  (import "host" "f" (func $reenter (param i32)))
  (func $f (param i32 i32)
    (if (local.get 1)
      (then (call $f (local.get 0) (i32.sub (local.get 1) (i32.const 1))))
      (else (call $reenter (local.get 0))))))
)" };
    // The host invokes $f (the store's function after the import) again, one nesting fewer.
    auto const reenter =
        [](HostContext& context, std::span<Value const> arguments, std::span<Value>) -> HostOutcome {
        auto const nestings = std::get<I32>(arguments[0]).bits;
        if (nestings == 0)
            return {};
        auto const& caller = context.store().moduleInstance(*context.callerInstance());
        auto const again = std::vector<Value> { i32(nestings - 1), i32(9) };
        return context.invoke(caller.functions[1], again, {});
    };
    auto limits = HarnessLimits;
    limits.maxCallDepth = 50;
    limits.maxNestedInvocations = 8;
    auto const options = InstanceOptions {
        .limits = limits,
        .imports = hostImport(isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} },
                              reenter)
    };
    auto const ran = isoline::runtime::testing::runOnSmallStack(std::size_t { 8 } << 20, [&] {
        auto const reference =
            runReference(moduleOf(Reentering), 0, std::vector { i32(10), i32(9) }, options);
        REQUIRE(trapOf(reference.outcome) == TrapCode::CallStackExhausted);
        auto instance = compiled(Reentering, options);
        auto const called = instance->call(0, std::vector { i32(10), i32(9) });
        CHECK(called == reference.outcome);
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
        CHECK(instance->store().chargedStackValues() == 0);
        // The depth given back: a shallow call runs again.
        CHECK(instance->call(0, std::vector { i32(0), i32(3) }).has_value());
    });
    REQUIRE(ran.has_value());
}

TEST_CASE("Contract.leafAtTheLimitsTrapsWhereTheReferenceDoes")
{
    // A leaf only checks its frame (FrameAccounting::CheckedOnly): it tests the call depth left for 0 rather
    // than charging it, and the stack values against its cost. Reached by call and by call_ref at the end of
    // a recursion, it traps CallStackExhausted at the reference's depth and stack values, one past each
    // limit, and runs where the reference does, at the same step.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Recursing = std::string_view { R"((module
  (type $leaf (func (param i32) (result i32)))
  (elem declare func $leaf)
  (func $leaf (type $leaf) (i32.add (local.get 0) (i32.const 1)))
  (func $direct (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $direct (i32.sub (local.get 0) (i32.const 1))))
      (else (call $leaf (local.get 0)))))
  (func $reference (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $reference (i32.sub (local.get 0) (i32.const 1))))
      (else (call_ref $leaf (local.get 0) (ref.func $leaf))))))
)" };
    constexpr auto Recursions = 6U;
    auto const module = moduleOf(Recursing);
    auto const arguments = std::vector { i32(Recursions) };
    // The depth the run needs (the recursion and the leaf), then the stack values it needs, found by the
    // reference: each limit swept across the boundary with the other ample.
    for (auto const function: { 1U, 2U })
    {
        auto const runWith = [&](isoline::runtime::StoreLimits const& limits) {
            auto const options = InstanceOptions { .limits = limits };
            auto const reference = runReference(module, function, arguments, options);
            auto instance = compiled(Recursing, options);
            auto const called = instance->call(function, arguments);
            CHECK(called == reference.outcome);
            CHECK(instance->store().used(Limit::Steps) == reference.steps);
            return reference.outcome.has_value();
        };
        for (auto const depth: std::views::iota(Recursions, Recursions + 4))
        {
            CAPTURE(function, depth);
            auto limits = HarnessLimits;
            limits.maxCallDepth = depth;
            CHECK(runWith(limits) == (depth >= Recursions + 2));
        }
        auto ran = std::vector<bool> {};
        for (auto const values: std::views::iota(uint64_t { 1 }, uint64_t { 128 }))
        {
            CAPTURE(function, values);
            auto limits = HarnessLimits;
            limits.maxStackValues = values;
            ran.push_back(runWith(limits));
        }
        // Some limit traps and a larger one runs: the sweep crossed the boundary.
        CHECK(std::ranges::contains(ran, false));
        CHECK(std::ranges::contains(ran, true));
    }
}

TEST_CASE("Contract.outerTrapAfterNestedTrap")
{
    // A → host → B traps deep in its frames; the host absorbs it and returns; A then traps itself. The outer
    // trap exit resets to A's own entry, and the depth and stack B's dropped frames held are given back.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Nesting = std::string_view { R"((module
  (import "host" "f" (func $nested))
  (func $a (call $nested) unreachable)
  (func $b (drop (call $deep (i32.const 6))))
  (func $deep (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (i32.sub (local.get 0) (i32.const 1))))
      (else (i32.div_u (i32.const 1) (local.get 0)))))
  (func $ok (result i32) (i32.const 7)))
)" };
    auto nestedTraps = std::make_shared<std::vector<std::optional<TrapCode>>>();
    auto const nested =
        [nestedTraps](HostContext& context, std::span<Value const>, std::span<Value>) -> HostOutcome {
        auto const& caller = context.store().moduleInstance(*context.callerInstance());
        auto const outcome = context.invoke(caller.functions[2], {}, {});
        nestedTraps->push_back(trapOf(outcome));
        return {};
    };
    auto const options = InstanceOptions { .imports = hostImport(isoline::binary::FuncType {}, nested) };
    auto const reference = runReference(moduleOf(Nesting), 0, {}, options);
    REQUIRE(trapOf(reference.outcome) == TrapCode::Unreachable);
    nestedTraps->clear();
    auto instance = compiled(Nesting, options);
    for ([[maybe_unused]] auto const attempt: { 1, 2 })
    {
        auto const called = instance->call(0, {});
        CHECK(trapOf(called) == TrapCode::Unreachable);
        CHECK(instance->store().chargedStackValues() == 0);
    }
    CHECK(*nestedTraps == std::vector<std::optional<TrapCode>>(2, TrapCode::IntegerDivideByZero));
    // One call's steps are the reference's, and the instance runs on.
    auto fresh = compiled(Nesting, options);
    CHECK(fresh->call(0, {}) == reference.outcome);
    CHECK(fresh->store().used(Limit::Steps) == reference.steps);
    CHECK(instance->call(3, {}) == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(7) } });
}

namespace
{

/// The frame rule of the host's backend, x86-64's where it has none: what a grant is computed from.
[[nodiscard]] isoline::compiler::machine::FrameRule hostRule() noexcept
{
    return isoline::execution::hostFrameRule().value_or(isoline::compiler::x86_64::X64FrameRule);
}

} // namespace

TEST_CASE("Contract.nativeStackBoundHolds")
{
    // Under a grant of requiredNativeStack() the static limits always fire first; under a small Production
    // grant the native limit does, and traps rather than crashes.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    SECTION("Deterministic, grant = requiredNativeStack: the reference's limit, at its step")
    {
        auto limits = HarnessLimits;
        limits.maxCallDepth = 3'000;
        limits.maxStackValues = uint64_t { 1 } << 16;
        auto const grant = isoline::execution::requiredNativeStack(
            hostRule(), limits, isoline::compiler::machine::WideValues::No);
        auto const options = InstanceOptions { .limits = limits, .nativeStackBytes = grant };
        auto const ran = isoline::runtime::testing::runOnSmallStack(
            static_cast<std::size_t>(grant) + (std::size_t { 2 } << 20),
            [&] { checkAgainstTheReference(Countdown, 0, { i32(10'000) }, options); });
        REQUIRE(ran.has_value());
    }
    SECTION("Production, a 64 KiB grant: CallStackExhausted, no crash")
    {
        auto limits = StoreLimits {};
        limits.maxNestedInvocations = 2;
        auto const options = InstanceOptions { .limits = limits, .nativeStackBytes = uint64_t { 64 } * 1024 };
        auto const ran = isoline::runtime::testing::runOnSmallStack(std::size_t { 1 } << 20, [&] {
            auto instance = compiled(Countdown, options, Production);
            CHECK(trapOf(instance->call(0, std::vector { i32(50'000) })) == TrapCode::CallStackExhausted);
            CHECK(instance->store().chargedStackValues() == 0);
            CHECK(instance->call(0, std::vector { i32(10) })
                  == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(10) } });
        });
        REQUIRE(ran.has_value());
    }
}

TEST_CASE("Contract.deterministicRefusesASmallGrant")
{
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto const required = isoline::execution::requiredNativeStack(
        hostRule(), HarnessLimits, isoline::compiler::machine::WideValues::No);
    if (!isoline::execution::hostFrameRule())
    {
        auto const created = CompiledExecutor::create(
            CompiledExecutorConfig { Deterministic, required }, HarnessLimits, bounds);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error() == ExecutorError::NoBackendForHost);
        return;
    }
    auto const small = CompiledExecutor::create(
        CompiledExecutorConfig { Deterministic, required - 1 }, HarnessLimits, bounds);
    REQUIRE_FALSE(small.has_value());
    CHECK(small.error() == ExecutorError::GrantBelowRequired);
    CHECK(CompiledExecutor::create(CompiledExecutorConfig { Deterministic, required }, HarnessLimits, bounds)
              .has_value());
    // Production promises no order between the native limit and the static ones.
    CHECK(CompiledExecutor::create(CompiledExecutorConfig { Production, 1 }, HarnessLimits, bounds)
              .has_value());
}

TEST_CASE("Contract.wideModuleNeedsTheWideGrant")
{
    // P5b Decision D5: a Deterministic executor granted the narrow figure runs scalar modules; a module that
    // involves a v128 needs the wide one, and is refused before anything of its instance is allocated. No
    // v128 compiles before the SIMD tasks, so the wide module is a scalar one's code marked wide: the
    // executor reads only the mark.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    using isoline::compiler::machine::WideValues;
    auto const narrow = isoline::execution::requiredNativeStack(hostRule(), HarnessLimits, WideValues::No);
    auto const wide = isoline::execution::requiredNativeStack(hostRule(), HarnessLimits, WideValues::Yes);
    REQUIRE(narrow < wide);
    constexpr auto Source =
        std::string_view { R"((module (memory 1) (table 1 funcref) (global (mut i32) (i32.const 1))
  (func (export "f") (result i32) (i32.const 7)))
)" };
    for (auto const mode: { Deterministic, Production })
    {
        INFO((mode == Deterministic ? "Deterministic" : "Production"));
        auto instance = compiled(Source, InstanceOptions { .nativeStackBytes = narrow }, mode);
        auto& store = instance->store();
        auto const validated = moduleOf(Source);
        auto scalar = isoline::execution::testing::compileModule(*validated, hostConfig(mode, {}));
        REQUIRE(scalar.has_value());
        REQUIRE((*scalar)->compiled().wideValues == WideValues::No);
        auto marked = std::make_shared<isoline::compiler::CompiledCode>((*scalar)->compiled());
        marked->wideValues = WideValues::Yes;
        auto const wideCode = isoline::execution::CompiledModuleCode::create(
            std::move(marked), isoline::execution::testing::systemCodeMemory(), nullptr, {});
        REQUIRE(wideCode.has_value());
        auto const instances = store.moduleInstanceCount();
        auto const memories = store.memoryCount();
        auto const tables = store.tableCount();
        auto const viaScalar =
            isoline::runtime::instantiate(store, instance->executor(), validated, *scalar, {});
        CHECK(viaScalar.has_value());
        auto const viaWide =
            isoline::runtime::instantiate(store, instance->executor(), validated, *wideCode, {});
        if (mode == Production)
        {
            // Production promises no order between the native limit and the static ones.
            CHECK(viaWide.has_value());
            continue;
        }
        REQUIRE_FALSE(viaWide.has_value());
        auto const* const refusal = std::get_if<isoline::runtime::NativeGrantBelowRequired>(&viaWide.error());
        REQUIRE(refusal != nullptr);
        CHECK(*refusal == isoline::runtime::NativeGrantBelowRequired { .required = wide, .granted = narrow });
        // Nothing of the refused instance is in the store: only the scalar one was added.
        CHECK(store.moduleInstanceCount() == instances + 1);
        CHECK(store.memoryCount() == memories + 1);
        CHECK(store.tableCount() == tables + 1);
        // The wide grant runs it.
        auto roomy = compiled(Source, InstanceOptions { .nativeStackBytes = wide }, mode);
        CHECK(isoline::runtime::instantiate(roomy->store(), roomy->executor(), validated, *wideCode, {})
                  .has_value());
    }
}

TEST_CASE("Contract.deterministicRefusesAThreadWithoutTheGrant")
{
    // An outermost Deterministic invocation on a thread with less than its grant left is refused before any
    // poll: otherwise the native limit could fire before a static one.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const grant = isoline::execution::requiredNativeStack(
        hostRule(), HarnessLimits, isoline::compiler::machine::WideValues::No);
    auto const tooLittle = BoundsBelowHere { grant / 2 };
    auto polls = PollCounter {};
    auto instance = compiled("(module (func))", InstanceOptions { .observer = &polls, .bounds = &tooLittle });
    CHECK(trapOf(instance->call(0, {})) == TrapCode::CallStackExhausted);
    CHECK(polls.count(PollSite::FunctionEntry) == 0);
    auto const enough = BoundsBelowHere { grant + (uint64_t { 256 } * 1024) };
    auto roomy = compiled("(module (func))", InstanceOptions { .bounds = &enough });
    CHECK(roomy->call(0, {}).has_value());
}

TEST_CASE("Contract.entryChecksTheNativeLimit")
{
    // Before the trampoline, an entry checks that the trampoline's saves, its adapter's area and the stub
    // reserve fit above the native limit: a wide signature's adapter would otherwise run past it before the
    // first prologue checks. Refused before any poll.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Values = std::size_t { 1'000 };
    auto const wide = "(module (func (param" + repeated("i64", Values) + ") (result" + repeated("i64", Values)
                      + ")" + repeated("(local.get 0)", Values) + ") (func))";
    auto const target = isoline::compiler::machine::createTarget(hostConfig(Production, {}).target);
    REQUIRE(target.has_value());
    auto const area = (*target)->entryAdapterAreaBytes(moduleOf(wide)->module().funcType(0));
    REQUIRE(area >= Values * 8);
    // Room for a narrow entry and the stub reserve twice over, not for the wide adapter's area.
    auto const room =
        (2 * isoline::execution::StubReserve) + isoline::execution::EntryOverheadBytes + (area / 2);
    auto const bounds = BoundsBelowHere { room };
    auto polls = PollCounter {};
    auto created = CompiledInstance::create(moduleOf(wide),
                                            hostConfig(Production, {}),
                                            InstanceOptions { .observer = &polls, .bounds = &bounds });
    REQUIRE(created.has_value());
    auto& instance = *created;
    auto const arguments = std::vector<Value>(Values, isoline::runtime::I64 { .bits = 1 });
    CHECK(trapOf(instance->call(0, arguments)) == TrapCode::CallStackExhausted);
    CHECK(polls.count(PollSite::FunctionEntry) == 0);
    CHECK(instance->store().budgetState() == isoline::runtime::BudgetState::Settled);
    CHECK(instance->call(1, {}).has_value());
    CHECK(polls.count(PollSite::FunctionEntry) == 1);
}

TEST_CASE("Contract.interruptStopsCompiledLoops", "[threading]")
{
    // Review Focus 4: an endless loop, a br_table loop and a recursion in a loop each stop within one poll of
    // an interrupt from another thread.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    struct Row
    {
        std::string_view name;
        std::string_view wat;
        ExecutionMode mode = Deterministic;
    };
    auto const rows = std::vector<Row> {
        { "(loop br 0)", "(module (func (loop $l (br $l))))" },
        { "br_table loop", "(module (func (local i32) (loop $l (br_table $l $l (local.get 0)))))" },
        { "self-recursion",
          R"((module (func $rec (param i32)
  (if (local.get 0) (then (call $rec (i32.sub (local.get 0) (i32.const 1))))))
  (func (loop $l (call $rec (i32.const 40)) (br $l)))))" },
        // #42 item 1: the back edge tests no flag, which the leaf's entry poll tests every iteration.
        { "a Production loop that always calls",
          "(module (func $leaf) (func (loop $l (call $leaf) (br $l))))",
          Production },
        // A chain of direct tail calls polls only at its callees' tail entries (arm64), whose flag test takes
        // D7's path once it is set: the caller's frame released, the callee entered at its poll.
        { "a chain of direct tail calls",
          R"((module
  (func $even (param i32) (result i32) (return_call $odd (i32.add (local.get 0) (i32.const 1))))
  (func $odd (param i32) (result i32) (local i64 i64) (return_call $even (i32.add (local.get 0) (i32.const 1))))
  (func (drop (call $even (i32.const 0))))))",
          Production },
        // Of equal frame costs: the tail entries the calls take (machine::TailEntryKind::Equal) leave the
        // frame counts be, and test the flag all the same.
        { "a chain of equal-cost direct tail calls",
          R"((module
  (func $even (param i32) (result i32) (local i64) (return_call $odd (i32.add (local.get 0) (i32.const 1))))
  (func $odd (param i32) (result i32) (local i64) (return_call $even (i32.add (local.get 0) (i32.const 1))))
  (func (drop (call $even (i32.const 0))))))",
          Production },
        // Through a table: each call enters its callee's Dispatched tail entry, which tests the flag too.
        { "a chain of dispatched tail calls",
          R"((module
  (type $h (func (param i32) (result i32)))
  (table 2 funcref)
  (elem (i32.const 0) func $even $odd)
  (func $even (param i32) (result i32)
    (return_call_indirect (type $h) (i32.add (local.get 0) (i32.const 1)) (i32.const 1)))
  (func $odd (param i32) (result i32) (local i64 i64)
    (return_call_indirect (type $h) (i32.add (local.get 0) (i32.const 1)) (i32.const 0)))
  (func (drop (call $even (i32.const 0))))))",
          Production },
        { "a Production loop that calls a leaf which loops",
          "(module (func $leaf (local i32) (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const "
          "1))))))"
          " (func (loop $l (call $leaf) (br $l))))",
          Production },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto limits = HarnessLimits;
        // A bound past which a missing poll ends the guest with another trap rather than a hang.
        limits.maxSteps = uint64_t { 4'000'000'000 };
        auto instance = compiled(row.wat, InstanceOptions { .limits = limits }, row.mode);
        auto const interrupter = instance->store().interrupter();
        auto const codeIndex = static_cast<uint32_t>(moduleOf(row.wat)->module().code.size() - 1);
        auto started = std::chrono::steady_clock::time_point {};
        auto thread = std::thread { [interrupter] {
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            interrupter->interrupt();
        } };
        started = std::chrono::steady_clock::now();
        auto const called = instance->call(codeIndex, {});
        auto const elapsed = std::chrono::steady_clock::now() - started;
        thread.join();
        CHECK(trapOf(called) == TrapCode::Interrupted);
        CHECK(elapsed < std::chrono::seconds { 1 });
    }
}

namespace
{

/// The doubleword at address 0 of memory 0 of @p instance: how many iterations a counting loop made.
[[nodiscard]] uint64_t iterationsOf(CompiledInstance& instance)
{
    auto& store = instance.store();
    auto const memory = store.moduleInstance(instance.context().moduleInstance).memories[0];
    auto iterations = uint64_t { 0 };
    std::memcpy(&iterations, store.memory(memory).bytes().data(), sizeof(iterations));
    return iterations;
}

/// An endless loop that counts its iterations at address 0.
constexpr auto CountingLoop = std::string_view { R"((module (memory 1)
  (func (local i64)
    (loop $l
      (local.set 0 (i64.add (local.get 0) (i64.const 1)))
      (i64.store (i32.const 0) (local.get 0))
      (br $l)))))" };

} // namespace

TEST_CASE("Contract.interruptedLoopChargesExactly", "[threading]")
{
    // A back edge's poll subtracts the interrupter's step word from the countdown, 1 or once interrupted all
    // ones, and its slow path gives back what it took: an interrupt at any point of a loop costs no step and
    // loses none. Of the iterations made, every one but the last took its back edge's step, and the entry
    // took one.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Unlimited = std::numeric_limits<uint64_t>::max();
    constexpr auto Middle = uint64_t { 1 } << 63;
    for (auto const mode: { Deterministic, Production })
        for (auto const maxSteps: { Unlimited, Unlimited - 1, Middle, Middle - 1 })
            for (auto const round: std::views::iota(0, 50))
            {
                CAPTURE(static_cast<int>(mode), maxSteps, round);
                auto limits = HarnessLimits;
                limits.maxSteps = maxSteps;
                auto instance = compiled(CountingLoop, InstanceOptions { .limits = limits }, mode);
                auto const interrupter = instance->store().interrupter();
                auto thread = std::thread { [interrupter, round] {
                    std::this_thread::sleep_for(std::chrono::microseconds { round * 7 });
                    interrupter->interrupt();
                } };
                auto const called = instance->call(0, {});
                thread.join();
                CHECK(trapOf(called) == TrapCode::Interrupted);
                CHECK(instance->store().used(Limit::Steps) == iterationsOf(*instance));
            }
}

TEST_CASE("Contract.anInterruptedPollStopsAtEveryCountdown")
{
    // The poll of a store interrupted already, at the countdowns about its test's edges. The highest equals
    // the interrupted step word: a test for a borrow alone would go on there, with a countdown of 0. The
    // entry's poll, which would stop the call first, is removed, so that the first back edge polls with the
    // whole budget. Each stops after one iteration and charges nothing, in the form that charges a step and
    // in the one that does not. The guest's loop ends by itself after a few iterations, so that a poll that
    // goes on fails the case: the form that charges nothing would go on for good.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Unlimited = std::numeric_limits<uint64_t>::max();
    constexpr auto Middle = uint64_t { 1 } << 63;
    constexpr auto EndingLoop = std::string_view { R"((module (memory 1)
  (func (local i64)
    (loop $l
      (local.set 0 (i64.add (local.get 0) (i64.const 1)))
      (i64.store (i32.const 0) (local.get 0))
      (br_if $l (i64.lt_u (local.get 0) (i64.const 8)))))))" };
    for (auto const site: { PollSite::LoopBackEdge, PollSite::Atomic })
    {
        auto const withoutEntryPoll = IrRewrite { [site](Function& function) {
            auto rewriter = isoline::compiler::intermediate::Builder { function };
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            {
                auto const operation = function.instruction(index).operation;
                if (operation == Operation::PollStored)
                    function.remove(index);
                else if (operation == Operation::Poll)
                    rewriter.replaceImmediates(
                        index, std::array { static_cast<uint64_t>(std::to_underlying(site)) });
            }
        } };
        for (auto const maxSteps:
             { Unlimited, Unlimited - 1, Middle, Middle - 1, uint64_t { 2 }, uint64_t { 1 } })
        {
            CAPTURE(std::to_underlying(site), maxSteps);
            auto options = InstanceOptions { .limits = HarnessLimits };
            options.limits.maxSteps = maxSteps;
            auto created = CompiledInstance::create(
                moduleOf(EndingLoop), hostConfig(Production, {}), std::move(options), withoutEntryPoll);
            REQUIRE(created.has_value());
            auto& instance = **created;
            instance.store().interrupter()->interrupt();
            CHECK(trapOf(instance.call(0, {})) == TrapCode::Interrupted);
            CHECK(iterationsOf(instance) == 1);
            CHECK(instance.store().used(Limit::Steps) == 0);
        }
    }
}

TEST_CASE("Contract.registerLoopTakesEveryStepLimit")
{
    // A loop that keeps its countdown in a register, under every limit about its length: the last step's,
    // whose poll takes the slow path and goes on, and the spent ones', which trap where the reference does.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module (func (param i32) (result i32) (local i32)
    (loop $l
      (local.set 1 (i32.add (local.get 1) (local.get 0)))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (local.get 1))))" };
    auto const arguments = std::vector { i32(12) };
    for (auto const mode: { Deterministic, Production })
        for (auto const maxSteps: std::views::iota(uint64_t { 1 }, uint64_t { 17 }))
        {
            CAPTURE(static_cast<int>(mode), maxSteps);
            auto limits = HarnessLimits;
            limits.maxSteps = maxSteps;
            auto const options = InstanceOptions { .limits = limits };
            auto const reference = runReference(moduleOf(Wat), 0, arguments, options);
            auto instance = compiled(Wat, options, mode);
            CHECK(instance->call(0, arguments) == reference.outcome);
            CHECK(instance->store().used(Limit::Steps) == reference.steps);
        }
}

TEST_CASE("Contract.productionLoopThatCallsChargesAsTheReference")
{
    // #42 item 1: a Production loop whose every iteration calls a defined function leaves the interrupt test
    // to the callee's entry poll, but still charges its back edge's step there: every step limit traps after
    // the same guest code as the reference, with the same steps; an observer, which an unobserved compile
    // may still be run under, sees every poll, since an observed store lends a countdown of 0.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module (memory 1)
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func (param i32) (result i32) (local i32)
    (loop $l
      (local.set 1 (call $leaf (local.get 1)))
      (i32.store (i32.const 0) (local.get 1))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (i32.load (i32.const 0)))))" };
    constexpr auto Iterations = 12;
    auto const arguments = std::vector { i32(Iterations) };
    SECTION("every step limit")
    {
        for (auto const maxSteps: std::views::iota(uint64_t { 1 }, uint64_t { (3 * Iterations) + 4 }))
        {
            INFO("maxSteps " << maxSteps);
            auto limits = HarnessLimits;
            limits.maxSteps = maxSteps;
            auto const options = InstanceOptions { .limits = limits };
            auto const reference = runReference(moduleOf(Wat), 1, arguments, options);
            auto instance = compiled(Wat, options, Production);
            CHECK(instance->call(1, arguments) == reference.outcome);
            CHECK(instance->store().used(Limit::Steps) == reference.steps);
            CHECK(instance->store().chargedStackValues() == 0);
        }
    }
    SECTION("an observer")
    {
        auto referencePolls = PollRecorder {};
        auto const reference =
            runReference(moduleOf(Wat), 1, arguments, InstanceOptions { .observer = &referencePolls });
        auto polls = PollRecorder {};
        auto instance = compiled(Wat, InstanceOptions { .observer = &polls }, Production);
        CHECK(instance->call(1, arguments) == reference.outcome);
        CHECK(polls.sites() == referencePolls.sites());
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
    }
}

TEST_CASE("Contract.directTailCallsChargeAsTheReference")
{
    // A direct return_call of the module leaves its frame's release to the callee's tail entry (arm64), which
    // releases it and charges the callee's frame as one where no poll would stop and the frame fits, and
    // otherwise takes D7's exact sequence. Every step limit (the countdown reaching 0 at a tail entry among
    // them), every stack-values limit (a callee whose frame borrows past the released one among them), both
    // modes: the outcome, the steps and the frames charged afterwards are the reference's. The chain passes
    // unequal costs ($small to $big), equal ones ($big to $equal) and a leaf callee, whose frame is only
    // checked ($leaf), under non-tail recursion that charged the frames below.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func $small (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 7))
      (else (return_call $big (i32.sub (local.get 0) (i32.const 1))))))
  (func $big (param i32) (result i32) (local i64 i64 i64 i64 i64 i64 i64 i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (return_call $leaf (i32.const 1)))
      (else (return_call $equal (i32.sub (local.get 0) (i32.const 1))))))
  (func $equal (param i32) (result i32) (local i64 i64 i64 i64 i64 i64 i64 i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (return_call $leaf (i32.const 2)))
      (else (return_call $small (i32.sub (local.get 0) (i32.const 1))))))
  (func $outer (param i32 i32) (result i32)
    (if (result i32) (i32.eqz (local.get 1)) (then (return_call $small (local.get 0)))
      (else (i32.add (call $outer (local.get 0) (i32.sub (local.get 1) (i32.const 1))) (i32.const 1))))))
)" };
    constexpr auto Outer = uint32_t { 4 };
    for (auto const mode: { Deterministic, Production })
        for (auto const chain: { 0, 1, 2, 3, 8, 9 })
        {
            CAPTURE(static_cast<int>(mode), chain);
            auto const arguments = std::vector { i32(chain), i32(3) };
            auto const unlimited = runReference(moduleOf(Wat), Outer, arguments);
            REQUIRE(unlimited.outcome.has_value());
            // Every step limit.
            {
                for (auto const maxSteps: std::views::iota(uint64_t { 1 }, unlimited.steps + 2))
                {
                    CAPTURE(maxSteps);
                    auto limits = HarnessLimits;
                    limits.maxSteps = maxSteps;
                    auto const options = InstanceOptions { .limits = limits };
                    auto const reference = runReference(moduleOf(Wat), Outer, arguments, options);
                    auto instance = compiled(Wat, options, mode);
                    CHECK(instance->call(Outer, arguments) == reference.outcome);
                    CHECK(instance->store().used(Limit::Steps) == reference.steps);
                    CHECK(instance->store().chargedStackValues() == 0);
                }
            }
            // Every stack-values limit.
            {
                for (auto const maxStackValues: std::views::iota(uint64_t { 1 }, uint64_t { 80 }))
                {
                    CAPTURE(maxStackValues);
                    auto limits = HarnessLimits;
                    limits.maxStackValues = maxStackValues;
                    auto const options = InstanceOptions { .limits = limits };
                    auto const reference = runReference(moduleOf(Wat), Outer, arguments, options);
                    auto instance = compiled(Wat, options, mode);
                    CHECK(instance->call(Outer, arguments) == reference.outcome);
                    CHECK(instance->store().used(Limit::Steps) == reference.steps);
                    CHECK(instance->store().chargedStackValues() == 0);
                    // The store runs on after a trap at a tail entry, its frames given back.
                    CHECK(instance->call(0, std::vector { i32(5) })
                          == runReference(moduleOf(Wat), 0, std::vector { i32(5) }, options).outcome);
                }
            }
        }
}

TEST_CASE("Contract.equalCostTailCallsChargeAsTheReference")
{
    // A direct return_call between functions of equal frame costs enters its callee's Equal tail entry
    // (arm64), which leaves the frame counts as they are where no poll would stop: release and charge of the
    // same cost cancel, and cannot borrow. A leaf callee of the same cost ($leaf, only checked) is given the
    // caller's frame back and checks its own. The chain mixes equal costs ($p and $q, $p and $leaf) with
    // unequal ones ($q to $big, charging; $big to $p, releasing), under non-tail recursion that charged the
    // frames below. Every step limit, every stack-values limit, both modes: the outcome, the steps and the
    // frames charged afterwards are the reference's, and the store runs on after a trap.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (func $leaf (param i32) (result i32) (local i64 i64) (i32.add (local.get 0) (i32.const 1)))
  (func $p (param i32) (result i32) (local i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (return_call $leaf (i32.const 1)))
      (else (return_call $q (i32.sub (local.get 0) (i32.const 1))))))
  (func $q (param i32) (result i32) (local i64)
    (if (result i32) (i32.eqz (i32.and (local.get 0) (i32.const 3))) (then (return_call $big (local.get 0)))
      (else (return_call $p (local.get 0)))))
  (func $big (param i32) (result i32) (local i64 i64 i64 i64 i64 i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 9))
      (else (return_call $p (i32.sub (local.get 0) (i32.const 1))))))
  (func $outer (param i32 i32) (result i32)
    (if (result i32) (i32.eqz (local.get 1)) (then (return_call $p (local.get 0)))
      (else (i32.add (call $outer (local.get 0) (i32.sub (local.get 1) (i32.const 1))) (i32.const 1))))))
)" };
    constexpr auto Outer = uint32_t { 4 };
    // The costs the chain means to pass: $leaf's, $p's and $q's equal, $big's more.
    auto const module = moduleOf(Wat);
    CAPTURE(module->frameCost(0), module->frameCost(1), module->frameCost(2), module->frameCost(3));
    REQUIRE(module->frameCost(0) == module->frameCost(1));
    REQUIRE(module->frameCost(1) == module->frameCost(2));
    REQUIRE(module->frameCost(3) > module->frameCost(2));
    for (auto const mode: { Deterministic, Production })
        for (auto const chain: { 0, 1, 2, 5, 9 })
        {
            CAPTURE(static_cast<int>(mode), chain);
            auto const arguments = std::vector { i32(chain), i32(3) };
            auto const unlimited = runReference(moduleOf(Wat), Outer, arguments);
            REQUIRE(unlimited.outcome.has_value());
            for (auto const maxSteps: std::views::iota(uint64_t { 1 }, unlimited.steps + 2))
            {
                CAPTURE(maxSteps);
                auto limits = HarnessLimits;
                limits.maxSteps = maxSteps;
                auto const options = InstanceOptions { .limits = limits };
                auto const reference = runReference(moduleOf(Wat), Outer, arguments, options);
                auto instance = compiled(Wat, options, mode);
                CHECK(instance->call(Outer, arguments) == reference.outcome);
                CHECK(instance->store().used(Limit::Steps) == reference.steps);
                CHECK(instance->store().chargedStackValues() == 0);
            }
            for (auto const maxStackValues: std::views::iota(uint64_t { 1 }, uint64_t { 60 }))
            {
                CAPTURE(maxStackValues);
                auto limits = HarnessLimits;
                limits.maxStackValues = maxStackValues;
                auto const options = InstanceOptions { .limits = limits };
                auto const reference = runReference(moduleOf(Wat), Outer, arguments, options);
                auto instance = compiled(Wat, options, mode);
                CHECK(instance->call(Outer, arguments) == reference.outcome);
                CHECK(instance->store().used(Limit::Steps) == reference.steps);
                CHECK(instance->store().chargedStackValues() == 0);
                CHECK(instance->call(0, std::vector { i32(5) })
                      == runReference(moduleOf(Wat), 0, std::vector { i32(5) }, options).outcome);
            }
        }
}

TEST_CASE("Contract.dispatchedTailCallsChargeAsTheReference")
{
    // A return_call_indirect or return_call_ref leaves its frame's release to its callee's Dispatched tail
    // entry (arm64), which the row's tailCode names: x15 the caller's cost, released there with the callee's
    // charge where no poll would stop and the frame fits, D7's exact sequence otherwise. The chain passes
    // unequal costs both ways ($small to $big, $big to $equal and back), equal ones ($equal to $equal through
    // the table), a leaf callee only checked ($leaf), and a return_call_ref ($big), under non-tail recursion
    // that charged the frames below. Every step limit, every stack-values limit, both modes: the outcome, the
    // steps and the frames charged afterwards are the reference's, and the store runs on after a trap.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (type $h (func (param i32) (result i32)))
  (table 4 funcref)
  (elem (i32.const 0) func $leaf $small $big $equal)
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func $small (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0))
      (then (return_call_indirect (type $h) (i32.const 7) (i32.const 0)))
      (else (return_call_indirect (type $h) (i32.sub (local.get 0) (i32.const 1)) (i32.const 2)))))
  (func $big (param i32) (result i32) (local i64 i64 i64 i64 i64 i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 9))
      (else (return_call_ref $h (i32.sub (local.get 0) (i32.const 1)) (ref.func $equal)))))
  (func $equal (param i32) (result i32) (local i64 i64 i64 i64 i64 i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 3))
      (else (if (result i32) (i32.and (local.get 0) (i32.const 1))
        (then (return_call_indirect (type $h) (i32.sub (local.get 0) (i32.const 1)) (i32.const 3)))
        (else (return_call_indirect (type $h) (i32.sub (local.get 0) (i32.const 1)) (i32.const 1)))))))
  (func $outer (param i32 i32) (result i32)
    (if (result i32) (i32.eqz (local.get 1))
      (then (return_call_indirect (type $h) (local.get 0) (i32.const 1)))
      (else (i32.add (call $outer (local.get 0) (i32.sub (local.get 1) (i32.const 1))) (i32.const 1))))))
)" };
    constexpr auto Outer = uint32_t { 4 };
    constexpr auto InstantiationSteps = uint64_t { 7 };
    for (auto const mode: { Deterministic, Production })
        for (auto const chain: { 0, 1, 2, 5, 9 })
        {
            CAPTURE(static_cast<int>(mode), chain);
            auto const arguments = std::vector { i32(chain), i32(3) };
            auto const unlimited = runReference(moduleOf(Wat), Outer, arguments);
            REQUIRE(unlimited.outcome.has_value());
            // From the first limit the instantiation of the table's segment fits within (its ref.funcs).
            for (auto const maxSteps: std::views::iota(InstantiationSteps, unlimited.steps + 2))
            {
                CAPTURE(maxSteps);
                auto limits = HarnessLimits;
                limits.maxSteps = maxSteps;
                auto const options = InstanceOptions { .limits = limits };
                auto const reference = runReference(moduleOf(Wat), Outer, arguments, options);
                auto instance = compiled(Wat, options, mode);
                CHECK(instance->call(Outer, arguments) == reference.outcome);
                CHECK(instance->store().used(Limit::Steps) == reference.steps);
                CHECK(instance->store().chargedStackValues() == 0);
            }
            for (auto const maxStackValues: std::views::iota(uint64_t { 1 }, uint64_t { 60 }))
            {
                CAPTURE(maxStackValues);
                auto limits = HarnessLimits;
                limits.maxStackValues = maxStackValues;
                auto const options = InstanceOptions { .limits = limits };
                auto const reference = runReference(moduleOf(Wat), Outer, arguments, options);
                auto instance = compiled(Wat, options, mode);
                CHECK(instance->call(Outer, arguments) == reference.outcome);
                CHECK(instance->store().used(Limit::Steps) == reference.steps);
                CHECK(instance->store().chargedStackValues() == 0);
                CHECK(instance->call(0, std::vector { i32(5) })
                      == runReference(moduleOf(Wat), 0, std::vector { i32(5) }, options).outcome);
            }
        }
}

TEST_CASE("Contract.anExceptionUnwindsThroughADispatchedEnteredFrame")
{
    // A callee entered at its Dispatched tail entry (through the table) throws: the unwinder walks its frame
    // to the catching caller, as the reference does, and every frame is given back.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (type $h (func (param i32) (result i32)))
  (tag $e (param i32))
  (table 1 funcref)
  (elem (i32.const 0) func $thrower)
  (func $thrower (param i32) (result i32) (local i64 i64) (throw $e (local.get 0)))
  (func $middle (param i32) (result i32)
    (return_call_indirect (type $h) (i32.add (local.get 0) (i32.const 1)) (i32.const 0)))
  (func (param i32) (result i32)
    (block $caught (result i32)
      (try_table (catch $e $caught) (return (call $middle (local.get 0))))
      (unreachable))))
)" };
    for (auto const mode: { Deterministic, Production })
    {
        CAPTURE(static_cast<int>(mode));
        auto const arguments = std::vector { i32(41) };
        auto const reference = runReference(moduleOf(Wat), 2, arguments);
        auto instance = compiled(Wat, {}, mode);
        CHECK(instance->call(2, arguments) == reference.outcome);
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("Contract.anExceptionUnwindsThroughAnEqualEnteredFrame")
{
    // A callee entered at its Equal tail entry (its caller's frame cost the same) throws: the unwinder walks
    // its frame to the catching caller, as the reference does, and every frame is given back.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (tag $e (param i32))
  (func $thrower (param i32) (result i32) (local i64 i64) (throw $e (local.get 0)))
  (func $middle (param i32) (result i32) (local i64)
    (return_call $thrower (i32.add (local.get 0) (i32.const 1))))
  (func (param i32) (result i32)
    (block $caught (result i32)
      (try_table (catch $e $caught) (return (call $middle (local.get 0))))
      (unreachable))))
)" };
    REQUIRE(moduleOf(Wat)->frameCost(0) == moduleOf(Wat)->frameCost(1));
    for (auto const mode: { Deterministic, Production })
    {
        CAPTURE(static_cast<int>(mode));
        auto const arguments = std::vector { i32(41) };
        auto const reference = runReference(moduleOf(Wat), 2, arguments);
        auto instance = compiled(Wat, {}, mode);
        CHECK(instance->call(2, arguments) == reference.outcome);
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("Contract.aTailCallHandsItsCountdownOverAsTheReferenceCounts")
{
    // A direct return_call of the module hands its step countdown to the callee's tail entry in x14 (arm64),
    // which takes it from there rather than loading it back; the execution state holds it all the same. The
    // countdown handed over is the one each caller has live: its entry's ($direct, past a branch), a loop's
    // polls' ($loop, its loop's merge passed: the stored one), the one a trap site in a loop's body stored
    // ($inLoop), a reload after a call ($afterCall), and, past a merge, the stored one ($merged). Every
    // step limit (the countdown reaching 0 at each tail entry, in each body's polls and at each callee's
    // entry among them), both modes: the outcome, the steps and the frames charged afterwards are the
    // reference's.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))
  (func $direct (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 7))
      (else (return_call $loop (local.get 0)))))
  (func $loop (param i32) (result i32) (local i32 i64 i64)
    (local.set 1 (i32.add (local.get 0) (i32.const 1)))
    (loop $again
      (br_if $again (local.tee 1 (i32.sub (local.get 1) (i32.const 1)))))
    (return_call $inLoop (local.get 0)))
  (func $inLoop (param i32) (result i32) (local i32 i32)
    (local.set 1 (i32.const 3))
    (loop $again
      (local.set 1 (i32.sub (local.get 1) (i32.const 1)))
      (local.set 2 (i32.div_u (i32.const 100) (i32.add (local.get 1) (i32.const 1))))
      (if (i32.eqz (local.get 1))
        (then (return_call $afterCall (i32.add (local.get 0) (i32.sub (local.get 2) (i32.const 100))))))
      (br $again))
    (unreachable))
  (func $afterCall (param i32) (result i32)
    (return_call $merged (i32.sub (call $leaf (local.get 0)) (i32.const 1))))
  (func $merged (param i32) (result i32) (local i32 i64 i64 i64 i64)
    (local.set 1 (if (result i32) (i32.and (local.get 0) (i32.const 1))
      (then (i32.add (local.get 0) (i32.const 0))) (else (i32.or (local.get 0) (i32.const 0)))))
    (return_call $direct (i32.sub (local.get 1) (i32.const 1)))))
)" };
    constexpr auto Direct = uint32_t { 1 };
    for (auto const mode: { Deterministic, Production })
        for (auto const chain: { 0, 1, 2, 3 })
        {
            CAPTURE(static_cast<int>(mode), chain);
            auto const arguments = std::vector { i32(chain) };
            auto const unlimited = runReference(moduleOf(Wat), Direct, arguments);
            REQUIRE(unlimited.outcome.has_value());
            for (auto const maxSteps: std::views::iota(uint64_t { 1 }, unlimited.steps + 2))
            {
                CAPTURE(maxSteps);
                auto limits = HarnessLimits;
                limits.maxSteps = maxSteps;
                auto const options = InstanceOptions { .limits = limits };
                auto const reference = runReference(moduleOf(Wat), Direct, arguments, options);
                auto instance = compiled(Wat, options, mode);
                CHECK(instance->call(Direct, arguments) == reference.outcome);
                CHECK(instance->store().used(Limit::Steps) == reference.steps);
                CHECK(instance->store().chargedStackValues() == 0);
            }
        }
}

TEST_CASE("Contract.aLeafCallKeepsTheCountdownAsTheReferenceCounts")
{
    // #42: a callee that charges only its entry's step leaves its caller's countdown one less without a
    // reload, and 0 where an observed store lends none. Every step limit (the countdown reaching 0 at each
    // leaf's entry and at each back edge), both modes: the outcome, the steps and the frames charged are the
    // reference's; observed, so are the poll sites.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (memory 1)
  (func $empty)
  (func $store (param i32) (result i32)
    (i32.store (i32.const 16) (local.get 0))
    (if (result i32) (i32.and (local.get 0) (i32.const 1))
      (then (i32.load (i32.const 16))) (else (i32.const 2))))
  (func $loop (param i32) (result i32) (local i32)
    (loop $again
      (call $empty)
      (local.set 1 (i32.add (local.get 1) (call $store (local.get 0))))
      (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (i32.add (local.get 1) (i32.load (i32.const 16)))))
)" };
    constexpr auto Loop = uint32_t { 2 };
    auto const arguments = std::vector { i32(3) };
    auto const unlimited = runReference(moduleOf(Wat), Loop, arguments);
    REQUIRE(unlimited.outcome.has_value());
    for (auto const mode: { Deterministic, Production })
        for (auto const maxSteps: std::views::iota(uint64_t { 1 }, unlimited.steps + 2))
        {
            CAPTURE(static_cast<int>(mode), maxSteps);
            auto limits = HarnessLimits;
            limits.maxSteps = maxSteps;
            auto const options = InstanceOptions { .limits = limits };
            auto const reference = runReference(moduleOf(Wat), Loop, arguments, options);
            auto instance = compiled(Wat, options, mode);
            CHECK(instance->call(Loop, arguments) == reference.outcome);
            CHECK(instance->store().used(Limit::Steps) == reference.steps);
            CHECK(instance->store().chargedStackValues() == 0);
        }
    auto referencePolls = PollRecorder {};
    auto const reference =
        runReference(moduleOf(Wat), Loop, arguments, InstanceOptions { .observer = &referencePolls });
    auto polls = PollRecorder {};
    auto instance = compiled(Wat, InstanceOptions { .observer = &polls });
    CHECK(instance->call(Loop, arguments) == reference.outcome);
    CHECK(polls.sites() == referencePolls.sites());
    CHECK(instance->store().used(Limit::Steps) == reference.steps);
}

TEST_CASE("Contract.aTailEnteredFrameExhaustsTheNativeStackCleanly")
{
    // The native stack check of a callee entered at its tail entry runs as at its entry: under a small
    // Production grant, deep non-tail recursion whose every level tail-calls a function of a larger frame
    // traps CallStackExhausted once the grant is spent, rather than crashing, and the store's frames are all
    // given back.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (func $wide (param i32) (result i32)
    (local i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 0))
      (else (i32.add (call $down (i32.sub (local.get 0) (i32.const 1))) (i32.const 1)))))
  (func $down (param i32) (result i32) (return_call $wide (local.get 0))))
)" };
    auto limits = StoreLimits {};
    limits.maxNestedInvocations = 2;
    auto const options = InstanceOptions { .limits = limits, .nativeStackBytes = uint64_t { 64 } * 1024 };
    auto const ran = isoline::runtime::testing::runOnSmallStack(std::size_t { 1 } << 20, [&] {
        auto instance = compiled(Wat, options, Production);
        CHECK(trapOf(instance->call(1, std::vector { i32(50'000) })) == TrapCode::CallStackExhausted);
        CHECK(instance->store().chargedStackValues() == 0);
        CHECK(instance->call(1, std::vector { i32(10) })
              == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(10) } });
    });
    REQUIRE(ran.has_value());
}

TEST_CASE("Contract.anExceptionUnwindsThroughATailEnteredFrame")
{
    // A callee entered at its tail entry throws: the unwinder walks its frame (built by the same prologue as
    // an entry's) to the catching caller, as the reference does, and every frame is given back.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { R"((module
  (tag $e (param i32))
  (func $thrower (param i32) (result i32) (local i64 i64 i64) (throw $e (local.get 0)))
  (func $middle (param i32) (result i32) (return_call $thrower (i32.add (local.get 0) (i32.const 1))))
  (func (param i32) (result i32)
    (block $caught (result i32)
      (try_table (catch $e $caught) (return (call $middle (local.get 0))))
      (unreachable))))
)" };
    for (auto const mode: { Deterministic, Production })
    {
        CAPTURE(static_cast<int>(mode));
        auto const arguments = std::vector { i32(41) };
        auto const reference = runReference(moduleOf(Wat), 2, arguments);
        auto instance = compiled(Wat, {}, mode);
        CHECK(instance->call(2, arguments) == reference.outcome);
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("Contract.aCoveredBackEdgeAtZeroReportsAPendingInterrupt")
{
    // #42 item 1: a covered back edge tests no flag on its fast path, but where its countdown reaches 0 its
    // slow path polls the store in full, which checks the interrupt before the step charge. Every entry poll
    // is removed from the IR, so that nothing but the covered back edges polls: a store interrupted before
    // the call runs the loop until its budget is spent at such an edge, and that edge reports Interrupted,
    // not StepLimitExceeded, as a poll that tests the interrupt would.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Wat = std::string_view { "(module (func $f) (func (loop $l (call $f) (br $l))))" };
    auto const withoutEntryPolls = IrRewrite { [](Function& function) {
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            if (function.instruction(index).operation == Operation::PollStored)
                function.remove(index);
    } };
    for (auto const interruption: { isoline::execution::testing::Interruption::None,
                                    isoline::execution::testing::Interruption::Pending })
    {
        auto options = InstanceOptions { .interruption = interruption };
        options.limits.maxSteps = 10;
        auto created = CompiledInstance::create(
            moduleOf(Wat), hostConfig(Production, {}), std::move(options), withoutEntryPolls);
        REQUIRE(created.has_value());
        auto const pending = interruption == isoline::execution::testing::Interruption::Pending;
        CHECK(trapOf((*created)->call(1, {}))
              == (pending ? TrapCode::Interrupted : TrapCode::StepLimitExceeded));
    }
}

TEST_CASE("Contract.growthOutsideTheExecutorIsSeen")
{
    // Review Focus 3: a memory grown by Store::growMemory between two compiled calls, or by another instance,
    // is seen by the next access: the new page reads, one past it traps.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Reader = std::string_view { R"((module (memory (export "m") 1)
  (func (param i32) (result i32) (i32.load (local.get 0))))
)" };
    constexpr auto Grower = std::string_view { R"((module (import "a" "m" (memory 1))
  (func (param i32) (result i32) (memory.grow (local.get 0))))
)" };
    auto instance = compiled(Reader);
    auto& store = instance->store();
    auto const memory = store.moduleInstance(instance->context().moduleInstance).memories[0];
    auto const page = uint32_t { 65'536 };
    CHECK(trapOf(instance->call(0, std::vector { i32(page) })) == TrapCode::OutOfBoundsMemoryAccess);
    SECTION("by Store::growMemory")
    {
        REQUIRE(store.growMemory(memory, 1).has_value());
        store.memory(memory).bytes()[page] = std::byte { 9 };
        CHECK(instance->call(0, std::vector { i32(page) })
              == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(9) } });
        CHECK(trapOf(instance->call(0, std::vector { i32((2 * page) - 3) }))
              == TrapCode::OutOfBoundsMemoryAccess);
    }
    SECTION("by another instance")
    {
        auto const code =
            isoline::execution::testing::compileModule(*moduleOf(Grower), hostConfig(Deterministic, {}));
        REQUIRE(code.has_value());
        auto const imports =
            std::vector { ExternValue { .kind = isoline::binary::ExternKind::Memory, .address = memory } };
        auto const other =
            isoline::runtime::instantiate(store, instance->executor(), moduleOf(Grower), *code, imports);
        REQUIRE(other.has_value());
        auto results = std::vector<Value>(1);
        auto const grown = isoline::runtime::invokeChecked(store,
                                                           instance->executor(),
                                                           store.moduleInstance(*other).functions[0],
                                                           std::vector { i32(2) },
                                                           results);
        REQUIRE(grown.outcome.has_value());
        CHECK(results[0] == i32(1));
        CHECK(instance->call(0, std::vector { i32((3 * page) - 4) })
              == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(0) } });
        CHECK(trapOf(instance->call(0, std::vector { i32((3 * page) - 3) }))
              == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("Contract.sharedSlotIsTheMemorysView", "[threading]")
{
    // M8: a shared memory's InstanceContext slot is the view its SharedLinearMemory embeds, the one view
    // every store sharing it points at (prepareInstance()), and compiled code reaches the memory through it:
    // a grow and a store made on the memory itself, past the instance, are what its next calls see.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Shared = std::string_view { R"((module (memory (export "m") 1 4 shared)
  (func (param i32) (result i32) (i32.atomic.load (local.get 0)))
  (func (result i32) (memory.size)))
)" };
    auto created = CompiledInstance::create(moduleOf(Shared), hostConfig(Deterministic, {}));
    REQUIRE(created.has_value());
    auto& instance = *created;
    auto& store = instance->store();
    auto const address = store.moduleInstance(instance->context().moduleInstance).memories[0];
    auto const& shared = store.memory(address).shared();
    REQUIRE(shared != nullptr);
    CHECK(instance->context().memory0 == &shared->view());
    CHECK(instance->context().memories[0] == &shared->view());

    auto const page = uint32_t { 65'536 };
    CHECK(trapOf(instance->call(0, std::vector { i32(page) })) == TrapCode::OutOfBoundsMemoryAccess);
    REQUIRE(shared->grow(1).has_value());
    isoline::runtime::AtomicCell::store<std::memory_order_seq_cst, uint32_t>(shared->base() + page, 42);
    CHECK(instance->call(1, {}) == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(2) } });
    CHECK(instance->call(0, std::vector { i32(page) })
          == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(42) } });
}

TEST_CASE("Contract.growSeenAfterASpinLoop", "[threading]")
{
    // Memory 0's bound is loaded where a plain access needs it after an atomic, not after every atomic (D4):
    // an agent spinning on a flag, its bound cached by a plain load before the loop, reads past the length it
    // started with once another thread grew the memory, wrote there and then set the flag. The atomic that
    // saw the flag synchronizes with that store, so the grow is visible to the access after the loop, which
    // must check against a bound loaded after it. The agent's plain store at 4 tells this thread its bound is
    // cached; only then does it grow, so the bound the agent started with is the old one.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Spin = std::string_view { R"((module (memory 1 4 shared)
  (func (param i32) (result i32)
    (drop (i32.load (i32.const 8)))
    (i32.store (i32.const 4) (i32.const 1))
    (loop $spin (br_if $spin (i32.eqz (i32.atomic.load (i32.const 0)))))
    (i32.load (local.get 0))))
)" };
    auto created = CompiledInstance::create(moduleOf(Spin), hostConfig(Production, {}));
    REQUIRE(created.has_value());
    auto& instance = *created;
    auto& store = instance->store();
    auto const address = store.moduleInstance(instance->context().moduleInstance).memories[0];
    auto const& shared = store.memory(address).shared();
    REQUIRE(shared != nullptr);
    auto const page = uint32_t { 65'536 };
    auto result = std::expected<std::vector<Value>, Abrupt> {};
    auto agent = std::thread { [&] { result = instance->call(0, std::vector { i32(page + 4) }); } };
    while (isoline::runtime::AtomicCell::load<std::memory_order_seq_cst, uint32_t>(shared->base() + 4) == 0)
        std::this_thread::yield();
    REQUIRE(shared->grow(1).has_value());
    isoline::runtime::AtomicCell::store<std::memory_order_seq_cst, uint32_t>(shared->base() + page + 4, 42);
    isoline::runtime::AtomicCell::store<std::memory_order_seq_cst, uint32_t>(shared->base(), 1);
    agent.join();
    CHECK(result == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(42) } });
}

TEST_CASE("Contract.sharedBoundAfterBranchesOnAnAtomic")
{
    // Branches on an atomic's result, whose edges each load the bound the atomic marked stale: a switch to
    // two blocks, and an unlikely br_if, whose edge is a cold block of its own. Each path's plain access
    // checks against a bound its own path loaded: it reads in bounds and traps one byte past them.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Switch = std::string_view { R"((module (memory 1 1 shared) (data (i32.const 4) "\07")
  (func (param i32 i32) (result i32)
    (i32.atomic.store (i32.const 0) (local.get 0))
    (block $b1
      (block $b0
        (br_table $b0 $b1 (i32.atomic.load (i32.const 0))))
      (return (i32.add (i32.const 10) (i32.load8_u (local.get 1)))))
    (i32.add (i32.const 20) (i32.load8_u (local.get 1)))))
)" };
    constexpr auto ColdBranch = std::string_view { R"((module (memory 1 1 shared) (data (i32.const 4) "\07")
  (func (param i32 i32) (result i32)
    (i32.atomic.store (i32.const 0) (local.get 0))
    (block $b
      (@metadata.code.branch_hint "\00")
      (br_if $b (i32.atomic.load (i32.const 0)))
      (return (i32.add (i32.const 10) (i32.load8_u (local.get 1)))))
    (i32.add (i32.const 20) (i32.load8_u (local.get 1)))))
)" };
    auto const page = uint32_t { 65'536 };
    for (auto const wat: { Switch, ColdBranch })
    {
        INFO(wat);
        auto const instance = compiled(wat, {}, Production);
        CHECK(instance->call(0, std::vector { i32(0), i32(4) })
              == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(17) } });
        CHECK(instance->call(0, std::vector { i32(1), i32(4) })
              == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(27) } });
        CHECK(instance->call(0, std::vector { i32(5), i32(page - 1) })
              == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(20) } });
        CHECK(trapOf(instance->call(0, std::vector { i32(0), i32(page) }))
              == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(trapOf(instance->call(0, std::vector { i32(1), i32(page) }))
              == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("Contract.atomicsOfEveryMemoryShape")
{
    // An atomic on a memory64 whose static offset puts its end past 2^64 - 1 traps whatever its index; an
    // unshared memory's atomics are its plain loads and stores; and an atomic on a shared memory reloads the
    // shared bounds only, an unshared memory's kept.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Shapes = std::string_view { R"((module
  (memory $shared 1 1 shared)
  (memory $unshared 1)
  (memory $wide i64 1)
  (func (param i64) (result i32) (i32.atomic.load $wide offset=0xfffffffffffffffc (local.get 0)))
  (func (param i32) (result i32) (i32.atomic.rmw.add $unshared (local.get 0) (i32.const 5)))
  (func (param i32) (result i32)
    (i32.add (i32.load $unshared (local.get 0))
             (i32.add (i32.atomic.rmw.add $shared (local.get 0) (i32.const 3))
                      (i32.load $unshared (local.get 0))))))
)" };
    auto created = CompiledInstance::create(moduleOf(Shapes), hostConfig(Deterministic, {}));
    REQUIRE(created.has_value());
    auto& instance = *created;
    CHECK(trapOf(instance->call(0, std::vector { Value { isoline::runtime::I64 { .bits = 0 } } }))
          == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(instance->call(1, std::vector { i32(8) })
          == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(0) } });
    CHECK(instance->call(1, std::vector { i32(8) })
          == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(5) } });
    CHECK(instance->call(2, std::vector { i32(8) })
          == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(20) } });
    CHECK(instance->call(2, std::vector { i32(8) })
          == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(23) } });
}

namespace
{

/// How many times a forced tier's copy ran: the proof that compiled code reached it.
std::size_t forcedTierCalls = 0;

/// ExecutionState::sharedCopyBytes at @p Tier instead of the host's: the kernel compiled code calls.
template <isoline::runtime::SharedBulkTier Tier>
void sharedCopyAt(std::byte* to, std::byte const* from, uint64_t count) noexcept
{
    ++forcedTierCalls;
    isoline::runtime::sharedCopyKernel(Tier, to, from, count);
}

/// ExecutionState::sharedFillBytes and fillBytes at @p Tier instead of the host's: the fill compiled code
/// calls.
template <isoline::runtime::SharedBulkTier Tier>
void sharedFillAt(std::byte* to, uint8_t value, uint64_t count) noexcept
{
    ++forcedTierCalls;
    isoline::runtime::sharedFillKernel(Tier, to, value, count);
}

/// Each tier's forced entries.
struct ForcedTier
{
    isoline::runtime::SharedBulkTier tier;
    decltype(isoline::compiler::ExecutionState::sharedCopyBytes) entry;
    decltype(isoline::compiler::ExecutionState::sharedFillBytes) fill;
};

constexpr auto ForcedTiers = std::to_array<ForcedTier>({
    { isoline::runtime::SharedBulkTier::Baseline,
      &sharedCopyAt<isoline::runtime::SharedBulkTier::Baseline>,
      &sharedFillAt<isoline::runtime::SharedBulkTier::Baseline> },
    { isoline::runtime::SharedBulkTier::Wide,
      &sharedCopyAt<isoline::runtime::SharedBulkTier::Wide>,
      &sharedFillAt<isoline::runtime::SharedBulkTier::Wide> },
    { isoline::runtime::SharedBulkTier::Evex256,
      &sharedCopyAt<isoline::runtime::SharedBulkTier::Evex256>,
      &sharedFillAt<isoline::runtime::SharedBulkTier::Evex256> },
    { isoline::runtime::SharedBulkTier::Evex512,
      &sharedCopyAt<isoline::runtime::SharedBulkTier::Evex512>,
      &sharedFillAt<isoline::runtime::SharedBulkTier::Evex512> },
});

/// The rows of ForcedTiers whose tier this build's kernels have and the host runs; a tier the host cannot run
/// is named (WARN) and left out.
[[nodiscard]] std::vector<ForcedTier> runnableForcedTiers()
{
    auto const host = isoline::execution::HostCpuFeatureProbe {}.features();
    auto const tiers = isoline::runtime::sharedBulkTiers();
    auto runnable = std::vector<ForcedTier> {};
    for (auto const& candidate: ForcedTiers)
    {
        auto const row = std::ranges::find(tiers, candidate.tier, &isoline::runtime::SharedBulkTierRow::tier);
        if (row == tiers.end())
            continue;
        if (!host.containsAll(row->needs))
        {
            WARN(std::format("tier {} left out: this host lacks some of its features",
                             std::to_underlying(candidate.tier)));
            continue;
        }
        runnable.push_back(candidate);
    }
    return runnable;
}

} // namespace

TEST_CASE("Contract.sharedCopyMatchesMemmove")
{
    // A shared memory.copy in compiled code, executed (D5, D14): every length to 160 and past each vector
    // width, the one-granule fast path's last (BulkPollBytes) and the out-of-line path's first, both overlap
    // directions at distances below, at and above each width a kernel steps by, apart, and from several
    // alignments; each against memmove on a mirror of the memory, the bytes around the ranges included. At
    // each tier of this build's kernel the host runs: the fast path's kernel call is pointed at the tier (the
    // rest, the out-of-line path's, at the host's), and a tier the host cannot run is named and left out.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Shared = std::string_view { R"((module (memory 5 5 shared)
  (func (param i32 i32 i32) (memory.copy (local.get 0) (local.get 1) (local.get 2))))
)" };
    auto const mode = GENERATE(Production, Deterministic);
    auto const forced = GENERATE(from_range(runnableForcedTiers()));
    CAPTURE(std::to_underlying(forced.tier));
    auto created = CompiledInstance::create(moduleOf(Shared), hostConfig(mode, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    auto& store = instance.store();
    isoline::execution::testing::ExecutorInternals::state(instance.executor(), store).sharedCopyBytes =
        forced.entry;
    forcedTierCalls = 0;
    auto const address = store.moduleInstance(instance.context().moduleInstance).memories[0];
    auto const& shared = store.memory(address).shared();
    REQUIRE(shared != nullptr);
    // One test thread and no agent: the bytes are read and written directly.
    auto const memory = std::span { shared->base(), shared->sizeBytes() };
    auto mirror = std::vector<std::byte>(memory.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, mirror.size()))
        mirror[index] = static_cast<std::byte>(((index * 37U) + (index >> 8U) + 11U) & 0xFFU);
    std::ranges::copy(mirror, memory.begin());

    constexpr auto Margin = int64_t { 256 };
    auto lengths = std::vector<int64_t> {};
    for (auto const length: std::views::iota(int64_t { 0 }, int64_t { 161 }))
        lengths.push_back(length);
    for (auto const length: { 255, 256, 257, 1023, 1024, 1025, 4103, 49'152 })
        lengths.push_back(length);
    constexpr auto Granule = static_cast<int64_t>(isoline::runtime::BulkPollBytes);
    auto const longLengths = std::to_array<int64_t>({ Granule - 1, Granule, Granule + 1, 70'001 });
    auto distances = std::vector<int64_t> { 0, 1024, -1024, 80'000, -80'000 };
    for (auto const width: { 1, 2, 4, 8, 16, 32, 64, 128 })
        for (auto const distance: { width - 1, width, width + 1 })
            if (distance != 0)
            {
                distances.push_back(distance);
                distances.push_back(-distance);
            }
    auto const base = int64_t { 4096 } + 90'000;
    auto cases = std::size_t { 0 };
    auto const check = [&](int64_t destination, int64_t source, int64_t length) {
        REQUIRE(instance
                    .call(0,
                          std::vector { i32(static_cast<uint32_t>(destination)),
                                        i32(static_cast<uint32_t>(source)),
                                        i32(static_cast<uint32_t>(length)) })
                    .has_value());
        std::memmove(mirror.data() + destination, mirror.data() + source, static_cast<std::size_t>(length));
        auto const first = std::max<int64_t>(0, std::min(destination, source) - Margin);
        auto const last =
            std::min(static_cast<int64_t>(memory.size()), std::max(destination, source) + length + Margin);
        auto const window = [&](auto const& range) {
            return std::span { range }.subspan(static_cast<std::size_t>(first),
                                               static_cast<std::size_t>(last - first));
        };
        if (!std::ranges::equal(window(memory), window(mirror)))
            FAIL(std::format("destination {}, source {}, {} bytes", destination, source, length));
        ++cases;
    };
    // At the host's tier every copy; at another, only those that reach the kernel (a backward overlap), as
    // the rest never call it.
    auto const everyCopy = forced.tier == isoline::runtime::hostSharedBulkTier();
    auto const checkAtTier = [&](int64_t destination, int64_t source, int64_t length) {
        if (everyCopy || (destination > source && destination - source < length))
            check(destination, source, length);
    };
    for (auto const alignment: { 0, 1, 3, 8 })
        for (auto const distance: distances)
        {
            for (auto const length: lengths)
                checkAtTier(base + alignment + distance, base + alignment, length);
            if (alignment == 0 || alignment == 3)
                for (auto const length: longLengths)
                    checkAtTier(base + alignment + distance, base + alignment, length);
        }
    INFO(cases << " copies");
    // x86-64's backward one-granule copies reached the forced tier (arm64's fast path calls no kernel).
    if (isoline::HostArchitecture == isoline::compiler::machine::Architecture::X64)
        CHECK(forcedTierCalls > 0);
}

TEST_CASE("Contract.memoryFillMatchesMemset")
{
    // memory.fill in compiled code, executed, on a shared and on an unshared memory, at each tier the host
    // runs (x86-64's fast path calls the fill directly; any other fill, and arm64's, the stub): every length
    // to 300 and past the granule, at each alignment mod 64 for the short ones, against memset on a mirror,
    // the bytes around the range included.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const memoryType =
        GENERATE(std::string_view { "(memory 3 3 shared)" }, std::string_view { "(memory 3)" });
    CAPTURE(memoryType);
    auto const text = std::format(
        "(module {} (func (param i32 i32 i32) (memory.fill (local.get 0) (local.get 1) (local.get 2))))",
        memoryType);
    auto const mode = GENERATE(Production, Deterministic);
    auto const forced = GENERATE(from_range(runnableForcedTiers()));
    CAPTURE(std::to_underlying(forced.tier));
    auto created = CompiledInstance::create(moduleOf(text), hostConfig(mode, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    auto& store = instance.store();
    // The fast path's fill pointed at the tier, for either memory (the out-of-line path's stays the host's).
    auto& state = isoline::execution::testing::ExecutorInternals::state(instance.executor(), store);
    state.sharedFillBytes = forced.fill;
    state.fillBytes = forced.fill;
    forcedTierCalls = 0;
    auto const address = store.moduleInstance(instance.context().moduleInstance).memories[0];
    auto& memoryInstance = store.memory(address);
    auto const memory =
        memoryInstance.shared() != nullptr
            ? std::span { memoryInstance.shared()->base(), memoryInstance.shared()->sizeBytes() }
            : memoryInstance.bytes();
    auto mirror = std::vector<std::byte>(memory.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, mirror.size()))
        mirror[index] = static_cast<std::byte>(((index * 37U) + (index >> 8U) + 11U) & 0xFFU);
    std::ranges::copy(mirror, memory.begin());
    auto cases = std::size_t { 0 };
    auto const check = [&](uint32_t destination, uint32_t value, uint32_t length) {
        REQUIRE(instance.call(0, std::vector { i32(destination), i32(value), i32(length) }).has_value());
        std::memset(mirror.data() + destination, static_cast<int>(value & 0xFFU), length);
        // The range and 256 bytes around it, where a wrong fill would show.
        auto const first = destination > 256U ? destination - 256U : 0U;
        auto const last = std::min<std::size_t>(memory.size(), std::size_t { destination } + length + 256U);
        if (!std::ranges::equal(memory.subspan(first, last - first),
                                std::span { mirror }.subspan(first, last - first)))
            FAIL(std::format("destination {}, value {}, {} bytes", destination, value, length));
        ++cases;
    };
    for (auto const length: std::views::iota(uint32_t { 0 }, uint32_t { 301 }))
        for (auto const alignment: { 0U, 1U, 7U, 31U, 33U, 63U })
            check(1024 + alignment, (length * 13U) + alignment + 0x100U, length);
    for (auto const length: { 4095U, 4096U, 65535U, 65536U, 65537U, 131'073U })
        check(3, length + 5U, length);
    INFO(cases << " fills");
    // x86-64's one-granule fills reached the forced tier (arm64's go through the stub).
    if (isoline::HostArchitecture == isoline::compiler::machine::Architecture::X64)
        CHECK(forcedTierCalls > 0);
}

TEST_CASE("Contract.hostInstantiatesMidCall")
{
    // A host function instantiates a module while compiled code waits on it and puts its function into the
    // caller's table: the caller's call_indirect reaches it through the store's dispatch rows.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Caller = std::string_view { R"((module
  (import "host" "f" (func $make))
  (type $t (func (result i32)))
  (table 2 funcref)
  (func (result i32) (call $make) (call_indirect (type $t) (i32.const 1))))
)" };
    constexpr auto Callee = std::string_view { "(module (func (result i32) (i32.const 42)))" };
    auto* self = static_cast<CompiledInstance*>(nullptr);
    auto const make =
        [&self, Callee](HostContext& context, std::span<Value const>, std::span<Value>) -> HostOutcome {
        auto& store = self->store();
        auto const validated = moduleOf(Callee);
        auto const code =
            isoline::execution::testing::compileModule(*validated, hostConfig(Deterministic, {}));
        REQUIRE(code.has_value());
        auto const instance = isoline::runtime::instantiate(store, self->executor(), validated, *code, {});
        REQUIRE(instance.has_value());
        auto const function = store.moduleInstance(*instance).functions[0];
        auto const table = store.moduleInstance(*context.callerInstance()).tables[0];
        store.table(table).slots()[1] = store.slotOf(
            isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Func, .address = function });
        return {};
    };
    auto instance =
        compiled(Caller, InstanceOptions { .imports = hostImport(isoline::binary::FuncType {}, make) });
    self = instance.get();
    CHECK(instance->call(0, {}) == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(42) } });
    CHECK(instance->store().chargedStackValues() == 0);
}

TEST_CASE("Contract.hostCallsReachAWiderHostFunction")
{
    // A host function adds a host function wider than any the store held: the host-call scratch grows to it
    // before generated code marshals the next call, and a call of more values than the stub keeps inline
    // takes its own buffer.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Values = std::size_t { 24 };
    auto const wat =
        R"((module (import "host" "f" (func $add)) (type $wide (func (param)" + repeated("i32", Values)
        + ") (result i32))) (table 1 funcref) (func (result i32) (call $add) (call_indirect (type $wide)"
        + repeated("(i32.const 2)", Values) + " (i32.const 0))))";
    auto* self = static_cast<CompiledInstance*>(nullptr);
    auto const add = [&self](HostContext& context, std::span<Value const>, std::span<Value>) -> HostOutcome {
        auto& store = self->store();
        auto type = isoline::binary::FuncType { .params = std::vector(Values, isoline::binary::I32),
                                                .results = { isoline::binary::I32 } };
        auto const sum = store.addHostFunction(
            type,
            isoline::runtime::makeHostFunction([](HostContext&,
                                                  std::span<Value const> arguments,
                                                  std::span<Value> results) noexcept -> HostOutcome {
                auto total = uint32_t { 0 };
                for (auto const& argument: arguments)
                    total += std::get<I32>(argument).bits;
                results[0] = i32(total);
                return {};
            }));
        REQUIRE(sum.has_value());
        auto const table = store.moduleInstance(*context.callerInstance()).tables[0];
        store.table(table).slots()[0] =
            store.slotOf(isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Func, .address = *sum });
        return {};
    };
    auto instance =
        compiled(wat, InstanceOptions { .imports = hostImport(isoline::binary::FuncType {}, add) });
    self = instance.get();
    CHECK(instance->call(0, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(2 * Values) } });
}

TEST_CASE("CompiledExecutor.hostScratchCoversTheLargestTag")
{
    // A throw hands its payload over through the host-call scratch (P5b D15), and the unwinder hands a
    // landing pad its payload then its exnref there, so the scratch covers the store's widest tag and one
    // cell more, not only its widest host function: a tag of 40 params beside host functions of 2 makes it
    // 41 cells; a tag of 41 a host adds mid-call makes it 42 before generated code goes on.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto TagParams = std::size_t { 40 };
    constexpr auto Calling = std::string_view { R"((module
  (import "host" "f" (func $f (param i32 i32)))
  (func (call $f (i32.const 1) (i32.const 2))))
)" };
    auto const tagOf = [](Store& store, std::size_t params) {
        auto const type = store.internType(
            isoline::binary::FuncType { .params = std::vector(params, isoline::binary::I32), .results = {} });
        auto const tag = store.addTag(type);
        REQUIRE(tag.has_value());
    };
    auto const pair =
        isoline::binary::FuncType { .params = { isoline::binary::I32, isoline::binary::I32 }, .results = {} };
    // The host reaches the store as the embedder does: through the instance (a host context reads it only).
    auto* self = static_cast<CompiledInstance*>(nullptr);
    auto addsAWiderTag =
        hostImport(pair, [&self, &tagOf](HostContext&, std::span<Value const>, std::span<Value>) {
            tagOf(self->store(), TagParams + 1);
            return HostOutcome {};
        });
    auto instance = compiled(Calling, InstanceOptions { .imports = [&](Store& store) {
                                 tagOf(store, TagParams);
                                 return addsAWiderTag(store);
                             } });
    self = instance.get();
    CHECK(instance->state().hostScratchCapacity == TagParams + 1);
    CHECK(instance->record().hostScratch.size() == TagParams + 1);
    REQUIRE(instance->call(0, {}).has_value());
    CHECK(instance->state().hostScratchCapacity == TagParams + 2);
}

TEST_CASE("CompiledExecutor.hostScratchCoversWhatTheStoreGainsBetweenCalls")
{
    // An entry sizes the scratch only when the store gained a function or a tag since it was last sized
    // (storeOutgrewHostScratch()): a host function or a tag the embedder adds between two calls, wider than
    // any before, widens it at the next entry all the same, before generated code can reach either.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const paramsOf = [](std::size_t params) {
        return isoline::binary::FuncType { .params = std::vector(params, isoline::binary::I32),
                                           .results = {} };
    };
    auto const ignored = [](HostContext&, std::span<Value const>, std::span<Value>) {
        return HostOutcome {};
    };
    auto instance = compiled("(module (func))", InstanceOptions { .imports = [&](Store& store) {
                                 REQUIRE(store.addTag(store.internType(paramsOf(4))).has_value());
                                 return std::vector<ExternValue> {};
                             } });
    REQUIRE(instance->call(0, {}).has_value());
    CHECK(instance->state().hostScratchCapacity == 5);
    // Unchanged store: the entry leaves the scratch as it is.
    REQUIRE(instance->call(0, {}).has_value());
    CHECK(instance->state().hostScratchCapacity == 5);
    // A wider tag, then a wider host function, each added between calls.
    auto& store = instance->store();
    REQUIRE(store.addTag(store.internType(paramsOf(7))).has_value());
    REQUIRE(instance->call(0, {}).has_value());
    CHECK(instance->state().hostScratchCapacity == 8);
    REQUIRE(hostImport(paramsOf(9), ignored)(store).size() == 1);
    REQUIRE(instance->call(0, {}).has_value());
    CHECK(instance->state().hostScratchCapacity == 9);
    CHECK(instance->record().hostScratch.size() == 9);
}

TEST_CASE("Contract.indirectCallsHostAndGuest")
{
    // call_indirect reaches a guest function and a host function alike, and traps as the reference does on a
    // type mismatch, a null element and an index past the table.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Indirect = std::string_view { R"((module
  (import "host" "f" (func $host (param i32) (result i32)))
  (type $t (func (param i32) (result i32)))
  (table 5 funcref) (elem (i32.const 0) $host $guest $other)
  (func $guest (type $t) (i32.add (local.get 0) (i32.const 100)))
  (func $other (result i32) (i32.const 0))
  (func (param i32) (result i32) (call_indirect (type $t) (i32.const 5) (local.get 0))))
)" };
    auto const host =
        [](HostContext&, std::span<Value const> arguments, std::span<Value> results) -> HostOutcome {
        results[0] = i32(std::get<I32>(arguments[0]).bits * 3);
        return {};
    };
    auto const options =
        InstanceOptions { .imports =
                              hostImport(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                                                     .results = { isoline::binary::I32 } },
                                         host) };
    for (auto const element: { 0U, 1U, 2U, 3U, 7U })
    {
        INFO("element " << element);
        checkAgainstTheReference(Indirect, 2, { i32(element) }, options);
    }
}

TEST_CASE("Contract.tailCallOrderMatchesTheReference")
{
    // A tail call of a host import (return_call of it, and return_call_indirect through a table row of it)
    // releases the caller's frame before the host runs (P5b Decision D7): inside the host, the stack values
    // still charged and the polls taken so far are the reference's, and so are the poll sequence, the results
    // and the steps after. Observed, so that every poll reaches the store.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Tail = std::string_view { R"((module
  (import "host" "f" (func $h (param i32) (result i32)))
  (type $t (func (param i32) (result i32)))
  (table 2 funcref) (elem (i32.const 0) $h $g)
  (func $g (param i32) (result i32) (local i64 i64 i64)
    (return_call $h (i32.add (local.get 0) (i32.const 1))))
  (func $viaTable (param i32) (result i32) (local i64)
    (return_call_indirect (type $t) (i32.mul (local.get 0) (i32.const 3)) (i32.const 0)))
  (func $selfThenHost (param i32) (result i32) (local i64 i64)
    (if (result i32) (local.get 0)
      (then (return_call $selfThenHost (i32.sub (local.get 0) (i32.const 1))))
      (else (return_call_indirect (type $t) (i32.const 40) (i32.const 1)))))
  (func (param i32) (result i32) (local i64)
    (i32.add (i32.add (call $g (local.get 0)) (call $viaTable (local.get 0)))
             (call $selfThenHost (i32.const 4)))))
)" };
    struct Seen
    {
        uint64_t charged = 0;  ///< The stack values charged as the host runs.
        std::size_t polls = 0; ///< The polls taken before it.
        uint32_t argument = 0; ///< What it was given.

        [[nodiscard]] bool operator==(Seen const&) const = default;
    };
    auto const run = [&](auto const& call) {
        auto seen = std::make_shared<std::vector<Seen>>();
        auto recorder = std::make_shared<PollRecorder>();
        auto const host = [seen, recorder](HostContext& context,
                                           std::span<Value const> arguments,
                                           std::span<Value> results) -> HostOutcome {
            auto const argument = std::get<I32>(arguments[0]).bits;
            seen->push_back(Seen { .charged = context.store().chargedStackValues(),
                                   .polls = recorder->sites().size(),
                                   .argument = argument });
            results[0] = i32(argument + 1000);
            return {};
        };
        auto const options = InstanceOptions {
            .observer = recorder.get(),
            .imports = hostImport(isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                                              .results = { isoline::binary::I32 } },
                                  host)
        };
        auto outcome = call(options);
        return std::tuple { std::move(outcome), *seen, recorder->sites() };
    };
    auto const [reference, referenceSeen, referencePolls] = run([&](InstanceOptions const& options) {
        auto const ran = runReference(moduleOf(Tail), 3, std::vector { i32(5) }, options);
        return std::pair { ran.outcome, ran.steps };
    });
    for (auto const mode: { Production, Deterministic })
    {
        CAPTURE(mode);
        auto const [compiledRun, compiledSeen, compiledPolls] = run([&](InstanceOptions const& options) {
            auto instance = compiled(Tail, options, mode);
            auto called = instance->call(3, std::vector { i32(5) });
            CHECK(instance->store().chargedStackValues() == 0);
            return std::pair { std::move(called), instance->store().used(Limit::Steps) };
        });
        CHECK(compiledRun.first == reference.first);
        CHECK(compiledRun.second == reference.second);
        CHECK(compiledSeen == referenceSeen);
        CHECK(compiledPolls == referencePolls);
    }
    REQUIRE(reference.first.has_value());
    CHECK(*reference.first == std::vector { i32((6 + 1000) + (15 + 1000) + (41 + 1000)) });
    CHECK(referenceSeen.size() == 3);
}

TEST_CASE("Contract.invokesAHostFunctionDirectly")
{
    // The embedder invokes an imported host function through the compiled executor: the callee's
    // FunctionEntry poll first, then the host frame, as every engine does.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto calls = std::make_shared<int>(0);
    auto const host = [calls](HostContext&, std::span<Value const>, std::span<Value> results) -> HostOutcome {
        ++*calls;
        results[0] = i32(5);
        return {};
    };
    auto const imports =
        hostImport(isoline::binary::FuncType { .params = {}, .results = { isoline::binary::I32 } }, host);
    constexpr auto Importing = std::string_view { R"((module (import "host" "f" (func (result i32)))))" };
    SECTION("observed: the entry poll, then the host")
    {
        auto polls = PollCounter {};
        auto instance = compiled(Importing, InstanceOptions { .observer = &polls, .imports = imports });
        auto const address =
            instance->store().moduleInstance(instance->context().moduleInstance).functions[0];
        CHECK(instance->invoke(address, {})
              == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(5) } });
        CHECK(polls.count(PollSite::FunctionEntry) == 1);
        CHECK(polls.count(PollSite::HostReturn) == 1);
        CHECK(*calls == 1);
    }
    SECTION("interrupted: the entry poll ends it before the host runs")
    {
        auto instance =
            compiled(Importing,
                     InstanceOptions { .imports = imports,
                                       .interruption = isoline::execution::testing::Interruption::Pending });
        auto const address =
            instance->store().moduleInstance(instance->context().moduleInstance).functions[0];
        CHECK(trapOf(instance->invoke(address, {})) == TrapCode::Interrupted);
        CHECK(*calls == 0);
    }
}

TEST_CASE("Contract.noSweepSeesACompiledFrame")
{
    // A compiled invocation registers its frames' exception roots with the store for its whole run
    // (execution::CompiledRoots, P5b D16), as every engine's invocation registers its own: a host function it
    // calls sees as many holders registered as under the reference, one per invocation in progress. The host
    // creates exceptions past the store's cap meanwhile: the sweep that runs under the host call (P20 Task
    // 13) reclaims none of them, each pinned in the call's root scope (D9), so the cap traps as under the
    // reference, no step charged.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Calling = std::string_view { R"((module
  (import "host" "f" (func $make))
  (func (result i32) (local i32) (call $make) (local.set 0 (i32.const 3)) (call $make) (local.get 0)))
)" };
    auto created = std::make_shared<std::vector<std::optional<TrapCode>>>();
    auto holders = std::make_shared<std::vector<std::size_t>>();
    auto const options = [&] {
        auto limits = HarnessLimits;
        limits.maxExceptions = 4;
        auto imports = [created, holders](Store& store) {
            auto const tagType = store.internType(isoline::binary::FuncType {});
            auto const tag = store.addTag(tagType);
            REQUIRE(tag.has_value());
            return hostImport(isoline::binary::FuncType {},
                              [created, holders, tag = *tag](HostContext& context,
                                                             std::span<Value const>,
                                                             std::span<Value>) -> HostOutcome {
                                  holders->push_back(context.store().exceptionRootHolders());
                                  for ([[maybe_unused]] auto const attempt: std::views::iota(0, 6))
                                  {
                                      auto const exception = context.addException(tag, {});
                                      if (!exception)
                                      {
                                          created->push_back(trapOf(exception));
                                          return {};
                                      }
                                  }
                                  created->emplace_back(std::nullopt);
                                  return {};
                              })(store);
        };
        return InstanceOptions { .limits = limits, .imports = imports };
    }();
    auto referencePolls = PollCounter {};
    auto referenceOptions = options;
    referenceOptions.observer = &referencePolls;
    auto const reference = runReference(moduleOf(Calling), 0, {}, referenceOptions);
    auto const referenceHolders = *holders;
    CHECK(referenceHolders == std::vector<std::size_t> { 1, 1 });
    created->clear();
    holders->clear();
    auto polls = PollCounter {};
    auto compiledOptions = options;
    compiledOptions.observer = &polls;
    auto instance = compiled(Calling, compiledOptions);
    auto const called = instance->call(0, {});
    CHECK(called == reference.outcome);
    CHECK(called == std::expected<std::vector<Value>, Abrupt> { std::vector { i32(3) } });
    CHECK(*holders == referenceHolders);
    CHECK(instance->store().exceptionRootHolders() == 0);
    CHECK(polls.count(PollSite::Collection) == 0);
    CHECK(instance->store().used(Limit::Steps) == reference.steps);
    CHECK(*created == std::vector<std::optional<TrapCode>>(2, TrapCode::ExceptionLimitExceeded));
}

TEST_CASE("Contract.assignmentsCheckOnWholeModules")
{
    // Every function of the contract corpus, as Compiler::compile() selects and allocates it for every
    // backend, is a correct allocation of the function as selected (AssignmentChecker), with the module's
    // other functions around it. No code runs, so every host checks every backend.
    auto const& row = GENERATE(from_range(isoline::compiler::machine::targetRows()));
    CAPTURE(row.architecture);
    auto const config = isoline::execution::testing::configFor(row.architecture, Deterministic, {});
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const allocator = isoline::compiler::registerallocation::LinearScanAllocator { config.limits };
    auto checked = 0;
    for (auto const& program: contractPrograms())
    {
        INFO(program.name);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const validated = moduleOf(program.wat);
        auto const index = isoline::compiler::translation::ModuleIndex { validated->module(), memory };
        auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*validated, memory);
        auto const pageSizes = isoline::compiler::optimization::memoryPageSizeLog2sOf(*validated, memory);
        for (auto const codeIndex:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(validated->module().code.size())))
        {
            auto const input = isoline::compiler::FunctionInput {
                .module = *validated,
                .index = index,
                .config = config,
                .target = **target,
                .cancellation = cancellation,
                .memoryMinimumBytes = minimums,
                .memoryPageSizeLog2s = pageSizes,
                .verification = isoline::compiler::optimization::Verification::AfterEachPass,
                .importedFunctions = 0,
                .codeIndex = codeIndex
            };
            auto const before = isoline::compiler::selectFunction(input, memory);
            auto after = isoline::compiler::selectFunction(input, memory);
            REQUIRE(before.has_value());
            REQUIRE(after.has_value());
            auto const frameCost = validated->frameCost(codeIndex);
            auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
            auto const frame =
                allocator.allocate(after->function,
                                   **target,
                                   frameCost,
                                   isoline::compiler::CancellationInterruption { cancellation },
                                   *allocationArena);
            REQUIRE(frame.has_value());
            auto const assignment = isoline::compiler::registerallocation::testing::checkAssignment(
                before->function, after->function, **target, *frame, frameCost, memory);
            if (!assignment)
                UNSCOPED_INFO("fault " << static_cast<int>(assignment.error().kind) << " at instruction "
                                       << assignment.error().instruction.value_or(~0U) << ", operand "
                                       << assignment.error().operand.value_or(~0U));
            CHECK(assignment.has_value());
            ++checked;
        }
    }
    CHECK(checked > 10);
}

namespace
{

namespace machine = isoline::compiler::machine;

/// One backend's instructions and registers for the checker's cases on registers the allocator never assigns:
/// a General definition that reads nothing (LoadIncomingGeneral), a General read that writes nothing
/// (RestoreInstanceContext), and the stub call that clobbers the host convention's registers.
struct UnallocatedRegisterRow
{
    machine::Architecture architecture; ///< The backend.
    uint16_t define;                    ///< Its LoadIncomingGeneral.
    uint16_t read;                      ///< Its RestoreInstanceContext.
    uint16_t hostCall;                  ///< Its CallStub.
    machine::PhysicalRegister pinned;   ///< Its ExecutionState register (x28, r15).
    /// A register the allocator never assigns that a host call clobbers: arm64's x16; none on x86-64.
    std::optional<machine::PhysicalRegister> hostScratch;
    /// A register whose writes the target discards: arm64's zero register; none on x86-64.
    std::optional<machine::PhysicalRegister> discarded;
};

/// Every backend's row.
constexpr auto UnallocatedRegisterTable = std::to_array<UnallocatedRegisterRow>({
    { .architecture = machine::Architecture::X64,
      .define = isoline::compiler::x86_64::opcodeOf(isoline::compiler::x86_64::Pseudo::LoadIncomingGeneral),
      .read = isoline::compiler::x86_64::opcodeOf(isoline::compiler::x86_64::Pseudo::RestoreInstanceContext),
      .hostCall = isoline::compiler::x86_64::opcodeOf(isoline::compiler::x86_64::Pseudo::CallStub),
      .pinned = isoline::compiler::x86_64::physical(isoline::compiler::x86_64::Gpr::R15),
      .hostScratch = std::nullopt,
      .discarded = std::nullopt },
    { .architecture = machine::Architecture::Arm64,
      .define = isoline::compiler::arm64::opcodeOf(isoline::compiler::arm64::Pseudo::LoadIncomingGeneral),
      .read = isoline::compiler::arm64::opcodeOf(isoline::compiler::arm64::Pseudo::RestoreInstanceContext),
      .hostCall = isoline::compiler::arm64::opcodeOf(isoline::compiler::arm64::Pseudo::CallStub),
      .pinned = isoline::compiler::arm64::physical(isoline::compiler::arm64::GeneralRegister::X28),
      .hostScratch = isoline::compiler::arm64::physical(isoline::compiler::arm64::GeneralRegister::X16),
      .discarded = isoline::compiler::arm64::physical(isoline::compiler::arm64::GeneralRegister::Zero) },
});

/// @p reg as an operand of @p role.
machine::MachineOperand registerOperand(machine::RegisterName reg, machine::OperandRole role)
{
    return machine::RegisterOperand { .name = reg, .role = role };
}

/// The function one of the checker's cases builds: its blocks and instructions, every register named by the
/// case (physical in the allocation, virtual or physical as selected).
using CheckerCase = std::function<void(machine::MachineFunction&, machine::ITarget const&)>;

/// A stub call's operands on @p target: the stub (an Immediate), then by its rows the host's argument and
/// result registers, all fixed, and its clobber set.
std::vector<machine::MachineOperand> hostCallOperands(machine::ITarget const& target, uint16_t opcode)
{
    auto operands = std::vector<machine::MachineOperand> { machine::Immediate {} };
    for (auto const& row: target.constraints(opcode).subspan(1))
    {
        if (row.role == machine::OperandRole::Clobber)
        {
            operands.emplace_back(machine::ClobberOperand { machine::hostConvention(target.description()) });
            continue;
        }
        REQUIRE(row.fixed.has_value());
        operands.push_back(registerOperand(machine::RegisterName::of(machine::PhysicalRegister {
                                               .registerClass = row.registerClass, .number = *row.fixed }),
                                           row.role));
    }
    return operands;
}

/// The checker's verdict on @p allocated as an allocation of @p selected on @p target, with the frame the
/// allocator lays out for @p selected.
std::expected<void, isoline::compiler::registerallocation::testing::AssignmentFault> checkCase(
    machine::ITarget const& target, CheckerCase const& selected, CheckerCase const& allocated)
{
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto before = machine::MachineFunction { memory };
    auto framed = machine::MachineFunction { memory };
    auto after = machine::MachineFunction { memory };
    selected(before, target);
    selected(framed, target);
    allocated(after, target);
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const allocator =
        isoline::compiler::registerallocation::LinearScanAllocator { isoline::compiler::CompileLimits {} };
    auto arena = isoline::compiler::testing::AllocationArena { memory };
    auto const frame = allocator.allocate(
        framed, target, 0, isoline::compiler::CancellationInterruption { cancellation }, *arena);
    REQUIRE(frame.has_value());
    return isoline::compiler::registerallocation::testing::checkAssignment(
        before, after, target, *frame, 0, memory);
}

} // namespace

TEST_CASE("Contract.checkerSeesWritesToRegistersItNeverAllocates")
{
    // A register the allocator never assigns holds its entry value only until something writes it: a write
    // to the pinned ExecutionState register in one block is what a read in the next finds, and a host call's
    // clobber of a scratch register is what a read after it finds. Only a register whose writes the target
    // discards (arm64's zero register) keeps its value across a write.
    using isoline::compiler::intermediate::Hotness;
    using isoline::compiler::registerallocation::testing::AssignmentFaultKind;
    auto const& row = GENERATE(from_range(UnallocatedRegisterTable));
    CAPTURE(row.architecture);
    auto const target = machine::createTarget(
        isoline::execution::testing::configFor(row.architecture, Deterministic, {}).target);
    REQUIRE(target.has_value());
    // Block 0 writes the register, block 1 reads it; both name it physically.
    auto const writtenThenReadAcross = [&row](machine::PhysicalRegister reg) {
        return CheckerCase { [&row, reg](machine::MachineFunction& f, machine::ITarget const&) {
            auto const name = machine::RegisterName::of(reg);
            auto const entry = f.createBlock(Hotness::Normal);
            auto const next = f.createBlock(Hotness::Normal);
            auto const define = std::to_array({ registerOperand(name, machine::OperandRole::Def),
                                                machine::MachineOperand { machine::Immediate {} } });
            f.append(entry, row.define, define);
            auto const edges = std::to_array({ machine::EdgeTo { .target = next } });
            f.setEdges(entry, edges);
            auto const read = std::to_array({ registerOperand(name, machine::OperandRole::Use) });
            f.append(next, row.read, read);
        } };
    };

    SECTION("the pinned register written in one block, read in another")
    {
        auto const written = writtenThenReadAcross(row.pinned);
        auto const checked = checkCase(**target, written, written);
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error().kind == AssignmentFaultKind::WrongValue);
    }

    // A backend without the register has nothing to check in its section (x86-64: every call preserves its
    // unallocated registers, and it discards no write); a SKIP would mark the whole case skipped.
    SECTION("a host call clobbers a scratch register between a write and a read")
    {
        if (!row.hostScratch)
            return;
        // A value defined, a host call, the value read: allocated in the scratch register, the read finds
        // the call's clobber instead.
        auto const carried = [&row](std::optional<machine::PhysicalRegister> in) {
            return CheckerCase { [&row, in](machine::MachineFunction& f, machine::ITarget const& isa) {
                auto const virtualRegister = f.createVirtualRegister(machine::RegisterClass::General);
                auto const name = in ? machine::RegisterName::of(*in) : f.name(virtualRegister);
                auto const entry = f.createBlock(Hotness::Normal);
                auto const define = std::to_array({ registerOperand(name, machine::OperandRole::Def),
                                                    machine::MachineOperand { machine::Immediate {} } });
                f.append(entry, row.define, define);
                auto const call = hostCallOperands(isa, row.hostCall);
                f.append(entry, row.hostCall, call);
                auto const read = std::to_array({ registerOperand(name, machine::OperandRole::Use) });
                f.append(entry, row.read, read);
            } };
        };
        auto const checked = checkCase(**target, carried(std::nullopt), carried(row.hostScratch));
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error().kind == AssignmentFaultKind::WrongValue);
    }

    SECTION("a register whose writes the target discards keeps its value")
    {
        if (!row.discarded)
            return;
        auto const written = writtenThenReadAcross(*row.discarded);
        CHECK(checkCase(**target, written, written).has_value());
    }
}

TEST_CASE("Contract.executorDescribesItself")
{
    // Its engine and configuration; a module's code that the system refuses to seal is the code memory's
    // error, and the frame rule table names x86-64's.
    auto const bounds = isoline::execution::ThreadStackBounds {};
    if (isoline::execution::hostFrameRule())
    {
        auto const created =
            CompiledExecutor::create(CompiledExecutorConfig { Production, 12'345 }, HarnessLimits, bounds);
        REQUIRE(created.has_value());
        CHECK((*created)->engine() == isoline::runtime::ExecutionEngine::Compiled);
        CHECK((*created)->config().mode == Production);
        CHECK((*created)->config().nativeStackBytes == 12'345);
    }
    auto const rule = isoline::execution::frameRuleOf(isoline::compiler::machine::Architecture::X64);
    REQUIRE(rule.has_value());
    CHECK(rule->bytesPerStackValue == isoline::compiler::x86_64::X64FrameRule.bytesPerStackValue);
    CHECK(rule->frameOverhead == isoline::compiler::x86_64::X64FrameRule.frameOverhead);
    // Arm64's backend is offered too, with its own row.
    auto const arm64 = isoline::execution::frameRuleOf(isoline::compiler::machine::Architecture::Arm64);
    REQUIRE(arm64.has_value());
    CHECK(*arm64 == isoline::compiler::arm64::FrameRuleRow);
    class RefusingCodeMemory final: public isoline::execution::ICodeMemory
    {
      public:
        [[nodiscard]] std::expected<std::unique_ptr<isoline::execution::ISealedCode>,
                                    isoline::execution::CodeMemoryError>
        seal(isoline::execution::SealRequest const& /*request*/) override
        {
            return std::unexpected { isoline::execution::CodeMemoryError::ProtectRefused };
        }
    };
    auto memory = RefusingCodeMemory {};
    auto const code = isoline::execution::CompiledModuleCode::create(
        std::make_shared<isoline::compiler::CompiledCode const>(
            isoline::compiler::CompiledCode { .config = hostConfig(Production, {}),
                                              .code = {},
                                              .codeBytes = 0,
                                              .functionOffsets = {},
                                              .adapterOffsets = {},
                                              .trampolineOffset = 0,
                                              .trapExitOffset = 0,
                                              .frameCosts = {},
                                              .tailCodeOffsets = {},
                                              .typedEntryOffsets = {},
                                              .hostAdapterOffsets = {},
                                              .hostScratchValues = {},
                                              .adapterAreaBytes = {},
                                              .dataRanges = {},
                                              .faultSites = {},
                                              .frames = {},
                                              .unwindRecords = {},
                                              .callTargets = {},
                                              .unwindTableOffset = 0,
                                              .unwindTableBytes = 0 }),
        memory,
        nullptr,
        {});
    REQUIRE_FALSE(code.has_value());
    CHECK(code.error() == isoline::execution::CodeMemoryError::ProtectRefused);
}

TEST_CASE("Contract.prepareInstanceSynchronizesTheThread")
{
    // A host function that instantiates mid-call reaches the new code through a shared table without
    // re-entering the trampoline: the thread that prepares the instance synchronizes itself, once per
    // instance, after the code memory synchronized the code once for every thread.
    using isoline::platform::testing::InstructionCacheCall;
    if (isoline::platform::ThisPlatform.codeMemory == isoline::platform::CodeMemoryKind::Unavailable)
        SKIP("this platform generates no code");
    auto virtualMemory = isoline::platform::SystemVirtualMemory {};
    auto jitMemory = isoline::platform::SystemJitMemory {};
    auto const membarrier = isoline::platform::makeSystemMembarrier();
    auto cache = isoline::platform::makeSystemInstructionCache(*membarrier);
    REQUIRE(cache.has_value());
    auto recording = isoline::platform::testing::RecordingInstructionCache { **cache, std::nullopt };
    auto const hardware = isoline::platform::NoHardwareCapabilities {};
    auto controlFlowGuard = isoline::platform::NoControlFlowGuard {};
    auto unwindRegistration = isoline::platform::NoUnwindRegistration {};
    auto memory = isoline::execution::PlatformCodeMemory::create(
        isoline::platform::ThisPlatform,
        isoline::execution::CodeMemoryServices { .virtualMemory = virtualMemory,
                                                 .jitMemory = jitMemory,
                                                 .instructionCache = recording,
                                                 .hardware = hardware,
                                                 .controlFlowGuard = controlFlowGuard,
                                                 .unwindRegistration = unwindRegistration });
    REQUIRE(memory.has_value());
    auto const instance = CompiledInstance::create(moduleOf("(module (func (export \"f\")))"),
                                                   hostConfig(Production, {}),
                                                   InstanceOptions { .codeMemory = memory->get() });
    REQUIRE(instance.has_value());
    CHECK(std::vector(recording.calls().begin(), recording.calls().end())
          == std::vector { InstructionCacheCall::Synchronize, InstructionCacheCall::SynchronizeThisThread });
}

namespace
{
/// The thread's stack bounds, its key the test's to say (none, or a number it changes).
class KeyedStackBounds final: public isoline::execution::IStackBounds
{
  public:
    explicit KeyedStackBounds(std::optional<uint64_t> key): _key { key } {}

    [[nodiscard]] std::expected<std::uintptr_t, isoline::execution::StackBoundsError> lowestUsableAddress()
        const noexcept override
    {
        return _thread.lowestUsableAddress();
    }

    [[nodiscard]] std::optional<uint64_t> threadKey() const noexcept override { return _key; }

    /// Changes the key, as a fiber resumed on another thread finds.
    void moveToAnotherThread() noexcept { _key = _key.value_or(0) + 1; }

  private:
    isoline::execution::ThreadStackBounds _thread;
    std::optional<uint64_t> _key;
};
} // namespace

TEST_CASE("CompiledExecutor.hostCallReturnSynchronizesTheThreadWhereItMayHaveChanged")
{
    // A host call may switch stacks (StackSwitch::MayYield), and come back on another thread, a fiber resumed
    // there: before compiled code goes on, which may call code sealed while it was away, the thread it came
    // back on synchronizes itself through the calling code's memory, as at prepareInstance() (an isb on
    // arm64; nothing where instruction fetch is coherent). A call that came back on the thread it left, the
    // store's callable generation unchanged (no code instantiated meanwhile), reaches no code the thread has
    // not synchronized with, and skips it; where the thread's key is unknown, it always synchronizes.
    using isoline::platform::testing::InstructionCacheCall;
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    struct Case
    {
        std::string_view name;
        std::optional<uint64_t> key; ///< The thread's key; none for unknown.
        bool moves = false;          ///< Whether the call comes back on another thread.
        bool synchronizes = false;   ///< Whether the thread synchronizes after it.
    };
    auto const row =
        GENERATE(Case { .name = "same thread", .key = 7, .moves = false, .synchronizes = false },
                 Case { .name = "another thread", .key = 7, .moves = true, .synchronizes = true },
                 Case { .name = "no key", .key = std::nullopt, .moves = false, .synchronizes = true });
    CAPTURE(row.name);
    auto virtualMemory = isoline::platform::SystemVirtualMemory {};
    auto jitMemory = isoline::platform::SystemJitMemory {};
    auto const membarrier = isoline::platform::makeSystemMembarrier();
    auto cache = isoline::platform::makeSystemInstructionCache(*membarrier);
    REQUIRE(cache.has_value());
    auto recording = isoline::platform::testing::RecordingInstructionCache { **cache, std::nullopt };
    auto const hardware = isoline::platform::NoHardwareCapabilities {};
    auto controlFlowGuard = isoline::platform::NoControlFlowGuard {};
    auto unwindRegistration = isoline::platform::NoUnwindRegistration {};
    auto memory = isoline::execution::PlatformCodeMemory::create(
        isoline::platform::ThisPlatform,
        isoline::execution::CodeMemoryServices { .virtualMemory = virtualMemory,
                                                 .jitMemory = jitMemory,
                                                 .instructionCache = recording,
                                                 .hardware = hardware,
                                                 .controlFlowGuard = controlFlowGuard,
                                                 .unwindRegistration = unwindRegistration });
    REQUIRE(memory.has_value());
    auto bounds = KeyedStackBounds { row.key };
    auto callsDuringTheHost = std::size_t { 0 };
    auto const host =
        hostImport(isoline::binary::FuncType {}, [&](HostContext&, std::span<Value const>, std::span<Value>) {
            callsDuringTheHost = recording.calls().size();
            if (row.moves)
                bounds.moveToAnotherThread();
            return HostOutcome {};
        });
    auto instance =
        compiled(R"((module (import "host" "f" (func $f)) (func (export "g") (call $f))))",
                 InstanceOptions { .imports = host, .bounds = &bounds, .codeMemory = memory->get() },
                 Production);
    REQUIRE(instance->call(0, {}).has_value());
    REQUIRE(callsDuringTheHost > 0);
    auto const after = std::vector(
        recording.calls().begin() + static_cast<std::ptrdiff_t>(callsDuringTheHost), recording.calls().end());
    if (row.synchronizes)
        CHECK(after == std::vector { InstructionCacheCall::SynchronizeThisThread });
    else
        CHECK(after.empty());
}

TEST_CASE("CompiledExecutor.executionStateStartsACacheLine")
{
    // The exit frame pointer and return address, one 16-byte store at every typed call's end, share a cache
    // line only where the state starts one (compiler::ExecutionStateAlignment): one that straddled two cost
    // the main thread's typed call 27 cycles on Zen 5 (#385). The binding keeps it in storage of its own, so
    // it does.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto created = CompiledInstance::create(moduleOf("(module (func))"), hostConfig(Production, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    auto const& state =
        isoline::execution::testing::ExecutorInternals::state(instance.executor(), instance.store());
    CHECK(std::bit_cast<std::uintptr_t>(&state) % isoline::compiler::ExecutionStateAlignment == 0);
}

TEST_CASE("CompiledExecutor.readsTheShadowStackPointerUnlessTheProcessRunsOnNone")
{
    // A typed entry skips rdsspq only where the engine probed no shadow stack; the executor's own default,
    // which every caller that names none gets, reads it, which is right in every process.
    using isoline::compiler::ShadowStackSave;
    using isoline::platform::ShadowStackEnforcement;
    STATIC_CHECK(isoline::execution::shadowStackSaveOf(ShadowStackEnforcement::Off)
                 == ShadowStackSave::Skipped);
    STATIC_CHECK(isoline::execution::shadowStackSaveOf(ShadowStackEnforcement::Enforced)
                 == ShadowStackSave::Read);
    CHECK(isoline::execution::CompiledExecutorConfig { isoline::runtime::ExecutionMode::Production }
              .shadowStacks
          == ShadowStackEnforcement::Enforced);
    CHECK(isoline::compiler::ExecutionState {}.shadowStackSave == ShadowStackSave::Read);
}

namespace
{

/// The context accesses contextSlotModule() imports, in import order.
constexpr auto ContextAccesses = [] {
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    return std::to_array<isoline::runtime::ContextSlotImport>({
        { .function = 0, .access = { .direction = Get, .width = Bits32, .slot = 0 } },
        { .function = 1, .access = { .direction = Set, .width = Bits32, .slot = 0 } },
        { .function = 2, .access = { .direction = Get, .width = Bits64, .slot = 0 } },
        { .function = 3, .access = { .direction = Set, .width = Bits64, .slot = 0 } },
        { .function = 4, .access = { .direction = Get, .width = Bits32, .slot = 1 } },
        { .function = 5, .access = { .direction = Set, .width = Bits32, .slot = 1 } },
        { .function = 6, .access = { .direction = Get, .width = Bits64, .slot = 1 } },
        { .function = 7, .access = { .direction = Set, .width = Bits64, .slot = 1 } },
    });
}();

/// A module that imports ContextAccesses, whose function 0 stores its i64 parameter whole in slot 1, then
/// runs @p body with the slot's i32, a dirty high half and all, as a call of $value.
std::string contextSlotModule(std::string_view body)
{
    return std::format(R"((module
  (import "m" "a" (func $get32of0 (result i32))) (import "m" "b" (func $set32of0 (param i32)))
  (import "m" "c" (func $get64of0 (result i64))) (import "m" "d" (func $set64of0 (param i64)))
  (import "m" "e" (func $value (result i32))) (import "m" "f" (func $set32of1 (param i32)))
  (import "m" "g" (func $whole (result i64))) (import "m" "h" (func $set64of1 (param i64)))
  (type $unary (func (param i32) (result i64)))
  (type $bytes (array (mut i8)))
  (memory 1) (data (i32.const 0) "\01\02\03\04\05\06\07\08\09\0a\0b\0c\0d\0e\0f\10")
  (global $g (mut i32) (i32.const 0))
  (table 6 funcref) (elem (i32.const 0) $extended $negated $extended $negated)
  (func (param $v i64) (result i64) (local $i i32) (call $set64of1 (local.get $v)) {})
  (func $extended (type $unary) (i64.extend_i32_u (local.get 0)))
  (func $negated (type $unary) (i64.extend_i32_s (i32.sub (i32.const 0) (local.get 0))))
  (func $low (result i32) (call $value)))
)",
                       body);
}

/// InstanceOptions that import ContextAccesses as the component runtime makes them, over @p slots for the
/// store's current thread, and list them for the compiler.
InstanceOptions contextSlotOptions(std::span<uint64_t, isoline::runtime::ContextSlotCount> slots)
{
    return InstanceOptions {
        .imports =
            [slots](Store& store) {
                store.setContextSlots(slots.data());
                auto imports = std::vector<ExternValue> {};
                for (auto const& [function, access]: ContextAccesses)
                {
                    auto const address =
                        store.addHostFunction(isoline::runtime::contextSlotType(access),
                                              isoline::runtime::makeContextSlotFunction(access));
                    REQUIRE(address.has_value());
                    imports.push_back(
                        ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address });
                }
                return imports;
            },
        .contextSlots = { ContextAccesses.begin(), ContextAccesses.end() },
    };
}

/// A use of an i32 read from a slot whose high half is not zero: its name and its function's body.
struct SlotUse
{
    std::string_view name;
    std::string_view body;
};

} // namespace

TEST_CASE("Contract.contextSlotAccessesRunAsTheReferenceMakesThem")
{
    // Compiled to a load or a store of the execution state's slots, each access leaves what the reference's
    // call of the built-in does, and as many steps: an i32 get of a slot an i64 was stored in is right in
    // every use, a trap that names it included, and an i32 set clears the slot's high half (#576).
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const uses = std::to_array<SlotUse>({
        { "zero-extended", "(i64.extend_i32_u (call $value))" },
        { "sign-extended", "(i64.extend_i32_s (call $value))" },
        { "added to", "(i64.extend_i32_u (i32.add (call $value) (i32.const 1)))" },
        { "divided", "(i64.extend_i32_u (i32.div_u (call $value) (i32.const 3)))" },
        { "shifted right", "(i64.extend_i32_u (i32.shr_u (call $value) (i32.const 1)))" },
        { "a shift's count", "(i64.shl (i64.const 1) (i64.extend_i32_u (call $value)))" },
        { "rotated", "(i64.extend_i32_u (i32.rotr (call $value) (call $value)))" },
        { "counted", "(i64.extend_i32_u (i32.popcnt (call $value)))" },
        { "leading zeros", "(i64.extend_i32_u (i32.clz (call $value)))" },
        { "converted", "(i64.reinterpret_f64 (f64.convert_i32_u (call $value)))" },
        { "converted signed", "(i64.reinterpret_f64 (f64.convert_i32_s (call $value)))" },
        { "compared with zero", "(i64.extend_i32_u (i32.eqz (call $value)))" },
        { "compared", "(i64.extend_i32_u (i32.lt_u (call $value) (i32.const 5)))" },
        { "a branch's condition",
          "(if (result i64) (call $value) (then (i64.const 1)) (else (i64.const 2)))" },
        { "a select's condition", "(select (i64.const 1) (i64.const 2) (call $value))" },
        { "a switch's index",
          "(block $c (block $b (block $a (br_table $a $b $c (call $value))) (return (i64.const 10)))"
          " (return (i64.const 20))) (i64.const 30)" },
        { "a load's address", "(i64.load (call $value))" },
        { "a load's address with an offset", "(i64.load8_u offset=4 (call $value))" },
        { "two loads' address",
          "(local.set $i (call $value)) (i64.add (i64.load8_u (local.get $i)) (i64.load8_u offset=1 "
          "(local.get $i)))" },
        { "a store's address", "(i64.store (call $value) (i64.const -1)) (i64.load (i32.const 0))" },
        { "stored", "(i32.store (i32.const 32) (call $value)) (i64.load (i32.const 32))" },
        { "a fill's destination and count",
          "(memory.fill (call $value) (i32.const 255) (call $value)) (i64.load (i32.const 0))" },
        { "a copy's operands",
          "(memory.copy (i32.const 64) (call $value) (call $value)) (i64.load (i32.const 64))" },
        { "a grow's pages", "(i64.extend_i32_u (memory.grow (call $value)))" },
        { "a global's value", "(global.set $g (call $value)) (i64.extend_i32_u (global.get $g))" },
        { "an argument", "(call $extended (call $value))" },
        { "a result", "(i64.extend_i32_u (call $low))" },
        { "an atomic's address", "(i64.extend_i32_u (i32.atomic.rmw.add (call $value) (i32.const 1)))" },
        { "an atomic's operand",
          "(i64.add (i64.extend_i32_u (i32.atomic.rmw.add (i32.const 0) (call $value)))"
          " (i64.load (i32.const 0)))" },
        { "a compare-exchange's expected value",
          "(i32.store (i32.const 0) (i32.const 1)) (i64.add (i64.extend_i32_u (i32.atomic.rmw.cmpxchg"
          " (i32.const 0) (call $value) (i32.const 5))) (i64.load (i32.const 0)))" },
        { "an i31's payload", "(i64.extend_i32_u (i31.get_u (ref.i31 (call $value))))" },
        { "an array's length", "(i64.extend_i32_u (array.len (array.new_default $bytes (call $value))))" },
        { "an array's index",
          "(i64.extend_i32_u (array.get_u $bytes (array.new $bytes (i32.const 7) (i32.const 3))"
          " (call $value)))" },
        { "every lane", "(i64x2.extract_lane 0 (i32x4.splat (call $value)))" },
        { "a vector shift's count",
          "(i64x2.extract_lane 0 (i64x2.shl (v128.const i64x2 1 1) (call $value)))" },
        { "a table's index", "(call_indirect (type $unary) (i32.const 7) (call $value))" },
        { "a tail call's table index", "(return_call_indirect (type $unary) (i32.const 7) (call $value))" },
        { "a loop's local",
          "(local.set $i (call $value)) (loop $l (br_if $l (i32.eq (local.tee $i (i32.add (local.get $i)"
          " (i32.const 1))) (i32.const 3)))) (i64.extend_i32_u (local.get $i))" },
        { "kept across a call",
          "(local.set $i (call $value)) (drop (call $extended (i32.const 1)))"
          " (i64.extend_i32_u (local.get $i))" },
        { "merged",
          "(i64.extend_i32_u (if (result i32) (i64.eqz (local.get $v)) (then (i32.const 9))"
          " (else (call $value))))" },
        { "set in the other slot",
          "(call $set64of0 (i64.const -1)) (call $set32of0 (call $value))"
          " (call $get64of0)" },
        { "set back", "(call $set32of1 (call $value)) (call $whole)" },
        { "a set of a sum", "(call $set32of1 (i32.add (call $value) (i32.const -1))) (call $whole)" },
        { "the whole slot", "(call $whole)" },
        { "the slots are apart",
          "(call $set32of0 (i32.const 3)) (i64.add (call $whole) (i64.extend_i32_u (call $get32of0)))" },
    });
    for (auto const& use: uses)
        for (auto const value: std::to_array<uint64_t>({ 2,
                                                         0xDEAD'BEEF'0000'0000,
                                                         0xFFFF'FFFF'0000'0001,
                                                         0x0000'0001'0000'0003,
                                                         0xFFFF'FFFF'FFFF'FFFF,
                                                         0xFFFF'FFFF'0000'0004, // a null element's index
                                                         0x1234'5678'8000'0000 }))
        {
            CAPTURE(use.name, value);
            auto const wat = contextSlotModule(use.body);
            auto const arguments = std::vector<Value> { isoline::runtime::I64 { .bits = value } };
            auto referenceSlots = std::array<uint64_t, isoline::runtime::ContextSlotCount> {};
            auto const reference =
                runReference(moduleOf(wat), 0, arguments, contextSlotOptions(referenceSlots));
            for (auto const mode: { Deterministic, Production })
            {
                CAPTURE(static_cast<int>(mode));
                auto threadSlots = std::array<uint64_t, isoline::runtime::ContextSlotCount> {};
                auto instance = compiled(wat, contextSlotOptions(threadSlots), mode);
                CHECK(instance->call(0, arguments) == reference.outcome);
                CHECK(instance->store().used(Limit::Steps) == reference.steps);
                // The state's slots hold what the reference's thread's do; no built-in was called.
                CHECK(instance->state().contextSlots == referenceSlots);
                CHECK(threadSlots == std::array<uint64_t, isoline::runtime::ContextSlotCount> {});
            }
        }
}

TEST_CASE("GuardPages.contextSlotGetIsAnAddress", "[guardpages]")
{
    // As above, of the uses as an address, whose checks guard-page code leaves to the index's low half: under
    // each published layout an access is where, and traps where, the reference's does.
    isoline::execution::testing::requireGuardPageCode();
    auto limits = HarnessLimits;
    limits.maxMemoryBytes = uint64_t { 16 } << 16;
    auto handler = isoline::execution::FaultHandler::install(isoline::execution::FaultHandlerConfig {},
                                                             isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto const pageSize = isoline::platform::SystemVirtualMemory {}.pageSize();
    for (auto const& row: isoline::runtime::MemoryLayoutTable)
        for (auto const body:
             { "(i64.load (call $value))",
               "(i64.load8_u offset=4 (call $value))",
               "(i64.store offset=8 (call $value) (i64.const -1)) (i64.load (i32.const 8))" })
            for (auto const value:
                 std::to_array<uint64_t>({ 2, 0xFFFF'FFFF'0000'0001, 0x0000'0001'0000'0003, 0x1'8000'0000 }))
            {
                CAPTURE(row.name, body, value);
                auto const wat = contextSlotModule(body);
                auto const arguments = std::vector<Value> { isoline::runtime::I64 { .bits = value } };
                auto slots = std::array<uint64_t, isoline::runtime::ContextSlotCount> {};
                auto options = contextSlotOptions(slots);
                options.limits = limits;
                auto const reference = runReference(moduleOf(wat), 0, arguments, options);
                options.faultHandler = *handler;
                auto created = CompiledInstance::create(
                    moduleOf(wat),
                    isoline::execution::testing::guardConfig(
                        Production, isoline::runtime::layoutOf(row.row, limits.maxMemoryBytes, pageSize)),
                    std::move(options));
                REQUIRE(created.has_value());
                CHECK((*created)->call(0, arguments) == reference.outcome);
                // The set before the access is made, also where the access faults.
                CHECK((*created)->state().contextSlots == slots);
            }
}

TEST_CASE("Contract.contextSlotTailCallsReturn")
{
    // return_call of a listed import is its access and the function's return: its results and steps the
    // reference's, whoever called the function.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const rows = std::to_array<SlotUse>({
        { "of a get", "(return_call $whole)" },
        { "of a get in a loop",
          "(loop $l (br_if $l (i32.lt_u (local.tee $i (i32.add (local.get $i)"
          " (i32.const 1))) (i32.const 4))) (return_call $whole)) (unreachable)" },
        { "of a set, by a call", "(call $tailSet (i32.const 5)) (call $whole)" },
        { "of a get in a try_table",
          "(block $h (result exnref) (try_table (catch_all_ref $h) (return_call $whole)) (unreachable)) "
          "(drop)"
          " (i64.const 0)" },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto wat = contextSlotModule(row.body);
        wat.insert(wat.rfind(')'),
                   "(func $tailSet (param i32) (local i32) (local.set 1 (i32.const 3))"
                   " (return_call $set32of1 (local.get 0)))");
        auto const arguments =
            std::vector<Value> { isoline::runtime::I64 { .bits = 0xABCD'EF01'2345'6789U } };
        auto referenceSlots = std::array<uint64_t, isoline::runtime::ContextSlotCount> {};
        auto const reference = runReference(moduleOf(wat), 0, arguments, contextSlotOptions(referenceSlots));
        REQUIRE(reference.outcome.has_value());
        auto threadSlots = std::array<uint64_t, isoline::runtime::ContextSlotCount> {};
        auto instance = compiled(wat, contextSlotOptions(threadSlots));
        CHECK(instance->call(0, arguments) == reference.outcome);
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
        CHECK(instance->store().chargedStackValues() == 0);
        CHECK(instance->state().contextSlots == referenceSlots);
        // A dirty high half does not reach a result either: $low returns the i32 to the embedder.
        auto const low = instance->call(3, {});
        REQUIRE(low.has_value());
        CHECK(*low == std::vector { i32(static_cast<uint32_t>(referenceSlots[1])) });
    }
}

namespace
{

/// A component thread's context slots, as its storage keeps them.
using ThreadSlots = std::array<uint64_t, isoline::runtime::ContextSlotCount>;

/// The code indices of ContextSlotThreadModule's functions.
constexpr auto ReadSlots = uint32_t { 0 };
constexpr auto WriteSlots = uint32_t { 1 };
constexpr auto ReadAroundTheHost = uint32_t { 2 };

/// A module that imports ContextAccesses and "m" "host": function ReadSlots returns both slots, WriteSlots
/// sets them to its parameters, and ReadAroundTheHost adds its parameter to slot 0, multiplies slot 1 by it,
/// calls the host, and returns both slots. Every access is inline.
constexpr auto ContextSlotThreadModule = std::string_view { R"((module
  (import "m" "a" (func $get32of0 (result i32))) (import "m" "b" (func $set32of0 (param i32)))
  (import "m" "c" (func $get64of0 (result i64))) (import "m" "d" (func $set64of0 (param i64)))
  (import "m" "e" (func $get32of1 (result i32))) (import "m" "f" (func $set32of1 (param i32)))
  (import "m" "g" (func $get64of1 (result i64))) (import "m" "h" (func $set64of1 (param i64)))
  (import "m" "host" (func $host))
  (func (result i64 i64) (call $get64of0) (call $get64of1))
  (func (param i64 i64) (call $set64of0 (local.get 0)) (call $set64of1 (local.get 1)))
  (func (param i64) (result i64 i64)
    (call $set64of0 (i64.add (call $get64of0) (local.get 0)))
    (call $set64of1 (i64.mul (call $get64of1) (local.get 0)))
    (call $host)
    (call $get64of0) (call $get64of1))))" };

/// A host function's body that does nothing.
HostOutcome doNothing(HostContext&, std::span<Value const>, std::span<Value>)
{
    return {};
}

/// contextSlotOptions() of ContextSlotThreadModule, whose "host" is @p host.
InstanceOptions contextSlotThreadOptions(ThreadSlots& slots, HostBody host = doNothing)
{
    auto options = contextSlotOptions(slots);
    options.imports = [accesses = std::move(options.imports),
                       theHost = hostImport(isoline::binary::FuncType {}, std::move(host))](Store& store) {
        auto imports = accesses(store);
        imports.push_back(theHost(store).front());
        return imports;
    };
    return options;
}

/// @p slots as the i64s a function of ContextSlotThreadModule takes or returns.
std::vector<Value> valuesOf(ThreadSlots const& slots)
{
    return { isoline::runtime::I64 { .bits = slots[0] }, isoline::runtime::I64 { .bits = slots[1] } };
}

} // namespace

TEST_CASE("Contract.stateFollowsTheStoresContextSlots")
{
    // Generated code reads and writes the slots of the thread the store was last told of: the one current
    // before the executor's first use, and each one after it, whose storage has them again once it is not
    // current (#576).
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto first = ThreadSlots { 0x1'0000'0007, 2 };
    auto second = ThreadSlots { 3, 0x4'0000'0009 };
    auto instance = compiled(ContextSlotThreadModule, contextSlotThreadOptions(first));
    auto& store = instance->store();
    CHECK(instance->call(ReadSlots, {}) == valuesOf({ 0x1'0000'0007, 2 }));

    store.setContextSlots(second.data());
    CHECK(instance->call(ReadSlots, {}) == valuesOf({ 3, 0x4'0000'0009 }));
    REQUIRE(instance->call(WriteSlots, valuesOf({ 5, 6 })).has_value());
    // The same thread again, as a nested call's end tells it: what it wrote stays.
    store.setContextSlots(second.data());
    CHECK(instance->call(ReadSlots, {}) == valuesOf({ 5, 6 }));

    store.setContextSlots(first.data());
    CHECK(second == ThreadSlots { 5, 6 });
    CHECK(instance->call(ReadSlots, {}) == valuesOf({ 0x1'0000'0007, 2 }));
    REQUIRE(instance->call(WriteSlots, valuesOf({ 8, 9 })).has_value());

    // No thread, then one: the first's are safe in its storage.
    store.setContextSlots(nullptr);
    CHECK(first == ThreadSlots { 8, 9 });
    store.setContextSlots(second.data());
    CHECK(instance->call(ReadSlots, {}) == valuesOf({ 5, 6 }));
}

TEST_CASE("Contract.contextSlotsAreTheCallersAfterAHostCall")
{
    // A host call that changes the thread, as the scheduler does around a fiber or a nested call, and runs
    // guest code under the other one: each thread's code sees its own slots, however the nested call ends. It
    // sees what the host set in one, too: no value of a slot is kept across the call.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto first = ThreadSlots { 1, 2 };
    auto second = ThreadSlots { 3, 4 };
    CompiledInstance* running = nullptr;
    auto interrupted = false;
    auto const host = [&](HostContext&, std::span<Value const>, std::span<Value>) {
        auto& store = running->store();
        // What the guest set inline before the call is what the host finds.
        auto found = std::array<Value, 1> {};
        isoline::runtime::callContextSlot(store,
                                          { .direction = isoline::runtime::ContextSlotDirection::Get,
                                            .width = isoline::runtime::ContextSlotWidth::Bits64,
                                            .slot = 0 },
                                          {},
                                          found);
        CHECK(found[0] == Value { isoline::runtime::I64 { .bits = 11 } });
        isoline::runtime::callContextSlot(store,
                                          { .direction = isoline::runtime::ContextSlotDirection::Set,
                                            .width = isoline::runtime::ContextSlotWidth::Bits64,
                                            .slot = 0 },
                                          std::array { Value { isoline::runtime::I64 { .bits = 12 } } },
                                          {});
        store.setContextSlots(second.data());
        CHECK(running->call(WriteSlots, valuesOf({ 5, 6 })).has_value());
        CHECK(running->call(ReadSlots, {}) == valuesOf({ 5, 6 }));
        if (interrupted)
        {
            store.interrupter()->interrupt();
            CHECK_FALSE(running->call(WriteSlots, valuesOf({ 0, 0 })).has_value());
        }
        store.setContextSlots(first.data());
        return HostOutcome {};
    };
    auto instance = compiled(ContextSlotThreadModule, contextSlotThreadOptions(first, host));
    running = instance.get();
    auto const argument = std::vector<Value> { isoline::runtime::I64 { .bits = 10 } };
    SECTION("that returned")
    {
        CHECK(instance->call(ReadAroundTheHost, argument) == valuesOf({ 12, 20 }));
    }
    SECTION("that trapped")
    {
        interrupted = true;
        CHECK_FALSE(instance->call(ReadAroundTheHost, argument).has_value());
    }
    CHECK(second == ThreadSlots { 5, 6 });
    instance->store().setContextSlots(nullptr);
    CHECK(first == ThreadSlots { 12, 20 });
}

TEST_CASE("Contract.everyPathReachesTheSlotsGeneratedCodeUses")
{
    // The built-ins called as functions, by the compiled executor and by an interpreter over the same store,
    // read what generated code wrote and write what it reads: there is one live copy.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto slots = ThreadSlots {};
    auto instance = compiled(ContextSlotThreadModule, contextSlotThreadOptions(slots));
    auto& store = instance->store();
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    // The imports' own addresses: ContextAccesses, in order, are the store's first functions.
    constexpr auto Get64Of0 = FuncAddr { 2 };
    constexpr auto Set32Of1 = FuncAddr { 5 };
    REQUIRE(instance->call(WriteSlots, valuesOf({ 0x1'0000'0002, ~uint64_t { 0 } })).has_value());
    auto const wide = std::vector<Value> { isoline::runtime::I64 { .bits = 0x1'0000'0002 } };
    CHECK(instance->invoke(Get64Of0, {}) == wide);
    auto read = std::vector<Value>(1);
    REQUIRE(isoline::runtime::invokeChecked(store, interpreter, Get64Of0, {}, read).outcome.has_value());
    CHECK(read == wide);

    REQUIRE(instance->invoke(Set32Of1, std::vector<Value> { i32(7) }).has_value());
    CHECK(instance->call(ReadSlots, {}) == valuesOf({ 0x1'0000'0002, 7 }));
    REQUIRE(isoline::runtime::invokeChecked(store, interpreter, Set32Of1, std::vector<Value> { i32(8) }, {})
                .outcome.has_value());
    CHECK(instance->call(ReadSlots, {}) == valuesOf({ 0x1'0000'0002, 8 }));
}

TEST_CASE("Contract.unboundExecutorWritesTheSlotsBack")
{
    // Slots generated code changed are the thread's again once the executor is gone, whatever then runs in
    // the store: here a second executor, which takes them over in its turn.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto const module = moduleOf(ContextSlotThreadModule);
    auto slots = ThreadSlots { 1, 2 };
    auto const options = contextSlotThreadOptions(slots);
    auto const code = isoline::execution::testing::compileModule(
        *module, hostConfig(Production, {}), nullptr, nullptr, {}, {}, options.contextSlots);
    REQUIRE(code.has_value());
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store =
        Store { HarnessLimits,
                isoline::runtime::StoreServices { .allocator = allocator,
                                                  .dispatchRows = isoline::runtime::testing::keptDispatchRows(
                                                      HarnessLimits.maxFunctionInstances) } };
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto const imports = options.imports(store);
    auto const callIn = [&](CompiledExecutor& executor, uint32_t codeIndex, std::vector<Value> const& args) {
        auto const instantiated = isoline::runtime::instantiate(store, executor, module, *code, imports);
        REQUIRE(instantiated.has_value());
        auto const address =
            store.moduleInstance(*instantiated).functions.at(module->module().imports.size() + codeIndex);
        auto results = std::vector<Value>(store.functionType(address).results.size());
        REQUIRE(isoline::runtime::invokeChecked(store, executor, address, args, results).outcome.has_value());
        return results;
    };
    auto const config = CompiledExecutorConfig { Production };
    {
        auto const executor = CompiledExecutor::create(config, HarnessLimits, bounds);
        REQUIRE(executor.has_value());
        callIn(**executor, WriteSlots, valuesOf({ 5, 6 }));
        CHECK(store.contextSlots() != slots.data());
    }
    CHECK(slots == ThreadSlots { 5, 6 });
    CHECK(store.contextSlots() == slots.data());
    auto const second = CompiledExecutor::create(config, HarnessLimits, bounds);
    REQUIRE(second.has_value());
    CHECK(callIn(**second, ReadSlots, {}) == valuesOf({ 5, 6 }));
}

TEST_CASE("Contract.CompiledExecutor.contextSlotCodeNeedsAThread", "[.contract]")
{
    using isoline::execution::ContextThreadCheck;
    if (!hostRunsCompiledCode()
        || isoline::execution::ThisBuildChecksContextThreads == ContextThreadCheck::Skipped)
        SKIP("this build runs no compiled code, or does not check its thread");
    isoline::runtime::testing::endAtContractViolation();
    auto slots = ThreadSlots {};
    auto instance = compiled(ContextSlotThreadModule, contextSlotThreadOptions(slots));
    instance->store().setContextSlots(nullptr);
    std::ignore = instance->call(ReadSlots, {});
    FAIL("SURVIVED: context slots read inline with no component thread");
}
