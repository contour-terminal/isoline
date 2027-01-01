// SPDX-License-Identifier: Apache-2.0
// Tail calls on x86-64 (P5b Decision D7), run and read: chains of tail calls in constant native stack, across
// instances and through stack-argument areas that grow and shrink, the context a cross-instance tail call
// leaves behind, the shadow stack they keep balanced, and every tail-call sequence the encoder emits,
// simulated instruction by instruction so that no write lands below the stack pointer.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/RequireShadowStacks.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace x64 = isoline::compiler::x86_64;

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::CodeBuffer;
using isoline::compiler::machine::CodeLabel;
using isoline::compiler::machine::ContextReload;
using isoline::compiler::machine::FrameLayout;
using isoline::compiler::machine::Hotness;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::ModuleLabels;
using isoline::compiler::machine::RegisterSet;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Value;

namespace
{

/// Whether this host runs the x86-64 code these cases compile.
[[nodiscard]] bool hostRunsX64Code() noexcept
{
    return hostRunsCompiledCode() && hostRuns(Architecture::X64);
}

/// The module whose exports the even-odd chain's main module imports: a table, and $odd, which tail-calls
/// back into the importer through that table's element 0.
constexpr auto OddProvider = std::string_view { R"((module
  (type $t (func (param i64) (result i64)))
  (table (export "table") 1 funcref)
  (func (export "odd") (type $t)
    (if (result i64) (i64.eqz (local.get 0))
      (then (i64.const 1))
      (else (return_call_indirect (type $t) (i64.sub (local.get 0) (i64.const 1)) (i32.const 0))))))
)" };

/// $even, which tail-calls the provider's $odd (a Wasm import of another instance), which tail-calls $even
/// back through the shared table: every other call of the chain crosses instances.
constexpr auto EvenMain = std::string_view { R"((module
  (type $t (func (param i64) (result i64)))
  (import "provider" "table" (table 1 funcref))
  (import "provider" "odd" (func $odd (type $t)))
  (elem (i32.const 0) $even)
  (func $even (type $t)
    (if (result i64) (i64.eqz (local.get 0))
      (then (i64.const 0))
      (else (return_call $odd (i64.sub (local.get 0) (i64.const 1)))))))
)" };

/// The text of @p count i64 parameters, or results.
[[nodiscard]] std::string i64s(std::string_view word, std::size_t count)
{
    auto text = std::string {};
    if (count != 0)
        text += std::format("({}", word);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        text += " i64";
    if (count != 0)
        text += ")";
    return text;
}

/// The arguments a link of the chain passes to a function of @p count parameters, from its own @p own:
/// each a different mix of its parameters and its position, so that a value that lands in another slot, or
/// is never copied, changes the result.
[[nodiscard]] std::string forwarded(std::size_t count, std::size_t own)
{
    auto text = std::string {};
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        text += std::format(" (i64.add (i64.mul (local.get {}) (i64.const {})) (i64.const {}))",
                            index % own,
                            (index % 7) + 2,
                            (index * 131) + 17);
    return text;
}

/// A chain of tail calls whose stack-argument areas are 0, 12, 0 and 40 words (System V's six integer
/// argument registers, five with a hidden result pointer): $f0 → $f12 → $g0 → $f40, which sums its
/// parameters, each weighted by its position. With @p results above two, the internal convention returns
/// past rax and rdx through the caller's area, whose pointer each link passes on unchanged. $drive calls the
/// chain from a loop, so that a caller's stack pointer that a callee popped wrongly ends the loop broken.
[[nodiscard]] std::string chainModule(std::size_t results)
{
    auto const registers = results > 2 ? std::size_t { 5 } : std::size_t { 6 };
    auto const small = registers;
    auto const twelve = registers + 12;
    auto const forty = registers + 40;
    auto resultsText = std::string { "(result" };
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, results))
        resultsText += " i64";
    resultsText += ")";
    auto text = std::string { "(module\n" };
    text += std::format(" (func $f0 {} {} (return_call $f12{}))\n",
                        i64s("param", small),
                        resultsText,
                        forwarded(twelve, small));
    text += std::format(" (func $f12 {} {} (return_call $g0{}))\n",
                        i64s("param", twelve),
                        resultsText,
                        forwarded(small, twelve));
    text += std::format(" (func $g0 {} {} (return_call $f40{}))\n",
                        i64s("param", small),
                        resultsText,
                        forwarded(forty, small));
    text += std::format(" (func $f40 {} {} (local $sum i64)\n", i64s("param", forty), resultsText);
    for (auto const index: std::views::iota(std::size_t { 0 }, forty))
        text += std::format(
            "  (local.set $sum (i64.add (local.get $sum) (i64.mul (local.get {}) (i64.const {}))))\n",
            index,
            index + 1);
    for (auto const index: std::views::iota(std::size_t { 0 }, results))
        text += std::format("  (i64.add (local.get $sum) (i64.const {}))\n", index * 1'000'003);
    text += " )\n";
    // $drive: the chain called (not tail-called) from a loop, every result folded into the sum.
    text += std::format(" (func $drive (param $n i64) (result i64) (local $acc i64)\n"
                        "  (loop $l\n"
                        "   (call $f0{})\n",
                        forwarded(small, 1));
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, results))
        text += "   (local.set $acc (i64.add (local.get $acc)))\n";
    text += "   (local.set $n (i64.sub (local.get $n) (i64.const 1)))\n"
            "   (br_if $l (i64.ne (local.get $n) (i64.const 0))))\n"
            "  (local.get $acc))\n)\n";
    return text;
}

/// The arguments of $f0 of a chain whose functions return @p results values.
[[nodiscard]] std::vector<Value> chainArguments(std::size_t results)
{
    auto arguments = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { results > 2 ? 5U : 6U }))
        arguments.emplace_back(I64 { .bits = (index * 0x1234'5678U) + 3 });
    return arguments;
}

/// A provider instance and a module instantiated beside it, in its store and through its executor, importing
/// the provider's exports in their order (CompiledInstance::instantiateBeside()).
struct Beside
{
    std::unique_ptr<CompiledInstance> provider; ///< The provider's instance, whose store both share.
    std::vector<isoline::runtime::FuncAddr>
        functions {}; ///< The second module's functions, its imports' first.
};

/// @p provider compiled for @p mode as an instance of @p options, and @p main beside it (Require: both are).
[[nodiscard]] Beside besideProvider(std::string_view provider,
                                    std::string_view main,
                                    ExecutionMode mode,
                                    InstanceOptions options = {})
{
    auto created = CompiledInstance::create(moduleOf(provider), hostConfig(mode, {}), std::move(options));
    REQUIRE(created.has_value());
    auto& instance = **created;
    auto imports = std::vector<isoline::runtime::ExternValue> {};
    for (auto const& [name, value]:
         instance.store().moduleInstance(instance.context().moduleInstance).exports)
        imports.push_back(value);
    auto functions = instance.instantiateBeside(moduleOf(main), std::move(imports));
    REQUIRE(functions.has_value());
    return Beside { .provider = std::move(*created), .functions = std::move(*functions) };
}

/// $even of EvenMain beside OddProvider: its second function, after the imported $odd.
constexpr auto Even = std::size_t { 1 };

} // namespace

TEST_CASE("X86_64TailCall.runsInConstantNativeStack")
{
    // 10^7 tail calls on a 256 KiB thread at a call depth of 50, every other one into another instance (a
    // return_call of a Wasm import, then a return_call_indirect back): only a jump in constant native stack,
    // and a frame released before the next is charged, finish it.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    constexpr auto Calls = uint64_t { 10'000'000 };
    // 256 KiB, or the build's small thread where its C++ frames above the entry take more (an instrumented
    // build's): 10^7 calls of even 16 bytes each would take 160 MB, past either, and Deterministic's native
    // limit is the grant, some 50 KiB below the entry.
    constexpr auto ThreadBytes =
        std::max(std::size_t { 256 } << 10U, isoline::runtime::testing::SmallStackBytes);
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        auto options = InstanceOptions {};
        options.limits.maxCallDepth = 50;
        options.limits.maxStackValues = 1'000;
        auto const beside = besideProvider(OddProvider, EvenMain, mode, options);
        auto& instance = *beside.provider;
        auto const even = beside.functions[Even];
        auto outcome = std::optional<std::expected<std::vector<Value>, Abrupt>> {};
        auto const ran = isoline::runtime::testing::runOnSmallStack(ThreadBytes, [&] {
            outcome = instance.invoke(even, std::vector<Value> { I64 { .bits = Calls } });
        });
        REQUIRE(ran.has_value());
        REQUIRE(outcome.has_value());
        CHECK(*outcome
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { .bits = 0 } } });
        CHECK((*outcome).has_value());
        CHECK(instance.store().chargedStackValues() == 0);
        // An odd count ends in the provider's $odd.
        CHECK(instance.invoke(even, std::vector<Value> { I64 { .bits = 1'001 } })
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { .bits = 1 } } });
    }
}

TEST_CASE("X86_64TailCall.stackArgumentAreaGrowsAndShrinks")
{
    // 0 → 12 → 0 → 40 words of stack arguments, each link a tail call that resizes the area its caller's
    // caller gave it, with and without a hidden result pointer, which every link passes on unchanged: the
    // results and the steps are the reference's, entered at the first link and at the second (whose entry
    // adapter passes twelve words), and called from a loop, whose stack pointer stays where it was.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    for (auto const results: { std::size_t { 1 }, std::size_t { 4 } })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            CAPTURE(results, mode);
            auto const module = moduleOf(chainModule(results));
            auto created = CompiledInstance::create(module, hostConfig(mode, {}));
            REQUIRE(created.has_value());
            auto& instance = **created;
            auto const first = chainArguments(results);
            auto twelve = std::vector<Value> {};
            for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { first.size() + 12 }))
                twelve.emplace_back(I64 { .bits = (index * 77) + 5 });
            for (auto const& [function, arguments]: std::to_array<std::pair<uint32_t, std::vector<Value>>>(
                     { { 0, first }, { 1, twelve }, { 4, std::vector<Value> { I64 { .bits = 100 } } } }))
            {
                CAPTURE(function);
                auto const reference = runReference(module, function, arguments);
                REQUIRE(reference.outcome.has_value());
                CHECK(instance.call(function, arguments) == reference.outcome);
                CHECK(instance.store().used(isoline::runtime::Limit::Steps) == reference.steps);
                CHECK(instance.store().chargedStackValues() == 0);
            }
        }
}

TEST_CASE("X86_64TailCall.rowContextEntersAsConfigured")
{
    // A call or tail call through a dispatch row (r10) enters the row's context as the compile asks
    // (CompileConfig::rowContextEntry), which RowContextEntryTable resolves with the speculation policy
    // (ruling docs/design/rulings/p5b/2026-12-17-same-instance-context-kept-by-default.md). By default
    // (SameInstanceKept) r14 is compared with the row's and moved only where it differs; AlwaysLoaded loads
    // it without a compare, and so does the strict policy (SpeculationBarrier::AfterClamp) whatever is asked.
    using isoline::compiler::RowContextEntry;
    using isoline::compiler::SpeculationBarrier;
    static_assert(isoline::compiler::layoutOf(isoline::compiler::FunctionDispatchField::Context).offset == 8);
    constexpr auto Compare = std::to_array<uint8_t>({ 0x4D, 0x3B, 0x72, 0x08 }); // cmp r14, [r10 + 8]
    constexpr auto Load = std::to_array<uint8_t>({ 0x4D, 0x8B, 0x72, 0x08 });    // mov r14, [r10 + 8]
    constexpr auto Calls = std::string_view { R"((module
  (type $step (func (param i64) (result i64)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $callee)
  (func $callee (type $step) (local.get 0))
  (func (export "call") (type $step)
    (i64.add (call_indirect $t (type $step) (local.get 0) (i32.const 0)) (local.get 0)))
  (func (export "tail") (type $step)
    (return_call_indirect $t (type $step) (local.get 0) (i32.const 0))))
)" };
    auto const codeFor = [&](SpeculationBarrier barrier, RowContextEntry entry) {
        auto config =
            isoline::execution::testing::configFor(Architecture::X64, ExecutionMode::Deterministic, {});
        config.speculationBarrier = barrier;
        config.rowContextEntry = entry;
        auto const code = isoline::execution::testing::compileModule(*moduleOf(Calls), config);
        REQUIRE(code.has_value());
        // The functions' code alone: a typed entry loads r14 from its record at the same offset.
        auto const& compiled = (*code)->compiled();
        auto bytes = std::vector<uint8_t> {};
        std::ranges::transform(std::span { compiled.code }.first(compiled.trampolineOffset),
                               std::back_inserter(bytes),
                               [](std::byte byte) { return std::to_integer<uint8_t>(byte); });
        return bytes;
    };
    auto const occurrences = [](std::vector<uint8_t> const& code, std::span<uint8_t const> instruction) {
        auto count = std::size_t { 0 };
        for (auto rest = std::ranges::search(code, instruction); !rest.empty();
             rest = std::ranges::search(std::ranges::subrange { rest.end(), code.end() }, instruction))
            ++count;
        return count;
    };
    struct Row
    {
        SpeculationBarrier barrier;
        RowContextEntry entry;
        std::size_t compares; ///< The call's and the tail call's, or none.
    };
    for (auto const& row: std::to_array<Row>({
             { SpeculationBarrier::None, RowContextEntry::SameInstanceKept, 2 },
             { SpeculationBarrier::None, RowContextEntry::AlwaysLoaded, 0 },
             { SpeculationBarrier::AfterClamp, RowContextEntry::SameInstanceKept, 0 },
         }))
    {
        CAPTURE(static_cast<int>(row.barrier), static_cast<int>(row.entry));
        auto const code = codeFor(row.barrier, row.entry);
        CHECK(occurrences(code, Compare) == row.compares);
        CHECK(occurrences(code, Load) == 2);
    }
    // The default is the kept one.
    CHECK(isoline::execution::testing::configFor(Architecture::X64, ExecutionMode::Deterministic, {})
              .rowContextEntry
          == RowContextEntry::SameInstanceKept);
}

TEST_CASE("X86_64TailCall.crossInstanceRestoresContext")
{
    // A (instance 1) calls B (instance 1), which return_call_indirects C of instance 2: C returns to A with
    // instance 2's context in r14, so A, whose module reloads its context after every call (P5b Decision D6),
    // reads its own global and memory, not instance 2's.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    constexpr auto Provider = std::string_view { R"((module
  (memory 1) (data (i32.const 8) "\de\00\00\00")
  (global $g (mut i32) (i32.const 222))
  (table (export "table") 1 funcref) (elem (i32.const 0) $c)
  (func $c (result i32) (i32.add (global.get $g) (i32.load (i32.const 8)))))
)" };
    constexpr auto Main = std::string_view { R"((module
  (type $t (func (result i32)))
  (import "provider" "table" (table 1 funcref))
  (memory 1) (data (i32.const 8) "\0b\00\00\00")
  (global $g (mut i32) (i32.const 111))
  (func $a (result i32)
    (i32.add (call $b) (i32.add (global.get $g) (i32.load (i32.const 8)))))
  (func $b (result i32) (return_call_indirect (type $t) (i32.const 0)))
  (func $chained (result i32)
    (i32.add (call $e) (i32.add (global.get $g) (i32.load (i32.const 8)))))
  (func $e (result i32) (return_call $b))
  (func $leafCaller (result i32)
    (i32.add (call $leaf) (i32.add (global.get $g) (i32.load (i32.const 8)))))
  (func $leaf (result i32) (i32.const 5)))
)" };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        CHECK(isoline::compiler::translation::contextReloadOf(*moduleOf(Main))
              == ContextReload::AfterEveryCall);
        auto const beside = besideProvider(Provider, Main, mode);
        // $a, the second module's first function (it imports none).
        CHECK(beside.provider->invoke(beside.functions[0], {})
              == std::expected<std::vector<Value>, Abrupt> {
                  std::vector<Value> { I32 { .bits = (222 + 0xde) + (111 + 0x0b) } } });
        // Through a direct tail call of $b: still reloaded (translation::contextOnReturnOf()).
        CHECK(beside.provider->invoke(beside.functions[2], {})
              == std::expected<std::vector<Value>, Abrupt> {
                  std::vector<Value> { I32 { .bits = (222 + 0xde) + (111 + 0x0b) } } });
        // A leaf callee returns with $leafCaller's context, which it reads without a reload.
        CHECK(beside.provider->invoke(beside.functions[4], {})
              == std::expected<std::vector<Value>, Abrupt> {
                  std::vector<Value> { I32 { .bits = 5 + 111 + 0x0b } } });
    }
}

TEST_CASE("X86_64TailCall.shadowStackBalanced", "[shadow-stack]")
{
    // On a shadow stack: tail calls of every kind (direct, to itself, through a table, of a host import,
    // resizing the stack-argument area) jump, so the shadow stack keeps the one return address their chain's
    // caller pushed; every ret then matches (a mismatch is #CP), a trap after them unwinds to the saved
    // pointer, and the instance runs on.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    isoline::execution::testing::requireShadowStacks();
    for (auto const results: { std::size_t { 1 }, std::size_t { 4 } })
    {
        auto created = CompiledInstance::create(moduleOf(chainModule(results)),
                                                hostConfig(ExecutionMode::Deterministic, {}));
        REQUIRE(created.has_value());
        CHECK((*created)->call(4, std::vector<Value> { I64 { .bits = 1'000 } }).has_value());
    }
    auto const beside = besideProvider(OddProvider, EvenMain, ExecutionMode::Deterministic);
    CHECK(beside.provider->invoke(beside.functions[Even], std::vector<Value> { I64 { .bits = 100'000 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I64 { .bits = 0 } } });
    constexpr auto Trapping = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table 1 funcref) (elem (i32.const 0) $down)
  (func $down (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (return_call_indirect (type $t) (i32.sub (local.get 0) (i32.const 1)) (i32.const 0)))
      (else unreachable)))
  (func $deep (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (i32.add (i32.const 1) (call $deep (i32.sub (local.get 0) (i32.const 1)))))
      (else (return_call $down (i32.const 1000)))))
  (func $ok (result i32) (i32.const 7)))
)" };
    auto trapping =
        CompiledInstance::create(moduleOf(Trapping), hostConfig(ExecutionMode::Deterministic, {}));
    REQUIRE(trapping.has_value());
    for ([[maybe_unused]] auto const attempt: { 1, 2 })
    {
        auto const trapped = (*trapping)->call(1, std::vector<Value> { I32 { .bits = 300 } });
        REQUIRE_FALSE(trapped.has_value());
        CHECK((*trapping)->call(2, {})
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { .bits = 7 } } });
    }
}

namespace
{

/// The words a simulated tail-call sequence starts from and must leave: what nothingWrittenBelowSp checks.
constexpr auto SavedFramePointer = uint64_t { 0xbbbb'0000 };
constexpr auto ReturnAddress = uint64_t { 0xaaaa'0000 };
constexpr auto StaleIncoming = uint64_t { 0xdead'0000 };
constexpr auto OutgoingWord = uint64_t { 0x1000'0000 };
constexpr auto SavedWord = uint64_t { 0x5000'0000 };
constexpr auto RowCode = uint64_t { 0x7777'0000 };
constexpr auto RowContext = uint64_t { 0x8888'0000 };

/// The rsp a simulated sequence starts at.
constexpr auto StackPointer = uint64_t { 0x10'0000 };

/// The bytes of spill slots a simulated frame has.
constexpr auto SpillBytes = uint64_t { 40 };

/// One tail-call sequence to simulate.
struct TailCase
{
    std::string_view name;
    x64::Pseudo pseudo;    ///< TailCallDirect or TailCallDispatched.
    x64::TailJump jump;    ///< How a direct one reaches its callee.
    uint32_t incoming = 0; ///< The function's own stack-argument bytes.
    uint32_t outgoing = 0; ///< The callee's.
    std::size_t saved = 0; ///< How many callee-saved registers the frame pushed.
    ContextReload reload = ContextReload::None;
    uint64_t spill = SpillBytes; ///< The bytes of its frame's spill slots.
};

/// The machine state a simulation runs on: the General registers and the words of memory written or set.
struct Simulation
{
    std::array<uint64_t, 16> registers {};
    std::map<uint64_t, uint64_t> memory {};
    std::vector<std::string> failures {};

    [[nodiscard]] uint64_t& reg(x64::Gpr gpr) { return registers[std::to_underlying(gpr)]; }

    [[nodiscard]] uint64_t addressOf(isoline::compiler::machine::MemoryOperand const& operand) const
    {
        REQUIRE(operand.base.kind == isoline::compiler::machine::RegisterKind::Physical);
        REQUIRE(operand.index.kind != isoline::compiler::machine::RegisterKind::Physical);
        return registers[operand.base.number] + static_cast<uint64_t>(operand.displacement);
    }

    [[nodiscard]] uint64_t load(uint64_t address)
    {
        auto const found = memory.find(address);
        if (found == memory.end())
        {
            failures.push_back(std::format("a read of an unset word at {:#x}", address));
            return 0;
        }
        return found->second;
    }
};

/// The General register number an operand names.
[[nodiscard]] std::size_t numberOf(MachineOperand const& operand)
{
    auto const* reg = std::get_if<isoline::compiler::machine::RegisterOperand>(&operand);
    REQUIRE(reg != nullptr);
    return reg->name.number;
}

/// One encoded tail-call sequence: its code, from its first byte, and the offset of its callee's label.
struct EncodedTail
{
    std::vector<uint8_t> code {};
    uint64_t callee = 0;     ///< Where the callee's label is bound: past the code.
    uint64_t totalBytes = 0; ///< The frame's size.
};

/// The callee-saved registers a simulated frame pushes, in push order.
constexpr auto SavedOrder = std::to_array({ x64::Gpr::Rbx, x64::Gpr::R12, x64::Gpr::R13 });

/// The rest of the frame a simulated sequence starts from: its context register, and the row it reads.
constexpr auto Context = uint64_t { 0xc0'0000 };
constexpr auto Row = uint64_t { 0x9'0000 };

/// @p tail encoded as FunctionEmitter emits it: one TailCallDirect or TailCallDispatched in a frame whose
/// outgoing area is what the selection reserves for it (twice the callee's area), and its out-of-line paths.
[[nodiscard]] EncodedTail encodeTail(TailCase const& tail)
{
    std::pmr::monotonic_buffer_resource memory {};
    auto function = MachineFunction { memory, tail.reload };
    auto const block = function.createBlock(Hotness::Normal);
    auto saved = RegisterSet {};
    for (auto const reg: SavedOrder | std::views::take(tail.saved))
        saved = saved.with(x64::physical(reg));
    auto const contextBytes = isoline::compiler::machine::contextSlotBytesOf(tail.reload);
    auto const outgoing = uint64_t { tail.outgoing } * 2;
    auto const above = (8 * tail.saved) + contextBytes + 16;
    auto const total = (outgoing + tail.spill + above + 15) / 16 * 16;
    auto const frame = FrameLayout { .totalBytes = total,
                                     .calleeSaved = saved,
                                     .outgoingBytes = outgoing,
                                     .spillOffset = outgoing,
                                     .spillBytes = tail.spill,
                                     .contextSlotBytes = contextBytes };
    auto const direct = tail.pseudo == x64::Pseudo::TailCallDirect;
    auto const arguments = x64::WasmInternalConvention.integerArguments.size()
                           + x64::WasmInternalConvention.floatArguments.size();
    auto const lead = direct ? x64::TailDirectLead : x64::TailDispatchedLead;
    auto operands = std::vector<MachineOperand>(lead + arguments + 1, x64::immediate(0));
    operands[0] = direct ? x64::immediate(0) : x64::physicalOperand(x64::Gpr::R10);
    if (direct)
        operands[1] = x64::immediate(std::to_underlying(tail.jump));
    auto const bytes = x64::tailCalleeOperands(lead);
    operands[bytes] = x64::immediate(tail.incoming);
    operands[bytes + 1] = x64::immediate(tail.outgoing);
    operands[lead + arguments] = isoline::compiler::machine::ClobberOperand {
        .convention = isoline::compiler::machine::Convention::WasmInternal
    };
    if (!direct)
        for (auto const value: { int64_t { 1 },
                                 int64_t { std::to_underlying(isoline::compiler::intermediate::Type::I64) },
                                 int64_t { std::to_underlying(isoline::compiler::intermediate::Type::I64) } })
            operands.push_back(x64::immediate(value));
    auto const instruction = function.append(block, x64::opcodeOf(tail.pseudo), operands);
    function.setEdges(block, {});
    auto buffer = CodeBuffer { memory };
    auto blockLabels = std::vector<CodeLabel> { buffer.createLabel() };
    auto const callee = buffer.createLabel();
    auto const functions = std::vector<CodeLabel> { callee };
    auto const labels = ModuleLabels { .functions = functions, .trapExit = buffer.createLabel() };
    auto assembler = x64::Assembler { buffer, blockLabels, nullptr };
    auto const conventions = x64::CallConventions { .internal = x64::internalConventionRow(tail.reload),
                                                    .host = x64::SystemVConvention,
                                                    .floats = x64::AllocatableFloat };
    auto emitter = x64::FunctionEmitter { assembler, function, frame, conventions, labels, memory };
    assembler.bind(blockLabels[0]);
    emitter.expand(instruction, std::nullopt, x64::ConditionFlags::Unknown);
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
    auto poll = isoline::compiler::CancellationPoll { interruption };
    REQUIRE(emitter.finish(poll).has_value());
    assembler.bind(labels.trapExit);
    auto const calleeOffset = buffer.offset();
    assembler.bind(callee);
    REQUIRE_FALSE(assembler.failure().has_value());
    REQUIRE(buffer.resolve().has_value());
    return EncodedTail { .code = { buffer.bytes().begin(), buffer.bytes().end() },
                         .callee = calleeOffset,
                         .totalBytes = total };
}

/// The state at @p tail's instruction: rsp at the frame's bottom, rbp at the saved rbp, every word of the
/// frame known.
[[nodiscard]] Simulation frameOf(TailCase const& tail, uint64_t totalBytes)
{
    auto state = Simulation {};
    auto const contextBytes = isoline::compiler::machine::contextSlotBytesOf(tail.reload);
    auto const outgoing = uint64_t { tail.outgoing } * 2;
    auto const rbp = StackPointer + totalBytes - 16;
    state.reg(x64::Gpr::Rsp) = StackPointer;
    state.reg(x64::Gpr::Rbp) = rbp;
    state.reg(x64::Gpr::R10) = Row;
    state.reg(x64::Gpr::R14) = Context;
    state.memory[rbp] = SavedFramePointer;
    state.memory[rbp + 8] = ReturnAddress;
    for (auto const word: std::views::iota(uint64_t { 0 }, uint64_t { tail.incoming } / 8))
        state.memory[rbp + 16 + (8 * word)] = StaleIncoming + word;
    if (contextBytes != 0)
        state.memory[rbp - 8] = Context;
    for (auto const index: std::views::iota(std::size_t { 0 }, tail.saved))
        state.memory[rbp - contextBytes - (8 * (index + 1))] = SavedWord + index;
    for (auto const word: std::views::iota(uint64_t { 0 }, (outgoing + SpillBytes) / 8))
        state.memory[StackPointer + (8 * word)] = OutgoingWord + word;
    using isoline::compiler::FunctionDispatchField;
    state.memory[Row + isoline::compiler::layoutOf(FunctionDispatchField::Code).offset] = RowCode;
    state.memory[Row + isoline::compiler::layoutOf(FunctionDispatchField::Context).offset] = RowContext;
    return state;
}

/// The memory operand at @p position of @p operands.
[[nodiscard]] isoline::compiler::machine::MemoryOperand const& memoryAt(
    std::span<MachineOperand const> operands, std::size_t position)
{
    auto const* address = std::get_if<isoline::compiler::machine::MemoryOperand>(&operands[position]);
    REQUIRE(address != nullptr);
    return *address;
}

/// Runs @p state through @p encoded from its first byte to the jump out, checking that every write lands at
/// or above rsp. A row's code is taken as not null.
/// @return Where the jump goes: the callee's offset, a register's value, or 0xf00d for a rip-relative entry.
[[nodiscard]] uint64_t runToTheJump(EncodedTail const& encoded, Simulation& state)
{
    auto const code = std::span<uint8_t const> { encoded.code };
    auto offset = uint64_t { 0 };
    for ([[maybe_unused]] auto const step: std::views::iota(0, 10'000))
    {
        REQUIRE(offset < code.size());
        auto const decoded = x64::decodeInstruction(code.subspan(offset));
        REQUIRE(decoded.has_value());
        auto const operands = decoded->explicitOperands();
        auto const next = offset + decoded->length;
        CAPTURE(offset, x64::textOf(*decoded));
        switch (decoded->mnemonic)
        {
            case x64::Mnemonic::Mov64RM:
                state.registers[numberOf(operands[0])] = state.load(state.addressOf(memoryAt(operands, 1)));
                break;
            case x64::Mnemonic::Mov64MR: {
                auto const address = state.addressOf(memoryAt(operands, 0));
                CHECK(address >= state.reg(x64::Gpr::Rsp));
                state.memory[address] = state.registers[numberOf(operands[1])];
            }
            break;
            case x64::Mnemonic::Lea64RM: {
                auto const* address = std::get_if<isoline::compiler::machine::MemoryOperand>(&operands[1]);
                auto const based =
                    address != nullptr
                    && address->base.kind == isoline::compiler::machine::RegisterKind::Physical;
                state.registers[numberOf(operands[0])] = based ? state.addressOf(*address) : 0xf00d;
            }
            break;
            case x64::Mnemonic::Pop64R:
                state.registers[numberOf(operands[0])] = state.load(state.reg(x64::Gpr::Rsp));
                state.reg(x64::Gpr::Rsp) += 8;
                break;
            case x64::Mnemonic::Test64RR:
            case x64::Mnemonic::Cmp64RM: // r14 against the row's context: it reads, writing nothing
            case x64::Mnemonic::Jcc: break;
            case x64::Mnemonic::Jmp: {
                auto const reached = next + static_cast<uint64_t>(decoded->relative);
                if (reached == encoded.callee)
                    return reached;
                offset = reached;
            }
                continue;
            case x64::Mnemonic::RexWJmp64R: return state.registers[numberOf(operands[0])];
            default: FAIL("an instruction no tail-call sequence emits"); break;
        }
        offset = next;
    }
    FAIL("no jump out");
    return 0;
}

} // namespace

TEST_CASE("X86_64TailCall.nothingWrittenBelowSp")
{
    // Every shape of tail-call sequence the encoder emits (direct, to itself, through a dispatch row; an area
    // kept, grown, shrunk, none; saved registers or none; a context slot or none), simulated instruction by
    // instruction from a frame whose words are known: no write lands below the stack pointer of its moment,
    // and the callee is entered with the stack its call needs: the return address at rsp, its stack arguments
    // above it as the caller stored them, the top of the area where the caller's caller left it, rbp and
    // every callee-saved register restored, and (through a row) r14 the row's context.
    auto const cases = std::to_array<TailCase>({
        { "registers only", x64::Pseudo::TailCallDirect, x64::TailJump::Relative, 0, 0, 0 },
        { "registers only, saves", x64::Pseudo::TailCallDirect, x64::TailJump::Relative, 0, 0, 3 },
        { "to itself", x64::Pseudo::TailCallDirect, x64::TailJump::Register, 0, 0, 2 },
        { "an area kept", x64::Pseudo::TailCallDirect, x64::TailJump::Relative, 32, 32, 1 },
        { "an area grown", x64::Pseudo::TailCallDirect, x64::TailJump::Relative, 0, 96, 2 },
        { "an area grown from one", x64::Pseudo::TailCallDirect, x64::TailJump::Relative, 16, 320, 0 },
        { "an area shrunk", x64::Pseudo::TailCallDirect, x64::TailJump::Relative, 320, 16, 3 },
        { "an area dropped, to itself", x64::Pseudo::TailCallDirect, x64::TailJump::Register, 48, 0, 1 },
        { "through a row", x64::Pseudo::TailCallDispatched, x64::TailJump::Register, 0, 0, 2 },
        { "through a row, grown", x64::Pseudo::TailCallDispatched, x64::TailJump::Register, 16, 64, 3 },
        { "through a row, shrunk", x64::Pseudo::TailCallDispatched, x64::TailJump::Register, 64, 16, 0 },
    });
    for (auto const& base: cases)
        for (auto const reload: { ContextReload::None, ContextReload::AfterEveryCall })
        {
            auto tail = base;
            tail.reload = reload;
            CAPTURE(tail.name, reload);
            auto const encoded = encodeTail(tail);
            auto state = frameOf(tail, encoded.totalBytes);
            auto const rbp = state.reg(x64::Gpr::Rbp);
            auto const target = runToTheJump(encoded, state);
            CHECK(state.failures.empty());
            // The callee's entry: what its call would have pushed and passed.
            auto const rsp = state.reg(x64::Gpr::Rsp);
            CHECK(state.memory[rsp] == ReturnAddress);
            CHECK(state.reg(x64::Gpr::Rbp) == SavedFramePointer);
            CHECK(rsp + 8 + tail.outgoing == rbp + 16 + tail.incoming);
            for (auto const word: std::views::iota(uint64_t { 0 }, uint64_t { tail.outgoing } / 8))
                CHECK(state.memory[rsp + 8 + (8 * word)] == OutgoingWord + word);
            for (auto const [index, reg]: core::views::enumerate(SavedOrder | std::views::take(tail.saved)))
                CHECK(state.reg(reg) == SavedWord + static_cast<uint64_t>(index));
            auto const throughRow = tail.pseudo == x64::Pseudo::TailCallDispatched;
            CHECK(state.reg(x64::Gpr::R14) == (throughRow ? RowContext : Context));
            if (throughRow)
                CHECK(target == RowCode);
            else
                CHECK(target
                      == (tail.jump == x64::TailJump::Register ? uint64_t { 0xf00d } : encoded.callee));
        }
}

namespace
{

/// What a call ended with.
using Called = std::expected<std::vector<Value>, Abrupt>;

/// A host function of @p parameters i64 parameters and @p results i64 results, each the parameters' sum plus
/// its position, added to @p store.
[[nodiscard]] isoline::runtime::ExternValue sumsHost(isoline::runtime::Store& store,
                                                     std::size_t parameters,
                                                     std::size_t results)
{
    auto type = isoline::binary::FuncType {};
    type.params.assign(parameters, isoline::binary::I64);
    type.results.assign(results, isoline::binary::I64);
    auto const address = store.addHostFunction(
        type,
        isoline::runtime::makeHostFunction([](isoline::runtime::HostContext& /*context*/,
                                              std::span<Value const> values,
                                              std::span<Value> out) noexcept -> std::expected<void, Abrupt> {
            auto sum = uint64_t { 0 };
            for (auto const& value: values)
                sum += std::get<I64>(value).bits;
            for (auto const index: std::views::iota(std::size_t { 0 }, out.size()))
                out[index] = I64 { .bits = sum + index };
            return {};
        }));
    REQUIRE(address.has_value());
    return isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address };
}

/// " i64" @p count times.
[[nodiscard]] std::string i64Words(std::size_t count)
{
    auto text = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        text += " i64";
    return text;
}

} // namespace

TEST_CASE("X86_64TailCall.hostPathLeavesAFramePastInt32Max")
{
    // A host function's path returns from the frame as the epilogue does (HostTailBody): an add gives a
    // frame back up to INT32_MAX, past it lea rsp, [rbp - 16], the two registers it pushed; then pop r12,
    // pop rbx, pop rbp, ret.
    constexpr auto Lea = std::to_array<uint8_t>({ 0x48, 0x8D, 0x65, 0xF0, 0x41, 0x5C, 0x5B, 0x5D, 0xC3 });
    auto tail = TailCase { .name = "through a row",
                           .pseudo = x64::Pseudo::TailCallDispatched,
                           .jump = x64::TailJump::Register,
                           .saved = 2 };
    auto const added = encodeTail(tail).code;
    CHECK(std::ranges::search(added, Lea).empty());
    tail.spill = uint64_t { 3 } << 30U;
    auto const loaded = encodeTail(tail).code;
    CHECK_FALSE(std::ranges::search(loaded, Lea).empty());
}

TEST_CASE("X86_64TailCall.hostImportCallsThenReturns")
{
    // A host import's row has no code: return_call of it, and return_call_indirect of it through a table,
    // call it with the frame released and return its results as the function's own (D7): four of them, the
    // last two through the result pointer the function was given and passed on (the host path keeps it across
    // its call); and nothing of the frame leaks over a deep loop of self tail calls that ends in one.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    constexpr auto Wat = std::string_view { R"((module
  (type $four (func (param i64) (result i64 i64 i64 i64)))
  (import "host" "four" (func $four (type $four)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $four)
  (func $direct (type $four) (return_call $four (i64.add (local.get 0) (i64.const 1))))
  (func $indirect (type $four) (return_call_indirect $t (type $four) (local.get 0) (i32.const 0)))
  (func $loop (type $four)
    (if (result i64 i64 i64 i64) (i64.eqz (local.get 0)) (then (return_call $four (i64.const 5)))
      (else (return_call $loop (i64.sub (local.get 0) (i64.const 1))))))
))" };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        auto options = InstanceOptions {};
        options.imports = [](isoline::runtime::Store& store) {
            return std::vector { sumsHost(store, 1, 4) };
        };
        auto created = CompiledInstance::create(moduleOf(Wat), hostConfig(mode, {}), options);
        REQUIRE(created.has_value());
        auto& instance = **created;
        auto const results = [](uint64_t sum) {
            return Called { std::vector<Value> { I64 { .bits = sum },
                                                 I64 { .bits = sum + 1 },
                                                 I64 { .bits = sum + 2 },
                                                 I64 { .bits = sum + 3 } } };
        };
        CHECK(instance.call(0, std::vector<Value> { I64 { .bits = 10 } }) == results(11));
        CHECK(instance.call(1, std::vector<Value> { I64 { .bits = 10 } }) == results(10));
        CHECK(instance.call(2, std::vector<Value> { I64 { .bits = 100'000 } }) == results(5));
        CHECK(instance.store().chargedStackValues() == 0);
    }
}

TEST_CASE("X86_64TailCall.oddAndReferenceStackArguments")
{
    // One stack word more or fewer than the caller received (9 i64 parameters: 3 words past the 6 registers,
    // the area padded to 32 bytes, which the callee pops whole) and a ref among the stack arguments, through
    // return_call and return_call_indirect, against the reference.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    constexpr auto Wat = std::string_view { R"((module
  (type $nine (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (type $withRef (func (param i64 i64 i64 i64 i64 i64 i64 i64 funcref i64) (result i64)))
  (table $t 2 funcref)
  (elem (table $t) (i32.const 0) func $nine $withRef)
  (func $nine (type $nine)
    (i64.add (local.get 8) (i64.mul (local.get 0) (i64.const 10))))
  (func $withRef (type $withRef)
    (i64.add (local.get 9) (select (result i64) (i64.const 100) (i64.const 7) (ref.is_null (local.get 8)))))
  (func (param i64) (result i64)
    (return_call $nine (local.get 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
      (i64.const 6) (i64.const 7) (i64.const 9)))
  (func (param i64) (result i64)
    (return_call_indirect $t (type $nine) (local.get 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4)
      (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 9) (i32.const 0)))
  (func (param i64) (result i64)
    (return_call_indirect $t (type $withRef) (i64.const 0) (i64.const 1) (i64.const 2) (i64.const 3)
      (i64.const 4) (i64.const 5) (i64.const 6) (i64.const 7) (ref.null func) (local.get 0) (i32.const 1)))
  (func (param i64) (result i64)
    (return_call $withRef (i64.const 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
      (i64.const 6) (i64.const 7) (table.get $t (i32.const 0)) (local.get 0)))
  (func $nineToWithRef (type $nine)
    (return_call $withRef (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
      (local.get 6) (local.get 7) (ref.null func) (local.get 8)))
  (func (param i64) (result i64)
    (return_call $nineToWithRef (local.get 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4)
      (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 8)))
))" };
    auto const module = moduleOf(Wat);
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        auto created = CompiledInstance::create(module, hostConfig(mode, {}));
        REQUIRE(created.has_value());
        for (auto const function: { 2U, 3U, 4U, 5U, 7U })
        {
            CAPTURE(function);
            auto const arguments = std::vector<Value> { I64 { .bits = 5 } };
            CHECK((*created)->call(function, arguments) == runReference(module, function, arguments).outcome);
        }
    }
}

TEST_CASE("X86_64TailCall.hostAndCrossInstanceStackArguments")
{
    // A return_call_indirect with stack arguments of a host import (its host path reads them where they lie
    // and returns the result), of another instance's function (a cross-instance tail call with stack
    // arguments) and of a function of its own; and plain call_indirects with stack arguments of a host
    // function and of a compiled one from one function, whose compiled path subtracts again what the callee
    // popped and whose host path pops nothing.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    constexpr auto Theirs = std::string_view { R"((module
  (func (export "wide") (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)
    (i64.add (local.get 11) (i64.mul (local.get 10) (i64.const 1000))))
))" };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        auto created = CompiledInstance::create(moduleOf(Theirs), hostConfig(mode, {}));
        REQUIRE(created.has_value());
        auto& theirs = **created;
        auto const host = sumsHost(theirs.store(), 12, 1);
        auto const& provider = theirs.store().moduleInstance(theirs.context().moduleInstance);
        auto const mine = std::format(R"((module
  (type $wide (func (param{0}) (result i64)))
  (import "theirs" "wide" (func $theirs (type $wide)))
  (import "host" "sum" (func $sum (type $wide)))
  (table $t 3 funcref)
  (elem (table $t) (i32.const 0) func $theirs $sum $local)
  (func $local (type $wide) (i64.sub (local.get 11) (local.get 10)))
  (func (param $element i32) (result i64)
    (return_call_indirect $t (type $wide) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
      (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9) (i64.const 10) (i64.const 11) (i64.const 12)
      (local.get $element)))
  (func (result i64)
    (i64.add
      (i64.add
        (call_indirect $t (type $wide) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
          (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9) (i64.const 10) (i64.const 11) (i64.const 12)
          (i32.const 1))
        (call_indirect $t (type $wide) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
          (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9) (i64.const 10) (i64.const 11) (i64.const 30)
          (i32.const 2)))
      (call_indirect $t (type $wide) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
        (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9) (i64.const 10) (i64.const 11) (i64.const 12)
        (i32.const 0))))
))",
                                      i64Words(12));
        auto const functions = theirs.instantiateBeside(
            moduleOf(mine),
            { { .kind = isoline::binary::ExternKind::Func, .address = provider.functions.at(0) }, host });
        REQUIRE(functions.has_value());
        auto const tail = [&](uint32_t element) {
            return theirs.invoke(functions->at(3), std::vector<Value> { I32 { .bits = element } });
        };
        auto const one = [](uint64_t value) {
            return Called { std::vector<Value> { I64 { .bits = value } } };
        };
        // Mine's functions: the two imports, $local, the tail caller, then the caller of call_indirects.
        CHECK(tail(0) == one(12 + (11 * 1000)));
        CHECK(tail(1) == one(78));
        CHECK(tail(2) == one(1));
        CHECK(theirs.invoke(functions->at(4), {}) == one(78 + 19 + (12 + (11 * 1000))));
        // A hundred times in a row: a frame that pops wrong drifts rsp and crashes or corrupts its saves.
        for ([[maybe_unused]] auto const round: std::views::iota(0, 100))
            REQUIRE(tail(1) == one(78));
    }
}

TEST_CASE("X86_64TailCall.onlyACalleePopRowPopsItsStackArguments")
{
    // P5b Decision D7: under the internal convention, callee-pop, a callee takes its stack arguments off as
    // it returns; under a host one, caller-pop, it takes none, however many it has.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const arguments = std::vector(10, isoline::compiler::intermediate::Type::I64);
    // Six go in registers; the other four take 8 bytes each.
    CHECK(x64::poppedBytesOf(x64::WasmInternalConvention, arguments, {}, memory) == 32);
    CHECK(x64::poppedBytesOf(x64::SystemVConvention, arguments, {}, memory) == 0);
    CHECK(x64::poppedBytesOf(x64::Windows64Convention, arguments, {}, memory) == 0);
}

TEST_CASE("X86_64TailCall.poppedBytesPastTheCapAreRefused")
{
    // x86-64's ret imm16 pops at most X64PoppedBytesLimit bytes of the caller's stack arguments: a function
    // of more (8'200 i64 parameters, under raised DecodeLimits as a fuzzer's module may have them) is refused
    // FrameTooLarge naming the cap, a limit, never a Require; one of exactly as many as fit compiles. arm64
    // pops any size, so it compiles both. Compiled for each target on any host, never run.
    auto const moduleOfParameters = [](std::size_t parameters) {
        auto builder = isoline::binary::testing::ModuleBuilder {};
        builder.type(isoline::binary::FuncType { .params = std::vector(parameters, isoline::binary::I64),
                                                 .results = {} });
        builder.function(0, {}, {});
        auto limits = isoline::binary::DecodeLimits {};
        limits.maxParams = 10'000;
        auto loaded =
            isoline::validate::ValidatedModule::load(builder.build(), isoline::FeatureSet::all(), limits);
        REQUIRE(loaded.has_value());
        return std::move(*loaded);
    };
    auto const compileFor = [](Architecture architecture, isoline::validate::ValidatedModule const& module) {
        auto const config =
            isoline::execution::testing::configFor(architecture, ExecutionMode::Production, {});
        auto const target = isoline::compiler::machine::createTarget(config.target);
        REQUIRE(target.has_value());
        auto arena =
            isoline::runtime::CountingArena { uint64_t { 1 } << 32U, *std::pmr::new_delete_resource() };
        auto const cancellation = isoline::compiler::CompileCancellation {};
        return isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(module, {});
    };
    // Six of the parameters go in registers; the rest take 8 bytes each, the area rounded up to 16.
    constexpr auto Registers = std::size_t { 6 };
    constexpr auto Fitting = Registers + (std::size_t { x64::X64PoppedBytesLimit } / 16 * 16 / 8);
    auto const past = moduleOfParameters(8'200);
    auto const refused = compileFor(Architecture::X64, *past);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == isoline::compiler::CompileErrorCode::FrameTooLarge);
    CHECK(refused.error().function == 0);
    CHECK(refused.error().requested == (8'200 - Registers) * 8);
    CHECK(refused.error().limit == x64::X64PoppedBytesLimit);
    CHECK(isoline::compiler::compileErrorRow(refused.error().code).limit
          == isoline::compiler::ImplementationLimit::Yes);
    CHECK(compileFor(Architecture::Arm64, *past).has_value());
    auto const fitting = moduleOfParameters(Fitting);
    CHECK(compileFor(Architecture::X64, *fitting).has_value());
    CHECK(compileFor(Architecture::Arm64, *fitting).has_value());
}

namespace
{

/// A module whose functions reload their context (a return_call_indirect makes it AfterEveryCall, P5b
/// Decision D6), so that every frame has x86-64's context slot, [rbp - 8], pushed before the callee-saved
/// registers: $keep1 … $keep9 each keep that many values live across a call, which takes 1, 2 or 3 of rbx,
/// r12 and r13 (an odd and an even count of saves) and past three spill the rest (an odd and an even count of
/// 8-byte slots), each frame's size rounded to 16 around the slot, the saves and the spills together.
[[nodiscard]] std::string contextSlotShapesModule()
{
    auto text = std::string {
        "(module\n (type $t (func (param i64) (result i64)))\n (table 1 funcref)\n"
        " (elem (i32.const 0) $id)\n"
        " (func $id (type $t) (local.get 0))\n"
        " (func $tail (type $t) (return_call_indirect (type $t) (local.get 0) (i32.const 0)))\n"
    };
    for (auto const kept: std::views::iota(1, 10))
    {
        text += std::format(" (func $keep{} (param $a i64) (result i64)", kept);
        for (auto const index: std::views::iota(0, kept))
            text += std::format(" (local $v{} i64)", index);
        text += "\n";
        for (auto const index: std::views::iota(0, kept))
            text += std::format(
                "  (local.set $v{0} (i64.mul (local.get $a) (i64.const {1})))\n", index, index + 3);
        text += "  (local.set $a (call $tail (local.get $a)))\n  (local.get $a)\n";
        for (auto const index: std::views::iota(0, kept))
            text += std::format("  (local.get $v{}) i64.add\n", index);
        text += " )\n";
    }
    return text + ")\n";
}

} // namespace

TEST_CASE("X86_64TailCall.contextSlotFramesOfEveryShape")
{
    // #201's arm64 frame-layout bug, checked on x86-64: a frame with the context slot, an odd or even count
    // of saves and an odd or even count of spill slots. x86-64 pushes the slot ([rbp - 8]) and the saves 8
    // bytes each (StackRule::saveAreaAlignment 1) and rounds the frame to 16 once, around all of them, so
    // every shape compiles and runs as the reference does, its context reloaded after the call.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    auto const module = moduleOf(contextSlotShapesModule());
    REQUIRE(isoline::compiler::translation::contextReloadOf(*module) == ContextReload::AfterEveryCall);
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        auto created = CompiledInstance::create(module, hostConfig(mode, {}));
        REQUIRE(created.has_value());
        for (auto const function: std::views::iota(uint32_t { 2 }, uint32_t { 11 }))
        {
            CAPTURE(function);
            auto const arguments = std::vector<Value> { I64 { .bits = 7 } };
            CHECK((*created)->call(function, arguments) == runReference(module, function, arguments).outcome);
        }
    }
}

TEST_CASE("X86_64TailCall.directCallsKeepTheContextOnlyWhereItCannotChange")
{
    // Two instances that call each other, in a module that reloads its context after every call (P5b
    // Decision D7). A direct call skips the reload only where its callee returns with the caller's context
    // (translation::contextOnReturnOf()). Each case calls one same-module function and then reads the
    // caller's own global and memory, which a wrong r14 would read in the provider instead:
    // - a callee ending in a tail call that crosses instances (return_call_ref, return_call of an import,
    //   return_call_indirect), or reaching one through a direct return_call: the call reloads;
    // - a callee calling an import that throws in the provider, caught in the caller: the landing pad
    // reloads;
    // - a callee calling a host import that re-enters the provider and returns: the callee's own call
    //   restores its context, so the caller's call needs no reload, and reads its own values.
    if (!hostRunsX64Code())
        SKIP("the code is x86-64's");
    constexpr auto Provider = std::string_view { R"((module
  (type $t (func (result i32)))
  (import "host" "h" (func $h (type $t)))
  (memory 1) (data (i32.const 8) "\de\00\00\00")
  (global $g (mut i32) (i32.const 222))
  (tag $e)
  (table $tab 1 funcref) (elem (table $tab) (i32.const 0) func $c)
  (func $c (type $t) (i32.add (global.get $g) (i32.load (i32.const 8))))
  (func $thrower (type $t) (throw $e))
  (export "e" (tag $e)) (export "table" (table $tab)) (export "c" (func $c)) (export "thrower" (func $thrower))
  (export "h" (func $h)))
)" };
    constexpr auto Main = std::string_view { R"((module
  (type $t (func (result i32)))
  (import "p" "e" (tag $e))
  (import "p" "table" (table 1 funcref))
  (import "p" "c" (func $c (type $t)))
  (import "p" "thrower" (func $thrower (type $t)))
  (import "p" "h" (func $h (type $t)))
  (memory 1) (data (i32.const 8) "\0b\00\00\00")
  (global $g (mut i32) (i32.const 111))
  (elem declare func $c)
  (func $own (type $t) (i32.add (global.get $g) (i32.load (i32.const 8))))
  (func $viaRef (type $t) (return_call_ref $t (ref.func $c)))
  (func $viaImport (type $t) (return_call $c))
  (func $viaIndirect (type $t) (return_call_indirect (type $t) (i32.const 0)))
  (func $chain (type $t) (return_call $viaRef))
  (func $throwsVia (type $t) (call $thrower))
  (func $viaHost (type $t) (call $h))
  (func (export "ref") (type $t) (i32.add (call $viaRef) (i32.add (global.get $g) (i32.load (i32.const 8)))))
  (func (export "import") (type $t)
    (i32.add (call $viaImport) (i32.add (global.get $g) (i32.load (i32.const 8)))))
  (func (export "indirect") (type $t)
    (i32.add (call $viaIndirect) (i32.add (global.get $g) (i32.load (i32.const 8)))))
  (func (export "chain") (type $t) (i32.add (call $chain) (i32.add (global.get $g) (i32.load (i32.const 8)))))
  (func (export "catch") (type $t)
    (block $caught (try_table (catch $e $caught) (drop (call $throwsVia))))
    (i32.add (global.get $g) (i32.load (i32.const 8))))
  (func (export "host") (type $t) (i32.add (call $viaHost) (i32.add (global.get $g) (i32.load (i32.const 8))))))
)" };
    using isoline::compiler::machine::ContextOnReturn;
    using enum ContextOnReturn;
    CHECK(isoline::compiler::translation::contextOnReturnOf(*moduleOf(Main))
          == std::vector<ContextOnReturn> { Kept,
                                            MayDiffer,
                                            MayDiffer,
                                            MayDiffer,
                                            MayDiffer,
                                            Kept,
                                            Kept,
                                            Kept,
                                            Kept,
                                            Kept,
                                            Kept,
                                            Kept,
                                            Kept });
    constexpr auto Provided = uint32_t { 222 + 0xde };
    constexpr auto Owned = uint32_t { 111 + 0x0b };
    // The main module's functions: its three function imports, then its own in order.
    constexpr auto First = std::size_t { 3 + 7 };
    struct Case
    {
        std::string_view name; ///< The export.
        uint32_t result;       ///< What it returns.
    };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        // The host import re-enters the provider's $c, whose address is known once the provider is made.
        auto const provided = std::make_shared<std::optional<isoline::runtime::FuncAddr>>();
        auto options = InstanceOptions {};
        options.imports = [provided](isoline::runtime::Store& store) {
            auto type = isoline::binary::FuncType {};
            type.results.assign(1, isoline::binary::I32);
            auto const address = store.addHostFunction(
                type,
                isoline::runtime::makeHostFunction(
                    [provided](isoline::runtime::HostContext& context,
                               std::span<Value const> /*values*/,
                               std::span<Value> out) noexcept -> std::expected<void, Abrupt> {
                        return context.invoke(**provided, {}, out);
                    }));
            REQUIRE(address.has_value());
            return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                                 .address = *address } };
        };
        auto const beside = besideProvider(Provider, Main, mode, std::move(options));
        *provided =
            beside.provider->store().moduleInstance(beside.provider->context().moduleInstance).functions[1];
        for (auto const [index, test]:
             core::views::enumerate(std::to_array<Case>({ { "ref", Provided + Owned },
                                                          { "import", Provided + Owned },
                                                          { "indirect", Provided + Owned },
                                                          { "chain", Provided + Owned },
                                                          { "catch", Owned },
                                                          { "host", Provided + Owned } })))
        {
            CAPTURE(test.name);
            CHECK(beside.provider->invoke(beside.functions[First + static_cast<std::size_t>(index)], {})
                  == Called { std::vector<Value> { I32 { .bits = test.result } } });
        }
    }
}
