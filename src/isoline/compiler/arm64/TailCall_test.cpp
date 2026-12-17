// SPDX-License-Identifier: Apache-2.0
// Tail calls on arm64 (P5b Task 7, Decision D7): the arm64 mirrors of x86-64's tail-call cases. Executed
// where the host runs arm64 code (natively, or under qemu-user: scripts/arm64-cross.sh) and compiled, then
// skipped, elsewhere; the shape of the emitted sequences is read on every host, for each OS's row (SystemV's
// pads and signing among them, whose execution needs qemu -cpu max: Arm64TailCall.* in Hardening_test.cpp).

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/CodeBytes.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/RequireShadowStacks.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::compiler::CompiledCode;
using isoline::compiler::arm64::codeWordAt;
using isoline::compiler::arm64::HardeningError;
using isoline::compiler::arm64::HardeningFailure;
using isoline::compiler::arm64::hardeningFor;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::arm64::verifyTailBranches;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::testing::codeOf;
using isoline::compiler::machine::testing::putWord;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

constexpr auto Deterministic = isoline::runtime::ExecutionMode::Deterministic;

using Called = std::expected<std::vector<Value>, Abrupt>;

/// @p module compiled for arm64 and instantiated with @p options; compiled, then skipped, on a host that runs
/// no arm64 code.
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(
    std::shared_ptr<isoline::validate::ValidatedModule const> const& module, InstanceOptions options = {})
{
    auto const config = configFor(Architecture::Arm64, Deterministic, {});
    if (!hostRuns(Architecture::Arm64))
    {
        REQUIRE(compileModule(*module, config).has_value());
        SKIP("the code is arm64's");
    }
    auto instance = CompiledInstance::create(module, config, std::move(options));
    if (!instance)
        UNSCOPED_INFO("refused: " << describe(instance.error()));
    REQUIRE(instance.has_value());
    return std::move(*instance);
}

/// The code of @p wat compiled for arm64 under @p abi's row, on any host, under @p barrier's speculation
/// policy, its calls through rows entering their context as @p rowContext asks.
[[nodiscard]] CompiledCode codeFor(
    std::string_view wat,
    OperatingSystemAbi abi,
    isoline::compiler::SpeculationBarrier barrier = isoline::compiler::SpeculationBarrier::None,
    isoline::compiler::RowContextEntry rowContext = isoline::compiler::RowContextEntry::AlwaysLoaded)
{
    auto config = configFor(Architecture::Arm64, Deterministic, {});
    config.target.abi = abi;
    config.speculationBarrier = barrier;
    config.rowContextEntry = rowContext;
    auto const code = compileModule(*moduleOf(wat), config);
    if (!code)
        UNSCOPED_INFO("refused: " << describe(code.error()));
    REQUIRE(code.has_value());
    return (*code)->compiled();
}

/// The results @p values, as a call's.
[[nodiscard]] Called resultsOf(std::vector<Value> values)
{
    return Called { std::move(values) };
}

/// The trap @p called ended with; none for any other ending.
[[nodiscard]] std::optional<TrapCode> trapOf(Called const& called)
{
    if (called)
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&called.error());
    if (trap == nullptr)
        return std::nullopt;
    return trap->code;
}

/// The words of @p code, one per instruction (and per jump-table entry).
[[nodiscard]] std::vector<uint32_t> wordsOf(CompiledCode const& code)
{
    auto words = std::vector<uint32_t> {};
    auto const bytes = std::as_bytes(std::span { code.code });
    for (auto const word: std::views::iota(std::size_t { 0 }, bytes.size() / 4))
        words.push_back(codeWordAt(bytes, word * 4));
    return words;
}

/// The word of a row whose fields are all fixed.
[[nodiscard]] uint32_t wordOf(Mnemonic form)
{
    return isoline::compiler::arm64::patternOf(isoline::compiler::arm64::encodingRow(form)).value;
}

/// Whether @p word is of @p form, its operand fields aside.
[[nodiscard]] bool isForm(uint32_t word, Mnemonic form)
{
    auto const pattern = isoline::compiler::arm64::patternOf(isoline::compiler::arm64::encodingRow(form));
    return (word & pattern.mask) == pattern.value;
}

constexpr auto Sp = uint32_t { 31 };
constexpr auto BranchX16 = uint32_t { 0xD61F'0200 }; ///< br x16.

/// mov x16, x<source> (orr x16, xzr, x<source>).
[[nodiscard]] constexpr uint32_t moveIntoX16(uint32_t source) noexcept
{
    return 0xAA00'03F0U | (source << 16);
}

/// A loop of @p count steps that ends in tail calls alone: by return_call of itself, through a table
/// (return_call_indirect) and through a reference (return_call_ref), each counting down a 64-bit value.
constexpr auto Loops = std::string_view { R"((module
  (type $step (func (param i64 i64) (result i64)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $indirect)
  (elem declare func $reference)
  (func $direct (export "direct") (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 1))
      (else (return_call $direct (i64.sub (local.get 0) (i64.const 1)) (i64.add (local.get 1) (i64.const 3))))))
  (func $indirect (export "indirect") (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 1))
      (else (return_call_indirect $t (type $step)
               (i64.sub (local.get 0) (i64.const 1)) (i64.add (local.get 1) (i64.const 5)) (i32.const 0)))))
  (func $reference (export "reference") (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 1))
      (else (return_call_ref $step
               (i64.sub (local.get 0) (i64.const 1)) (i64.add (local.get 1) (i64.const 7))
               (ref.func $reference)))))
))" };

/// Functions of 0, 4 and 12 stack arguments (8 General and 8 Float ones in registers), tail-calling each
/// other in a cycle, so that the incoming area grows and shrinks along it; each folds every argument into the
/// sum it passes on, so that a misplaced one changes the result.
constexpr auto StackArguments = std::string_view { R"((module
  (func $none (export "none") (param $n i64) (param $s i64) (result i64)
    (if (result i64) (i64.eqz (local.get $n)) (then (local.get $s))
      (else (return_call $twelve (i64.sub (local.get $n) (i64.const 1))
        (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5) (i64.const 6)
        (i64.add (local.get $s) (i64.const 7)) (i64.const 8) (i64.const 9) (i64.const 10) (i64.const 11)
        (f64.const 1) (f64.const 2) (f64.const 3) (f64.const 4) (f64.const 5) (f64.const 6) (f64.const 7)
        (f64.const 8) (f64.const 9) (f64.const 10) (f64.const 11) (f64.const 12)))))
  (func $twelve (param $n i64) (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
                (param f64 f64 f64 f64 f64 f64 f64 f64 f64 f64 f64 f64) (result i64)
    (return_call $four (local.get $n)
      (i64.add (i64.add (i64.add (local.get 1) (local.get 2)) (i64.add (local.get 3) (local.get 4)))
               (i64.add (i64.add (local.get 5) (local.get 6)) (i64.add (local.get 7) (local.get 8))))
      (i64.add (i64.add (local.get 9) (local.get 10)) (local.get 11))
      (i64.trunc_f64_s (f64.add (f64.add (local.get 12) (local.get 23)) (local.get 22)))
      (i64.const 0) (i64.const 0) (i64.const 0) (i64.const 0)
      (i64.const 100) (i64.const 200) (i64.const 300) (i64.const 400)))
  (func $four (param $n i64) (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)
    (return_call $none (local.get $n)
      (i64.add (i64.add (i64.add (local.get 1) (local.get 2)) (local.get 3))
               (i64.add (i64.add (local.get 8) (local.get 9)) (i64.add (local.get 10) (local.get 11))))))
))" };

/// Writes of the stack by a tail call's argument move up to its branch, simulated over the words: sp and the
/// registers it computes, relative to sp at the move's start; every word written checked against sp at its
/// store and again after every later move of sp, up to the branch, so that no argument is ever below sp.
struct TailWrites
{
    std::size_t sequences = 0; ///< Tail sequences with stack arguments seen.
    std::size_t stores = 0;    ///< Their stores.
    std::size_t belowSp = 0;   ///< Stores below sp at their store or at any instruction after it.
    std::size_t spMoves = 0;   ///< sp's moves between the first store and the branch.
};

/// The add/sub immediate of @p word, shifted: its bits 10–21, by 12 where bit 22 says so.
[[nodiscard]] int64_t arithmeticImmediateOf(uint32_t word)
{
    auto const value = static_cast<int64_t>((word >> 10) & 0xFFF);
    return ((word >> 22) & 1) != 0 ? value << 12 : value;
}

/// The pair offset of an ldp/stp @p word, in bytes.
[[nodiscard]] int64_t pairOffsetOf(uint32_t word)
{
    auto const raw = static_cast<int64_t>((word >> 15) & 0x7F);
    return (raw >= 64 ? raw - 128 : raw) * 8;
}

/// One tail sequence of @p words simulated from its cursors' setting at @p start up to its branch, into
/// @p writes.
void simulateTailSequence(std::span<uint32_t const> words, std::size_t start, TailWrites& writes)
{
    auto sp = int64_t { 0 };
    auto registers = std::array<std::optional<int64_t>, 32> {};
    auto written = std::vector<int64_t> {};
    auto const checkAll = [&] {
        writes.belowSp += static_cast<std::size_t>(
            std::ranges::count_if(written, [&](int64_t address) { return address < sp; }));
    };
    auto const valueOf = [&](uint32_t reg) -> std::optional<int64_t> {
        return reg == Sp ? std::optional { sp } : registers[reg];
    };
    for (auto const word: words.subspan(start))
    {
        if (word == BranchX16 || isForm(word, Mnemonic::B))
            return;
        auto const destination = word & 0x1F;
        auto const source = (word >> 5) & 0x1F;
        if (isForm(word, Mnemonic::AddImmediateX) || isForm(word, Mnemonic::SubImmediateX))
        {
            auto const sign = isForm(word, Mnemonic::AddImmediateX) ? 1 : -1;
            auto const value = valueOf(source).transform(
                [&](int64_t base) { return base + (sign * arithmeticImmediateOf(word)); });
            if (destination != Sp)
            {
                registers[destination] = value;
                continue;
            }
            REQUIRE(value.has_value());
            sp = *value;
            writes.spMoves += written.empty() ? 0 : 1;
            checkAll();
            continue;
        }
        if (isForm(word, Mnemonic::LdpXPreIndex) || isForm(word, Mnemonic::StpXPreIndex))
        {
            REQUIRE(registers[source].has_value());
            *registers[source] += pairOffsetOf(word);
            if (isForm(word, Mnemonic::StpXPreIndex))
            {
                ++writes.stores;
                written.push_back(*registers[source]);
                written.push_back(*registers[source] + 8);
                checkAll();
            }
            continue;
        }
        // Nothing else up to the branch writes the stack or moves sp by another form: no store of any other
        // form, no sp move through a register (a frame this small needs none).
        CHECK_FALSE(isForm(word, Mnemonic::StrX));
        CHECK_FALSE(isForm(word, Mnemonic::StpX));
        CHECK_FALSE(((isForm(word, Mnemonic::AddExtendedX) || isForm(word, Mnemonic::SubExtendedX))
                     && destination == Sp));
    }
}

/// Every tail sequence of @p code that moves stack arguments (its cursors x12 and x13 set from sp, then
/// ldp x16, x17, [x12, #-16]!), simulated from the cursors' setting up to its branch.
[[nodiscard]] TailWrites tailWritesOf(CompiledCode const& code)
{
    auto writes = TailWrites {};
    auto const words = wordsOf(code);
    auto const firstLoad = wordOf(Mnemonic::LdpXPreIndex) | 16U | (17U << 10) | (12U << 5) | (0x7EU << 15);
    auto const setsCursor = [](uint32_t word) {
        return isForm(word, Mnemonic::AddImmediateX) && ((word & 0x1F) == 12 || (word & 0x1F) == 13);
    };
    for (auto const index: std::views::iota(std::size_t { 1 }, words.size()))
    {
        if (words[index] != firstLoad || !setsCursor(words[index - 1]))
            continue;
        ++writes.sequences;
        auto start = index;
        while (start > 0 && setsCursor(words[start - 1]))
            --start;
        simulateTailSequence(words, start, writes);
    }
    return writes;
}

} // namespace

TEST_CASE("Arm64TailCall.runsInConstantNativeStack")
{
    // A million tail calls of each form, far past the call depth (500) and the native stack the harness
    // grants: each releases its frame before it enters the next, so neither grows.
    auto instance = compiled(moduleOf(Loops));
    constexpr auto Steps = uint64_t { 1'000'000 };
    for (auto const& [function, step]: { std::pair { 0U, 3U }, std::pair { 1U, 5U }, std::pair { 2U, 7U } })
    {
        CAPTURE(function);
        CHECK(instance->call(function, std::vector<Value> { I64 { Steps }, I64 { 1 } })
              == resultsOf({ I64 { 1 + (step * Steps) } }));
    }
}

TEST_CASE("Arm64TailCall.stackArgumentAreaGrowsAndShrinks")
{
    // 0 → 12 → 4 → 0 stack arguments around a cycle, a hundred thousand times: each callee finds its
    // arguments where its caller's caller would have put them, and pops them as it returns.
    auto const module = moduleOf(StackArguments);
    auto instance = compiled(module);
    // Every round adds the same to the sum: a hundred thousand of them add a hundred thousand times one's.
    auto const once = runReference(module, 0, std::vector<Value> { I64 { 1 }, I64 { 0 } }).outcome;
    REQUIRE(once.has_value());
    auto const perRound = std::get<I64>(once->at(0)).bits;
    for (auto const steps: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 2 }, uint64_t { 100'000 } })
    {
        CAPTURE(steps);
        auto const arguments = std::vector<Value> { I64 { steps }, I64 { 0 } };
        auto const called = instance->call(0, arguments);
        CHECK(called == resultsOf({ I64 { steps * perRound } }));
        if (steps <= 2)
            CHECK(called == runReference(module, 0, arguments).outcome);
    }
}

TEST_CASE("Arm64TailCall.nothingWrittenBelowSp")
{
    // The stack arguments move into the caller's incoming area from the top down, every store at or above sp,
    // and sp never rises past one of them before the branch (P5b Decision D7; #79's review, B1: a handler
    // without SA_ONSTACK writes below sp), for every OS's row: simulated over the emitted words of each
    // sequence, $none's passing more than came in (0 → 8 words) and $twelve's fewer (8 → 4).
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple, OperatingSystemAbi::Windows })
    {
        CAPTURE(std::to_underlying(abi));
        auto const writes = tailWritesOf(codeFor(StackArguments, abi));
        CHECK(writes.sequences == 2); // $none's and $twelve's: $four passes none
        CHECK(writes.stores > 0);
        CHECK(writes.spMoves > 0);
        CHECK(writes.belowSp == 0);
    }
}

TEST_CASE("Arm64TailCall.branchesThroughX16")
{
    // A dispatched tail call branches by br x16, its target moved there right before it from x11, the last
    // write of x16; under SystemV's row autiasp precedes it with only sp's move between. A branch through any
    // other register (x9) would be BTYPE 11, which no bti c or paciasp accepts: the verifier refuses it, and
    // so does it a scratch write between the move and the br.
    auto const code = codeFor(Loops, OperatingSystemAbi::SystemV);
    auto const words = wordsOf(code);
    auto branches = std::size_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 1 }, words.size()))
    {
        // Every br is through x16 (a tail call's) or x17 (a jump table's): BTYPE 01.
        auto const isBr = (words[index] & 0xFFFF'FC1FU) == 0xD61F'0000U;
        auto const branchRegister = (words[index] >> 5) & 0x1FU;
        CHECK((!isBr || branchRegister == 16 || branchRegister == 17));
        if (words[index] != BranchX16)
            continue;
        ++branches;
        CHECK(words[index - 1] == moveIntoX16(11));
    }
    CHECK(branches == 2); // return_call_indirect's and return_call_ref's
    auto const bytes = std::as_bytes(std::span { code.code });
    auto const& systemV = hardeningFor(OperatingSystemAbi::SystemV);
    CHECK(verifyTailBranches(bytes, {}, {}, systemV).has_value());
    // The same code branching through x9 instead (moved there from x11): refused, naming the br.
    auto mutated = std::vector<std::byte>(bytes.begin(), bytes.end());
    auto first = std::optional<std::size_t> {};
    for (auto const index: std::views::iota(std::size_t { 1 }, words.size()))
        if (words[index] == BranchX16)
        {
            first = first.value_or(index);
            putWord(mutated, 4 * (index - 1), 0xAA0B'03E9U); // mov x9, x11
            putWord(mutated, 4 * index, 0xD61F'0120U);       // br x9
        }
    REQUIRE(first.has_value());
    CHECK(verifyTailBranches(mutated, {}, {}, systemV)
          == std::expected<void, HardeningFailure> {
              std::unexpected { HardeningFailure { .error = HardeningError::BranchOutsideTheScratchPair,
                                                   .offset = static_cast<uint32_t>(4 * *first) } } });
}

TEST_CASE("Arm64TailCall.strictPolicyForcesTheRowContextLoad")
{
    // RowContextEntryTable's one rule (ruling
    // docs/design/rulings/p5b/2026-12-15-row-context-always-loaded.md): the default policy takes the
    // compile's choice, either one; the strict policy (AfterClamp) forces AlwaysLoaded whatever the compile
    // asks.
    using isoline::compiler::RowContextEntry;
    using isoline::compiler::SpeculationBarrier;
    using isoline::compiler::arm64::rowContextEntryOf;
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::None, RowContextEntry::AlwaysLoaded)
                 == RowContextEntry::AlwaysLoaded);
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::None, RowContextEntry::SameInstanceKept)
                 == RowContextEntry::SameInstanceKept);
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::AfterClamp, RowContextEntry::AlwaysLoaded)
                 == RowContextEntry::AlwaysLoaded);
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::AfterClamp, RowContextEntry::SameInstanceKept)
                 == RowContextEntry::AlwaysLoaded);
}

TEST_CASE("Arm64TailCall.rowContextEntersAsConfigured")
{
    // A call or tail call through a dispatch row (x9) enters the row's context as the compile asks
    // (CompileConfig::rowContextEntry), which RowContextEntryTable resolves with the speculation policy
    // (ruling docs/design/rulings/p5b/2026-12-15-row-context-always-loaded.md). By default (AlwaysLoaded) it
    // loads x27 from the row unconditionally, one instruction, and no x17. The opt-in (SameInstanceKept)
    // loads it into x17 and moves it into x27 only where it differs: ldr x17, [x9, #8]; cmp x17, x27; b.eq
    // past the mov; mov x27, x17, and never loads x27 from the row. The strict policy
    // (SpeculationBarrier::AfterClamp) loads x27 unconditionally whatever the compile asks.
    static constexpr auto LoadContext = uint32_t { 0xF940'0531U };    // ldr x17, [x9, #8]
    static constexpr auto CompareContext = uint32_t { 0xEB1B'023FU }; // cmp x17, x27
    static constexpr auto MoveContext = uint32_t { 0xAA11'03FBU };    // mov x27, x17
    static constexpr auto LoadIntoX27 = uint32_t { 0xF940'053BU };    // ldr x27, [x9, #8]
    constexpr auto Calls = std::string_view { R"((module
  (type $step (func (param i64) (result i64)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $callee)
  (func $callee (type $step) (local.get 0))
  (func (export "caller") (param i64) (result i64)
    (i64.add (call_indirect $t (type $step) (local.get 0) (i32.const 0)) (local.get 0))))
)" };
    using isoline::compiler::RowContextEntry;
    using isoline::compiler::SpeculationBarrier;
    // The functions alone: a typed entry loads x27 by the same instruction, from its record.
    auto const functionWordsOf = [](CompiledCode const& code) {
        auto words = wordsOf(code);
        words.resize(code.trampolineOffset / 4);
        return words;
    };
    auto const loadsUnconditionally = [](std::vector<uint32_t> const& words, std::size_t entries) {
        auto const loads = std::ranges::count(words, LoadIntoX27);
        CHECK(std::cmp_equal(loads, entries));
        CHECK(std::ranges::count(words, LoadContext) == 0);
        CHECK(std::ranges::count(words, MoveContext) == 0);
    };
    for (auto const wat: { Loops, Calls })
    {
        auto const entries =
            wat == Loops ? 2U : 1U; // return_call_indirect's and return_call_ref's; the call's
        loadsUnconditionally(functionWordsOf(codeFor(wat, OperatingSystemAbi::SystemV)), entries);
        loadsUnconditionally(functionWordsOf(codeFor(wat,
                                                     OperatingSystemAbi::SystemV,
                                                     SpeculationBarrier::AfterClamp,
                                                     RowContextEntry::SameInstanceKept)),
                             entries);
        auto const words = functionWordsOf(codeFor(
            wat, OperatingSystemAbi::SystemV, SpeculationBarrier::None, RowContextEntry::SameInstanceKept));
        auto switches = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
        {
            CHECK(words[index] != LoadIntoX27);
            if (words[index] != LoadContext)
                continue;
            ++switches;
            REQUIRE(index + 3 < words.size());
            CHECK(words[index + 1] == CompareContext);
            CHECK(words[index + 2] == 0x5400'0040U); // b.eq +8
            CHECK(words[index + 3] == MoveContext);
        }
        CHECK(switches == entries);
    }
}

namespace
{
/// One tail entry a direct b of a tail call lands on, as a test reads it from the code's words.
struct TailEntryWords
{
    std::size_t branch = 0; ///< The b's word.
    std::size_t target = 0; ///< The entry's first word: the interrupt flag's address loaded into x16.
    bool signs = false;     ///< Whether paciasp follows that first word.
    std::size_t end = 0;    ///< Past its last word: the next entry's first word, or 24 words on.
};

/// The word ldr x@p reg, [x28, #@p field's offset].
[[nodiscard]] uint32_t loadFromState(isoline::compiler::ExecutionStateField field, uint32_t reg)
{
    auto const offset = isoline::compiler::layoutOf(field).offset;
    return uint32_t { 0xF940'0000U } | static_cast<uint32_t>(offset / 8) << 10 | 28U << 5 | reg;
}

/// Every tail entry of @p words a direct b lands on: its first word loads the interrupt flag's address, and
/// past the flag's test it tests the countdown its caller handed over in x14 (cbz x14; x15 holding the cost
/// difference), as no entry's poll does.
[[nodiscard]] std::vector<TailEntryWords> tailEntriesOf(std::vector<uint32_t> const& words)
{
    constexpr auto Paciasp = uint32_t { 0xD503'233FU };
    auto const loadFlag = loadFromState(isoline::compiler::ExecutionStateField::InterruptFlag, 16);
    // cbz x14, past the stp: the slow path, at any offset.
    auto const testsCountdown = [](uint32_t word) {
        return (word & 0xFF00'001FU) == 0xB400'000EU;
    };
    auto entries = std::vector<TailEntryWords> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
    {
        if ((words[index] & 0xFC00'0000U) != 0x1400'0000U)
            continue;
        auto const offset = static_cast<int64_t>(static_cast<int32_t>(words[index] << 6) >> 6);
        auto const target = static_cast<std::size_t>(static_cast<int64_t>(index) + offset);
        if (target + 4 >= words.size() || words[target] != loadFlag)
            continue;
        auto const signs = words[target + 1] == Paciasp;
        if (!testsCountdown(words[target + (signs ? 4 : 3)]))
            continue;
        auto end = std::min(target + 24, words.size());
        if (auto const next = std::ranges::find(words.begin() + static_cast<std::ptrdiff_t>(target) + 1,
                                                words.begin() + static_cast<std::ptrdiff_t>(end),
                                                loadFlag);
            next != words.begin() + static_cast<std::ptrdiff_t>(end))
            end = static_cast<std::size_t>(next - words.begin());
        entries.push_back(TailEntryWords { .branch = index, .target = target, .signs = signs, .end = end });
    }
    return entries;
}

/// How many words of @p entry in @p words equal @p word.
[[nodiscard]] std::ptrdiff_t countIn(std::vector<uint32_t> const& words,
                                     TailEntryWords const& entry,
                                     uint32_t word)
{
    return std::ranges::count(words.begin() + static_cast<std::ptrdiff_t>(entry.target),
                              words.begin() + static_cast<std::ptrdiff_t>(entry.end),
                              word);
}
} // namespace

TEST_CASE("Arm64TailCall.directTailCallsEnterAtTheTailEntry")
{
    // A direct return_call of the module leaves its frame's release to the callee's tail entry: the caller
    // puts the difference of the two frames' costs in x15 (movz x15) and stores no frame counts, and its b
    // lands on the callee's tail entry of the kind the costs call for, not its entry. Its first word loads
    // the interrupt flag's address, no landing pad, so that under BTI no indirect branch enters it; x30 is
    // signed again after it (paciasp under the System V row, which signs; nothing under Windows'). Its fast
    // path moves the counts by one ldp, one add (the callee's frame costs less: the difference given back)
    // or one subs (it costs more: the difference charged), and one stp; its slow path releases the frame
    // alone, by one ldp and one stp, and enters at the poll. The caller hands its countdown over in x14, so
    // that no tail entry loads the countdown (no ldr x14 nor any load of it, a store-to-load forward from
    // the caller's store); each stores the countdown it leaves, once.
    constexpr auto Wat = std::string_view { R"((module
  (func $a (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 1))
      (else (return_call $b (i32.sub (local.get 0) (i32.const 1))))))
  (func $b (param i32) (result i32) (local i64 i64 i64)
    (return_call $a (local.get 0))))
)" };
    auto const pair =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StackValuesLeft).offset;
    // ldp and stp (signed offset) of x12 and x13 at [x28, #pair].
    auto const pairWord = [&](uint32_t form) {
        return form | static_cast<uint32_t>(pair / 8) << 15 | 13U << 10 | 28U << 5 | 12U;
    };
    auto const loadCountdown = loadFromState(isoline::compiler::ExecutionStateField::StepsLeft, 14);
    auto const loadCountdownX15 = loadFromState(isoline::compiler::ExecutionStateField::StepsLeft, 15);
    // str x15, [x28, #StepsLeft]: ldr's word without its load bit.
    auto const storeCountdown =
        loadFromState(isoline::compiler::ExecutionStateField::StepsLeft, 15) & ~(1U << 22);
    constexpr auto AddDifference = uint32_t { 0x8B0F'018CU };  // add x12, x12, x15
    constexpr auto SubsDifference = uint32_t { 0xEB0F'018CU }; // subs x12, x12, x15
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(std::to_underlying(abi));
        auto const code = codeFor(Wat, abi);
        auto const words = wordsOf(code);
        auto const entries = tailEntriesOf(words);
        CHECK(entries.size() == 2); // $a to $b and $b to $a
        auto adds = std::ptrdiff_t { 0 };
        auto subs = std::ptrdiff_t { 0 };
        for (auto const& entry: entries)
        {
            CHECK(entry.signs == (abi == OperatingSystemAbi::SystemV));
            CHECK_FALSE(std::ranges::contains(code.functionOffsets, static_cast<uint32_t>(entry.target * 4)));
            // The caller: x15 set (movz x15) within the words before its b, its frame counts not stored.
            auto const before = std::views::iota(entry.branch >= 8 ? entry.branch - 8 : 0, entry.branch);
            CHECK(std::ranges::any_of(
                before, [&](std::size_t at) { return (words[at] & 0xFF80'001FU) == 0xD280'000FU; }));
            // Its countdown handed over in x14 as it holds it (its entry's), not loaded from the state.
            CHECK_FALSE(std::ranges::any_of(before, [&](std::size_t at) {
                return (words[at] & ~0x1FU)
                       == loadFromState(isoline::compiler::ExecutionStateField::StepsLeft, 0);
            }));
            CHECK(countIn(words, entry, pairWord(0xA940'0000U)) == 2); // the fast and the slow path's ldp
            CHECK(countIn(words, entry, pairWord(0xA900'0000U)) == 2); // and stp
            CHECK(countIn(words, entry, loadCountdown) == 0);
            CHECK(countIn(words, entry, loadCountdownX15) == 0);
            CHECK(countIn(words, entry, storeCountdown) == 1);
            adds += countIn(words, entry, AddDifference);
            subs += countIn(words, entry, SubsDifference);
        }
        CHECK(adds == 1); // $b to $a: $b's frame costs more, the difference given back
        CHECK(subs == 1); // $a to $b: $b's costs more, the difference charged
    }
}

TEST_CASE("Arm64TailCall.equalCostTailCallsEnterAtTheEqualEntry")
{
    // A direct return_call between functions of equal frame costs (here the same signature and locals) gives
    // back what the callee charges: the depth's one call and the stack values' cost alike. Its caller sets no
    // x15 (no movz x15 before its b), and the tail entry it lands on (machine::TailEntryKind::Equal) leaves
    // the frame counts as they are on its fast path: no ldp nor stp of them but its slow path's, which
    // releases the caller's frame and enters at the poll. It still tests the interrupt flag (its first word,
    // then cbz x14) and stores the countdown it leaves.
    constexpr auto Wat = std::string_view { R"((module
  (func $p (param i32) (result i32) (local i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 1))
      (else (return_call $q (i32.sub (local.get 0) (i32.const 1))))))
  (func $q (param i32) (result i32) (local i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 2))
      (else (return_call $p (i32.sub (local.get 0) (i32.const 1)))))))
)" };
    auto const pair =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::StackValuesLeft).offset;
    auto const pairWord = [&](uint32_t form) {
        return form | static_cast<uint32_t>(pair / 8) << 15 | 13U << 10 | 28U << 5 | 12U;
    };
    // str x15, [x28, #StepsLeft]: ldr's word without its load bit.
    auto const storeCountdown =
        loadFromState(isoline::compiler::ExecutionStateField::StepsLeft, 15) & ~(1U << 22);
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(std::to_underlying(abi));
        auto const words = wordsOf(codeFor(Wat, abi));
        auto const entries = tailEntriesOf(words);
        CHECK(entries.size() == 2); // $p to $q and $q to $p
        for (auto const& entry: entries)
        {
            auto const before = std::views::iota(entry.branch >= 8 ? entry.branch - 8 : 0, entry.branch);
            CHECK_FALSE(std::ranges::any_of(
                before, [&](std::size_t at) { return (words[at] & 0xFF80'001FU) == 0xD280'000FU; }));
            CHECK(countIn(words, entry, pairWord(0xA940'0000U)) == 1); // the slow path's ldp alone
            CHECK(countIn(words, entry, pairWord(0xA900'0000U)) == 1); // and stp
            CHECK(countIn(words, entry, storeCountdown) == 1);
        }
    }
}

TEST_CASE("Arm64TailCall.dispatchedTailCallsEnterAtTheDispatchedEntry")
{
    // A return_call_indirect leaves its frame's release to the callee's Dispatched tail entry
    // (machine::TailEntryKind::Dispatched) that the row's tailCode names: it loads tailCode (ldr x11, [x9,
    // #24]), its null taking the untailed path, and puts its frame's cost in x15 (movz x15) before the br.
    // Every function has the entry, at tailCodeOffsets, a call target's landing pad first: paciasp under the
    // System V row, which signs, nothing under Windows'.
    constexpr auto Wat = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table 2 funcref)
  (elem (i32.const 0) func $a $b)
  (func $a (param i32) (result i32) (local i64)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 1))
      (else (return_call_indirect (type $t) (i32.sub (local.get 0) (i32.const 1)) (i32.const 1)))))
  (func $b (param i32) (result i32) (local i64 i64 i64)
    (return_call_indirect (type $t) (local.get 0) (i32.const 0))))
)" };
    constexpr auto Paciasp = uint32_t { 0xD503'233FU };
    auto const tailCode =
        isoline::compiler::layoutOf(isoline::compiler::FunctionDispatchField::TailCode).offset;
    // ldr x11, [x9, #tailCode].
    auto const loadTailCode =
        uint32_t { 0xF940'0000U } | static_cast<uint32_t>(tailCode / 8) << 10 | 9U << 5 | 11U;
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(std::to_underlying(abi));
        auto const code = codeFor(Wat, abi);
        auto const words = wordsOf(code);
        REQUIRE(code.tailCodeOffsets.size() == 2);
        for (auto const [index, offset]: core::views::enumerate(code.tailCodeOffsets))
        {
            CAPTURE(index);
            CHECK(offset > code.functionOffsets[static_cast<std::size_t>(index)]);
            CHECK((words[offset / 4] == Paciasp) == (abi == OperatingSystemAbi::SystemV));
        }
        auto const loads = std::ranges::count(words, loadTailCode);
        CHECK(loads == 2); // each function's return_call_indirect
        for (auto const [at, word]: core::views::enumerate(words))
        {
            if (word != loadTailCode)
                continue;
            // The cost into x15 within the few words after it.
            auto const after = std::views::iota(static_cast<std::size_t>(at) + 1,
                                                std::min(static_cast<std::size_t>(at) + 8, words.size()));
            CHECK(std::ranges::any_of(
                after, [&](std::size_t next) { return (words[next] & 0xFF80'001FU) == 0xD280'000FU; }));
        }
    }
}

TEST_CASE("MachineVerifier.noScratchWriteBeforeTheTailBranch")
{
    // P5b Decision D7: x16 and x17 are the expansions' scratch, so a tail call's target is moved into x16
    // last, right before br x16. A large-immediate sp adjustment (its constant in w17) belongs before that
    // move: accepted there, refused after it, as is any write of x16 after the move.
    auto const& systemV = hardeningFor(OperatingSystemAbi::SystemV);
    auto const& apple = hardeningFor(OperatingSystemAbi::Apple);
    auto const autiasp = wordOf(Mnemonic::Autiasp);
    auto const movzW17 = uint32_t { 0x5280'0011 } | (0x10U << 5);  // movz w17, #0x10
    auto const movkW17 = uint32_t { 0x72A0'0011 } | (0x200U << 5); // movk w17, #0x200, lsl #16
    auto const subSpW17 = uint32_t { 0xCB31'43FF };                // sub sp, sp, w17, uxtw
    auto const subSp16 = uint32_t { 0xD100'43FF };                 // sub sp, sp, #16
    auto const movzX16 = uint32_t { 0xD280'0010 };                 // movz x16, #0
    auto const fromX17 = moveIntoX16(17);                          // mov x16, x17
    auto const check = [](std::vector<uint32_t> const& words,
                          isoline::compiler::arm64::OsHardeningRow const& row) {
        return verifyTailBranches(codeOf(words), {}, {}, row);
    };
    auto const failure = [](HardeningError error, uint32_t offset) {
        return std::expected<void, HardeningFailure> { std::unexpected {
            HardeningFailure { .error = error, .offset = offset } } };
    };
    // Placed before the move: accepted, signed or not.
    auto const before = std::vector { autiasp, movzW17, movkW17, subSpW17, moveIntoX16(11), BranchX16 };
    CHECK(check(before, systemV).has_value());
    CHECK(check(before, apple).has_value());
    CHECK(check({ autiasp, subSp16, moveIntoX16(11), BranchX16 }, systemV).has_value());
    // After it: the adjustment, or any scratch write, between the move and the br.
    CHECK(check({ autiasp, moveIntoX16(11), movzW17, movkW17, subSpW17, BranchX16 }, apple)
          == failure(HardeningError::ScratchWriteBeforeTailBranch, 20));
    CHECK(check({ moveIntoX16(11), movzX16, BranchX16 }, apple)
          == failure(HardeningError::ScratchWriteBeforeTailBranch, 8));
    CHECK(check({ autiasp, fromX17, BranchX16 }, systemV)
          == failure(HardeningError::ScratchWriteBeforeTailBranch, 8));
    CHECK(check({ BranchX16 }, apple) == failure(HardeningError::ScratchWriteBeforeTailBranch, 0));
    // Signed: autiasp before the move, with nothing but sp's move between.
    CHECK(check({ moveIntoX16(11), BranchX16 }, systemV)
          == failure(HardeningError::UnauthenticatedTailBranch, 4));
    CHECK(check({ autiasp, movzX16, subSp16, moveIntoX16(11), BranchX16 }, systemV)
          == failure(HardeningError::UnauthenticatedTailBranch, 16));
    CHECK(check({ moveIntoX16(11), BranchX16 }, apple).has_value());
}

TEST_CASE("Arm64TailCall.crossInstanceRestoresContext")
{
    // A tail call into another instance returns to its tail caller's caller with that instance's context in
    // x27: the caller, whose module reloads its context after every call (ContextReload::AfterEveryCall),
    // reads its own global again, through a table, a reference and a return_call of the import alike. And a
    // return_call of a Wasm import bouncing between the instances a hundred thousand times keeps the native
    // stack constant.
    constexpr auto Theirs = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (global $mark (mut i32) (i32.const 2000))
  (table $bounce (export "bounce") 1 funcref)
  (func (export "theirs") (param i32) (result i32) (i32.add (local.get 0) (global.get $mark)))
  (func (export "down") (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0)) (then (global.get $mark))
      (else (return_call_indirect $bounce (type $unary) (i32.sub (local.get 0) (i32.const 1)) (i32.const 0)))))
))" };
    constexpr auto Mine = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (import "theirs" "theirs" (func $theirs (type $unary)))
  (import "theirs" "down" (func $down (type $unary)))
  (import "theirs" "bounce" (table $bounce 1 funcref))
  (global $mine (mut i32) (i32.const 7))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $theirs)
  (elem (table $bounce) (i32.const 0) func $ping)
  (elem declare func $theirs)
  (func $viaTable (param i32) (result i32)
    (return_call_indirect $t (type $unary) (local.get 0) (i32.const 0)))
  (func $viaReference (param i32) (result i32) (return_call_ref $unary (local.get 0) (ref.func $theirs)))
  (func $viaImport (param i32) (result i32) (return_call $theirs (local.get 0)))
  (func $ping (type $unary)
    (if (result i32) (i32.eqz (local.get 0)) (then (global.get $mine))
      (else (return_call $down (i32.sub (local.get 0) (i32.const 1))))))
  (func (export "table") (param i32) (result i32) (i32.add (call $viaTable (local.get 0)) (global.get $mine)))
  (func (export "reference") (param i32) (result i32)
    (i32.add (call $viaReference (local.get 0)) (global.get $mine)))
  (func (export "import") (param i32) (result i32) (i32.add (call $viaImport (local.get 0)) (global.get $mine)))
  (func (export "ping") (param i32) (result i32) (i32.add (call $ping (local.get 0)) (global.get $mine)))
))" };
    auto theirs = compiled(moduleOf(Theirs));
    auto const& store = theirs->store();
    auto const& provider = store.moduleInstance(0);
    auto imports = std::vector<isoline::runtime::ExternValue> {
        { .kind = isoline::binary::ExternKind::Func, .address = provider.functions.at(0) },
        { .kind = isoline::binary::ExternKind::Func, .address = provider.functions.at(1) },
        { .kind = isoline::binary::ExternKind::Table, .address = provider.tables.at(0) },
    };
    auto const functions = theirs->instantiateBeside(moduleOf(Mine), std::move(imports));
    REQUIRE(functions.has_value());
    // Mine's functions: the two imports, the four tail callers, then the four exports.
    auto const call = [&](std::size_t function, uint32_t argument) {
        return theirs->invoke(functions->at(function), std::vector<Value> { I32 { argument } });
    };
    for (auto const exported: { 6U, 7U, 8U })
    {
        CAPTURE(exported);
        CHECK(call(exported, 1) == resultsOf({ I32 { 1 + 2000 + 7 } }));
    }
    // ping(n): n hops through return_call $down and return_call_indirect $bounce, ending in theirs or mine.
    CHECK(call(9, 0) == resultsOf({ I32 { 7 + 7 } }));
    CHECK(call(9, 1) == resultsOf({ I32 { 2000 + 7 } }));
    CHECK(call(9, 100'000) == resultsOf({ I32 { 7 + 7 } }));
}

TEST_CASE("Arm64TailCall.hostImportCallsThenReturns")
{
    // A host import's row has no code: return_call of it, and return_call_indirect of it in a table, call it
    // from the frame and then return its results as the function's own (D7), three of them, the third in the
    // caller's result area; and nothing of the frame leaks over a deep loop.
    constexpr auto Wat = std::string_view { R"((module
  (type $three (func (param i32) (result i32 i32 i32)))
  (import "host" "three" (func $three (type $three)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $three)
  (func $direct (type $three) (return_call $three (i32.add (local.get 0) (i32.const 1))))
  (func $indirect (type $three) (return_call_indirect $t (type $three) (local.get 0) (i32.const 0)))
  (func $loop (param i32) (result i32 i32 i32)
    (if (result i32 i32 i32) (i32.eqz (local.get 0)) (then (return_call $three (i32.const 5)))
      (else (return_call $loop (i32.sub (local.get 0) (i32.const 1))))))
))" };
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType {
                .params = { isoline::binary::I32 },
                .results = { isoline::binary::I32, isoline::binary::I32, isoline::binary::I32 } },
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> arguments,
                   std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                    auto const value = std::get<I32>(arguments[0]).bits;
                    results[0] = I32 { value };
                    results[1] = I32 { value * 2 };
                    results[2] = I32 { value * 3 };
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto instance = compiled(moduleOf(Wat), options);
    CHECK(instance->call(0, std::vector<Value> { I32 { 10 } })
          == resultsOf({ I32 { 11 }, I32 { 22 }, I32 { 33 } }));
    CHECK(instance->call(1, std::vector<Value> { I32 { 10 } })
          == resultsOf({ I32 { 10 }, I32 { 20 }, I32 { 30 } }));
    CHECK(instance->call(2, std::vector<Value> { I32 { 100'000 } })
          == resultsOf({ I32 { 5 }, I32 { 10 }, I32 { 15 } }));
}

TEST_CASE("Arm64TailCall.trapEndsAChain")
{
    // A trap at the end of a chain of tail calls ends the call as the reference ends it, the countdown and
    // frames as they stood, and the instance runs again.
    constexpr auto Wat = std::string_view { R"((module
  (type $step (func (param i64) (result i64)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $chain)
  (func $chain (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (unreachable))
      (else (return_call_indirect $t (type $step) (i64.sub (local.get 0) (i64.const 1)) (i32.const 0)))))
  (func (param i64) (result i64) (i64.add (call $chain (local.get 0)) (i64.const 1)))
))" };
    auto const module = moduleOf(Wat);
    auto instance = compiled(module);
    for (auto const depth: { uint64_t { 0 }, uint64_t { 40 }, uint64_t { 10'000 } })
    {
        CAPTURE(depth);
        auto const arguments = std::vector<Value> { I64 { depth } };
        CHECK(trapOf(instance->call(1, arguments)) == TrapCode::Unreachable);
        if (depth <= 40)
            CHECK(instance->call(1, arguments) == runReference(module, 1, arguments).outcome);
    }
    CHECK(trapOf(instance->call(0, std::vector<Value> { I64 { 3 } })) == TrapCode::Unreachable);
}

TEST_CASE("Arm64TailCall.orderMatchesTheReference")
{
    // D7's order, as the reference's tailCall: the countdown stored, then the callee's checks (bounds, null,
    // type), which trap with the frame still charged, then leaveFrame and the branch, the callee polling at
    // its entry. Each ending, results or trap, and the steps it took, are the reference's, in Deterministic
    // mode: through a table out of bounds, at a null element, of the wrong type, through a null reference,
    // and chains that end in results.
    constexpr auto Wat = std::string_view { R"((module
  (type $step (func (param i32) (result i32)))
  (type $other (func (param i64) (result i32)))
  (table $t 3 funcref)
  (elem (table $t) (i32.const 0) func $count $wrong)
  (elem declare func $count)
  (func $count (type $step)
    (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 42))
      (else (return_call_indirect $t (type $step) (i32.sub (local.get 0) (i32.const 1)) (i32.const 0)))))
  (func $wrong (param i64) (result i32) (i32.const 0))
  (func (param $element i32) (result i32)
    (return_call_indirect $t (type $step) (i32.const 3) (local.get $element)))
  (func (param $null i32) (result i32)
    (return_call_ref $step (i32.const 3)
      (select (result (ref null $step)) (ref.null $step) (ref.func $count) (local.get $null))))
  (func (param i32) (result i32) (i32.add (call $count (local.get 0)) (i32.const 1)))
))" };
    auto const module = moduleOf(Wat);
    struct Case
    {
        uint32_t function; ///< Its code index.
        uint32_t argument; ///< Its argument.
    };
    for (auto const& [function, argument]: std::to_array<Case>(
             { { 2, 0 }, { 2, 1 }, { 2, 2 }, { 2, 7 }, { 3, 0 }, { 3, 1 }, { 4, 0 }, { 4, 300 } }))
    {
        CAPTURE(function, argument);
        auto instance = compiled(module);
        auto const arguments = std::vector<Value> { I32 { argument } };
        auto const reference = runReference(module, function, arguments);
        CHECK(instance->call(function, arguments) == reference.outcome);
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == reference.steps);
    }
}

TEST_CASE("Arm64TailCall.shadowStackBalanced", "[shadow-stack][gcs]")
{
    // On GCS (P5b Decision D7): a tail call branches, so it pushes no entry onto the guarded control stack,
    // and the chain's last callee returns, by ret, to the return address its first caller's bl pushed. A real
    // call into a chain of each form, a thousand times, then the outer call's own return: a tail call that
    // pushed, popped or left x30 other than the caller's would be a GCS fault (SIGSEGV), not a wrong result.
    // Skips where this process does not run on GCS (every macOS host, arm64 Linux without FEAT_GCS): the run
    // that executes it is the linux-arm64-clang job's step under qemu's emulated GCS, which is emulation, not
    // proof on GCS hardware. Besides the register-only chains, one whose tail calls grow and shrink the
    // stack-argument area (sp straight to the callee's entry, x30 authenticated by autia1716 under PAC) and a
    // tail call of a host import (called from the frame, then returned from).
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I64, isoline::binary::I64 },
                                        .results = { isoline::binary::I64 } },
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> arguments,
                   std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                    results[0] = I64 { std::get<I64>(arguments[1]).bits + 1 };
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto instance = compiled(moduleOf(R"((module
  (type $step (func (param i64 i64) (result i64)))
  (type $wide (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (import "host" "next" (func $next (type $step)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $indirect)
  (elem declare func $direct $reference)
  (func $direct (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 1))
      (else (return_call $indirect (i64.sub (local.get 0) (i64.const 1)) (i64.add (local.get 1) (i64.const 1))))))
  (func $indirect (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 1))
      (else (return_call_indirect $t (type $step)
               (i64.sub (local.get 0) (i64.const 1)) (i64.add (local.get 1) (i64.const 1)) (i32.const 0)))))
  (func $reference (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 1))
      (else (return_call_ref $step
               (i64.sub (local.get 0) (i64.const 1)) (i64.add (local.get 1) (i64.const 1))
               (ref.func $direct)))))
  (func $grow (type $step)
    (if (result i64) (i64.eqz (local.get 0)) (then (local.get 1))
      (else (return_call $wide (i64.sub (local.get 0) (i64.const 1)) (i64.add (local.get 1) (i64.const 1))
              (i64.const 3) (i64.const 4) (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9)
              (i64.const 10) (i64.const 11) (i64.const 12)))))
  (func $wide (type $wide)
    (if (i64.ne (local.get 11) (i64.const 12)) (then (unreachable)))
    (return_call $grow (local.get 0) (local.get 1)))
  (func $hosted (type $step) (return_call $next (local.get 0) (local.get 1)))
  (func (export "outer") (param $rounds i64) (param $depth i64) (result i64)
    (local $sum i64)
    (block $done
      (loop $round
        (br_if $done (i64.eqz (local.get $rounds)))
        (local.set $sum (call $direct (local.get $depth) (local.get $sum)))
        (local.set $sum (call $reference (local.get $depth) (local.get $sum)))
        (local.set $sum (call $grow (local.get $depth) (local.get $sum)))
        (local.set $sum (call $hosted (local.get $depth) (local.get $sum)))
        (local.set $rounds (i64.sub (local.get $rounds) (i64.const 1)))
        (br $round)))
    (local.get $sum))
))"),
                             std::move(options));
    isoline::execution::testing::requireShadowStacks();
    constexpr auto Rounds = uint64_t { 1'000 };
    constexpr auto Depth = uint64_t { 97 }; // odd, so that each form ends some chain
    CHECK(instance->call(6, std::vector<Value> { I64 { Rounds }, I64 { Depth } })
          == resultsOf({ I64 { Rounds * ((3 * Depth) + 1) } }));
}

TEST_CASE("Arm64Hardening.tailBranchesAuthenticate")
{
    // #79's review, B2: a direct tail call's b leaves the function as br x16 does, so under a signing row it
    // too must follow x30's authentication, with only sp's move to the callee's entry between and no label
    // bound after the authentication's first word: the b that left autiasp out is refused. Both forms of the
    // authentication are accepted: autiasp at the entry's sp, and, where sp never returns to the entry's
    // (stack arguments, B1), the entry's sp computed into x16 from sp, then mov x17, x30; autia1716;
    // mov x30, x17. A callee's pop before ret past 2^24 bytes (movz, movk of w17, add sp, sp, w17) is
    // accepted as the two add immediates are.
    auto const& systemV = hardeningFor(OperatingSystemAbi::SystemV);
    auto const& apple = hardeningFor(OperatingSystemAbi::Apple);
    auto const autiasp = wordOf(Mnemonic::Autiasp);
    auto const autia1716 = wordOf(Mnemonic::Autia1716);
    auto const addSp32 = uint32_t { 0x9100'83FF };      // add sp, sp, #32
    auto const entryIntoX16 = uint32_t { 0x9100'C3F0 }; // add x16, sp, #48
    auto const rowIntoX16 = uint32_t { 0x9100'C130 };   // add x16, x9, #48: not the entry's sp
    auto const keepLink = uint32_t { 0xAA1E'03F1 };     // mov x17, x30
    auto const restoreLink = uint32_t { 0xAA11'03FE };  // mov x30, x17
    auto const directB = uint32_t { 0x1400'0000 };      // b, its target a fixup
    auto const check = [](std::vector<uint32_t> const& words,
                          std::vector<uint32_t> const& direct,
                          std::vector<uint32_t> const& labels,
                          isoline::compiler::arm64::OsHardeningRow const& row) {
        return verifyTailBranches(codeOf(words), direct, labels, row);
    };
    auto const unauthenticated = [](uint32_t offset) {
        return std::expected<void, HardeningFailure> { std::unexpected {
            HardeningFailure { .error = HardeningError::UnauthenticatedTailBranch, .offset = offset } } };
    };
    CHECK(check({ autiasp, addSp32, directB }, { 8 }, {}, systemV).has_value());
    CHECK(check({ addSp32, directB }, { 4 }, {}, systemV) == unauthenticated(4));
    CHECK(check({ addSp32, directB }, { 4 }, {}, apple).has_value());
    CHECK(check({ autiasp, addSp32, directB }, { 8 }, { 4 }, systemV) == unauthenticated(8));
    CHECK(check({ autiasp, addSp32, directB }, { 8 }, { 0 }, systemV).has_value());
    auto const away = std::vector { entryIntoX16, keepLink, autia1716, restoreLink, addSp32, directB };
    CHECK(check(away, { 20 }, {}, systemV).has_value());
    CHECK(check(away, { 20 }, { 8 }, systemV) == unauthenticated(20));
    CHECK(check({ rowIntoX16, keepLink, autia1716, restoreLink, addSp32, directB }, { 20 }, {}, systemV)
          == unauthenticated(20));
    CHECK(check({ keepLink, autia1716, restoreLink, addSp32, directB }, { 16 }, {}, systemV)
          == unauthenticated(16));
    CHECK(check({ entryIntoX16, keepLink, autia1716, restoreLink, addSp32, moveIntoX16(11), BranchX16 },
                {},
                {},
                systemV)
              .has_value());
    // A ret after a pop past 2^24 bytes.
    auto const movzW17 = uint32_t { 0x5280'0011 } | (0x10U << 5);  // movz w17, #0x10
    auto const movkW17 = uint32_t { 0x72A0'0011 } | (0x200U << 5); // movk w17, #0x200, lsl #16
    auto const addSpW17 = uint32_t { 0x8B31'43FF };                // add sp, sp, w17, uxtw
    // The entry's sp past 2^24 bytes up: movz, movk of w17, then add x16, sp, w17, uxtw (three words). The
    // offset built in another register is no part of it.
    auto const entryIntoX16PastReach = uint32_t { 0x8B31'43F0 }; // add x16, sp, w17, uxtw
    auto const farAway =
        std::vector { movzW17, movkW17, entryIntoX16PastReach, keepLink, autia1716, restoreLink,
                      addSp32, directB };
    CHECK(check(farAway, { 28 }, {}, systemV).has_value());
    auto const movzW16 = (movzW17 & ~0x1FU) | 16U; // movz w16, #0x10
    CHECK(
        check({ movzW16, movkW17, entryIntoX16PastReach, keepLink, autia1716, restoreLink, addSp32, directB },
              { 28 },
              {},
              systemV)
            .has_value());
    CHECK(check({ entryIntoX16PastReach, keepLink, autia1716, restoreLink, addSp32, directB },
                { 20 },
                {},
                systemV)
              .has_value());
    auto const fromX9PastReach = uint32_t { 0x8B31'4130 }; // add x16, x9, w17, uxtw: not the entry's sp
    CHECK(check({ movzW17, movkW17, fromX9PastReach, keepLink, autia1716, restoreLink, addSp32, directB },
                { 28 },
                {},
                systemV)
          == unauthenticated(28));
    auto const returning = std::vector { autiasp, movzW17, movkW17, addSpW17, wordOf(Mnemonic::Ret) };
    CHECK(isoline::compiler::arm64::verifyLandingPads(codeOf(returning), {}, {}, systemV).has_value());
}

TEST_CASE("Arm64Hardening.tailBranchesRefuseOtherShapes")
{
    // verifyTailBranches()'s word patterns, one departure at a time from the shapes the lowering emits, each
    // refused: what comes between x30's authentication and the b must move sp to the callee (add or sub of
    // sp, an immediate or w17, movz or movk of w17); the entry's sp in x16 comes from sp, in at most three
    // words, through w17 alone; and br x16 follows mov x16, xN of no scratch register, unshifted. A row that
    // signs but has no authentication away from the entry (key B) accepts autibsp's form alone.
    auto const& systemV = hardeningFor(OperatingSystemAbi::SystemV);
    auto const autia1716 = wordOf(Mnemonic::Autia1716);
    constexpr auto AddSp32 = uint32_t { 0x9100'83FF };        // add sp, sp, #32
    constexpr auto EntryIntoX16 = uint32_t { 0x9100'C3F0 };   // add x16, sp, #48
    constexpr auto KeepLink = uint32_t { 0xAA1E'03F1 };       // mov x17, x30
    constexpr auto RestoreLink = uint32_t { 0xAA11'03FE };    // mov x30, x17
    constexpr auto DirectB = uint32_t { 0x1400'0000 };        // b, its target a fixup
    constexpr auto Nop = uint32_t { 0xD503'201F };            // nop
    constexpr auto MovzW17 = uint32_t { 0x5280'0211 };        // movz w17, #0x10
    constexpr auto MovkW17 = uint32_t { 0x72A0'4011 };        // movk w17, #0x200, lsl #16
    constexpr auto EntryPastReach = uint32_t { 0x8B31'43F0 }; // add x16, sp, w17, uxtw
    constexpr auto MoveIntoX16 = uint32_t { 0xAA0B'03F0 };    // mov x16, x11
    auto const authenticated = [&](std::vector<uint32_t> head) {
        head.insert(head.end(), { KeepLink, autia1716, RestoreLink });
        return head;
    };
    auto const check = [](std::vector<uint32_t> const& words,
                          isoline::compiler::arm64::OsHardeningRow const& row) {
        auto const bytes = codeOf(words);
        auto direct = std::vector<uint32_t> {};
        if (words.back() == DirectB)
            direct.push_back(static_cast<uint32_t>(4 * (words.size() - 1)));
        return verifyTailBranches(bytes, direct, {}, row);
    };
    auto const ending = [](std::vector<uint32_t> words, std::initializer_list<uint32_t> tail) {
        words.insert(words.end(), tail);
        return words;
    };
    struct Row
    {
        std::string_view name;
        std::vector<uint32_t> words;
        std::optional<HardeningError> refusal;
    };
    auto const unauthenticated = HardeningError::UnauthenticatedTailBranch;
    auto const scratchWrite = HardeningError::ScratchWriteBeforeTailBranch;
    for (auto const& row: std::to_array<Row>({
             { "the entry's sp past 2^24 moved to in one go",
               ending(authenticated({ EntryIntoX16 }), { 0x8B31'43FF, DirectB }),
               std::nullopt },
             { "an add between of another register than sp",
               ending(authenticated({ EntryIntoX16 }), { 0x9100'8129, DirectB }),
               unauthenticated },
             { "an add of a w register between, from another register than sp",
               ending(authenticated({ EntryIntoX16 }), { 0x8B31'43E9, DirectB }),
               unauthenticated },
             { "an add to sp of another w register than w17",
               ending(authenticated({ EntryIntoX16 }), { 0x8B2F'43FF, DirectB }),
               unauthenticated },
             { "a movz of another register than w17 between",
               ending(authenticated({ EntryIntoX16 }), { 0x5280'0210, DirectB }),
               unauthenticated },
             { "too few words for the authentication", { RestoreLink, AddSp32, DirectB }, unauthenticated },
             { "no autia1716",
               { EntryIntoX16, KeepLink, Nop, RestoreLink, AddSp32, DirectB },
               unauthenticated },
             { "x30 not kept in x17",
               { EntryIntoX16, Nop, autia1716, RestoreLink, AddSp32, DirectB },
               unauthenticated },
             { "the entry's sp not into x16",
               ending(authenticated({ 0x9100'C3E9 }), { AddSp32, DirectB }),
               unauthenticated },
             { "the entry's sp into x16 from x16 alone",
               ending(authenticated({ 0x9100'2210 }), { AddSp32, DirectB }),
               unauthenticated },
             { "the entry's sp past 2^24 into another register than x16",
               ending(authenticated({ MovzW17, MovkW17, 0x8B31'43E9 }), { AddSp32, DirectB }),
               unauthenticated },
             { "the entry's sp past 2^24 through another w register than w17",
               ending(authenticated({ 0x8B2F'43F0 }), { AddSp32, DirectB }),
               unauthenticated },
             { "a fourth word of the entry's sp, which is left out",
               ending(authenticated({ MovzW17, MovzW17, MovkW17, EntryPastReach }), { AddSp32, DirectB }),
               std::nullopt },
             { "br x16 after a move into another register than x16",
               ending(authenticated({ EntryIntoX16 }), { AddSp32, (MoveIntoX16 & ~0x1FU) | 15U, BranchX16 }),
               scratchWrite },
             { "br x16 after an orr of another register than xzr",
               ending(authenticated({ EntryIntoX16 }),
                      { AddSp32, (MoveIntoX16 & ~(0x1FU << 5)) | (12U << 5), BranchX16 }),
               scratchWrite },
             { "br x16 after a move of x16",
               ending(authenticated({ EntryIntoX16 }), { AddSp32, moveIntoX16(16), BranchX16 }),
               scratchWrite },
             { "br x16 after a shifted move",
               ending(authenticated({ EntryIntoX16 }), { AddSp32, MoveIntoX16 | (1U << 10), BranchX16 }),
               scratchWrite },
             { "br x16 after a move shifted right by 0",
               ending(authenticated({ EntryIntoX16 }), { AddSp32, MoveIntoX16 | (1U << 22), BranchX16 }),
               scratchWrite },
         }))
    {
        INFO(row.name);
        auto const checked = check(row.words, systemV);
        if (!row.refusal)
            CHECK(checked.has_value());
        else
        {
            REQUIRE_FALSE(checked.has_value());
            CHECK(checked.error().error == *row.refusal);
        }
    }
}

TEST_CASE("Arm64Hardening.returnsFollowTheirAuthentication")
{
    // verifyLandingPads()'s rets: an add of sp of another w register than w17 is no pop of the stack
    // arguments, so the ret after it is unsigned; a label at a pop three pops before a ret skips the autiasp
    // before them, and a label at pops the code ends in binds no ret.
    auto const autiasp = wordOf(Mnemonic::Autiasp);
    auto const ret = wordOf(Mnemonic::Ret);
    constexpr auto AddSp32 = uint32_t { 0x9100'83FF }; // add sp, sp, #32
    auto const verified = [](std::vector<uint32_t> const& words, std::vector<uint32_t> const& labels) {
        auto const bytes = codeOf(words);
        return isoline::compiler::arm64::verifyLandingPads(
            bytes, {}, labels, hardeningFor(OperatingSystemAbi::SystemV));
    };
    auto const unsignedAt = [](uint32_t offset) {
        return std::expected<void, HardeningFailure> { std::unexpected {
            HardeningFailure { .error = HardeningError::UnsignedReturn, .offset = offset } } };
    };
    CHECK(verified({ autiasp, 0x8B2F'43FF, ret }, {}) == unsignedAt(8)); // add sp, sp, w15, uxtw
    CHECK(verified({ autiasp, AddSp32, AddSp32, AddSp32, ret }, {}).has_value());
    CHECK(verified({ autiasp, AddSp32, AddSp32, AddSp32, ret }, { 4 }) == unsignedAt(4));
    CHECK(verified({ autiasp, ret, AddSp32 }, { 8 }).has_value());
}

namespace
{

/// A host function of @p parameters i64 parameters and @p results i64 results, result k the parameters'
/// sum plus k, added to @p store; its ExternValue.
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
                out[index] = I64 { sum + index };
            return {};
        }));
    REQUIRE(address.has_value());
    return isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address };
}

/// " i64" @p count times.
[[nodiscard]] std::string i64s(std::size_t count)
{
    auto text = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        text += " i64";
    return text;
}

} // namespace

TEST_CASE("Arm64TailCall.oddAndReferenceStackArguments")
{
    // #79's review, S4: one stack word (9 i64 parameters: the area padded to 16 bytes, which the callee pops
    // whole) and a ref among the stack arguments, through return_call and return_call_indirect, against the
    // reference.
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
))" };
    auto const module = moduleOf(Wat);
    auto instance = compiled(module);
    for (auto const function: { 2U, 3U, 4U, 5U })
    {
        CAPTURE(function);
        auto const arguments = std::vector<Value> { I64 { 5 } };
        CHECK(instance->call(function, arguments) == runReference(module, function, arguments).outcome);
    }
}

TEST_CASE("Arm64TailCall.hostAndCrossInstanceStackArguments")
{
    // #79's review, S4: a return_call_indirect of a host import with stack arguments (its host path reads
    // them where they lie and returns the results); a cross-instance tail call with stack arguments; and
    // plain call_indirects with stack arguments of a host function and of a compiled one from one function,
    // whose compiled path subtracts again what the callee popped and whose host path pops nothing.
    constexpr auto Theirs = std::string_view { R"((module
  (func (export "wide") (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)
    (i64.add (local.get 11) (i64.mul (local.get 10) (i64.const 1000))))
))" };
    auto theirs = compiled(moduleOf(Theirs));
    auto const host = sumsHost(theirs->store(), 12, 1);
    auto const& provider = theirs->store().moduleInstance(0);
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
        (i32.const 1))))
))",
                                  i64s(12));
    auto const functions = theirs->instantiateBeside(
        moduleOf(mine),
        { { .kind = isoline::binary::ExternKind::Func, .address = provider.functions.at(0) }, host });
    REQUIRE(functions.has_value());
    auto const tail = [&](uint32_t element) {
        return theirs->invoke(functions->at(3), std::vector<Value> { I32 { element } });
    };
    // Mine's functions: the two imports, $local, the tail caller, then the caller of plain call_indirects.
    CHECK(tail(0) == resultsOf({ I64 { 12 + (11 * 1000) } }));
    CHECK(tail(1) == resultsOf({ I64 { 78 } }));
    CHECK(tail(2) == resultsOf({ I64 { 1 } }));
    CHECK(theirs->invoke(functions->at(4), {}) == resultsOf({ I64 { 78 + 19 + 78 } }));
    // A hundred times in a row: a frame that pops wrong drifts sp and crashes or corrupts its saves.
    for ([[maybe_unused]] auto const round: std::views::iota(0, 100))
        REQUIRE(tail(1) == resultsOf({ I64 { 78 } }));
}

TEST_CASE("Arm64TailCall.hostResultsPastTheScaledReach")
{
    // #79's review, S1: a return_call of a host import of 4'200 results under raised DecodeLimits: the host
    // path writes the results past x0, x1 into the caller's area through the pointer it was passed, the last
    // ones past a word's scaled reach from it (32'760 bytes), through their address in x14.
    constexpr auto Count = std::size_t { 4'200 };
    auto const wat = std::format(R"((module (import "host" "h" (func $h (result{0})))
      (func (result{0}) (return_call $h))))",
                                 i64s(Count));
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto limits = isoline::binary::DecodeLimits {};
    limits.maxResults = 8'000;
    auto const module = isoline::validate::ValidatedModule::load(*bytes, isoline::FeatureSet::all(), limits);
    REQUIRE(module.has_value());
    auto options = InstanceOptions {};
    options.limits.maxStackValues = 16'384;
    options.imports = [](isoline::runtime::Store& store) {
        return std::vector { sumsHost(store, 0, Count) };
    };
    auto instance = compiled(*module, std::move(options));
    auto const called = instance->call(0, {});
    REQUIRE(called.has_value());
    REQUIRE(called->size() == Count);
    for (auto const index: std::views::iota(std::size_t { 0 }, Count))
        if ((*called)[index] != Value { I64 { index } })
        {
            CAPTURE(index);
            FAIL("a result off its place");
        }
}

TEST_CASE("Arm64TailCall.authenticatesAwayFromTheEntry")
{
    // #79's review: where a tail call passes stack arguments, sp never returns to the entry's, so under
    // SystemV's row x30 is authenticated against it computed into x16: add x16, sp, #frame (the frame's
    // bytes, from its bottom), mov x17, x30; autia1716; mov x30, x17; then sp moves once, by frame + incoming
    // - outgoing, to the callee's entry. Read here on every host: the modifier is the prologue's whole frame
    // (its stp x29, x30, [sp, #-N]! and its allocation), and sp's move differs from it by what the call's
    // area grows or shrinks: $none's 0 → 64 bytes and $twelve's 64 → 32. Executing it under PAC is
    // Arm64TailCall.authenticatesBeforeBranching's, on a PAC lane (Linux under qemu -cpu max).
    auto const words = wordsOf(codeFor(StackArguments, OperatingSystemAbi::SystemV));
    auto const autia1716 = wordOf(Mnemonic::Autia1716);
    auto const immediateInto =
        [&](std::size_t at, uint32_t destination, uint32_t source) -> std::optional<int64_t> {
        // One or two add immediates into destination, the first from source: their sum.
        auto sum = std::optional<int64_t> {};
        for (auto const word: std::span { words }.subspan(at))
        {
            if (!isForm(word, Mnemonic::AddImmediateX) || (word & 0x1F) != destination
                || ((word >> 5) & 0x1F) != (sum ? destination : source))
                break;
            sum = sum.value_or(0) + arithmeticImmediateOf(word);
        }
        return sum;
    };
    auto differences = std::vector<int64_t> {};
    for (auto const index: std::views::iota(std::size_t { 3 }, words.size()))
    {
        if (words[index] != autia1716)
            continue;
        REQUIRE(index + 2 < words.size());
        CHECK(words[index - 1] == 0xAA1E'03F1U); // mov x17, x30
        CHECK(words[index + 1] == 0xAA11'03FEU); // mov x30, x17
        // The modifier: x16 from sp, one or two words before the mov.
        auto start = index - 2;
        if (isForm(words[start - 1], Mnemonic::AddImmediateX) && (words[start - 1] & 0x1F) == 16)
            --start;
        auto const modifier = immediateInto(start, 16, Sp);
        REQUIRE(modifier.has_value());
        // The prologue's frame: its record's push and the allocation after the saves.
        auto const pushesRecord = [&](std::size_t at) {
            return isForm(words[at], Mnemonic::StpXPreIndex) && (words[at] & 0x1F) == 29
                   && ((words[at] >> 5) & 0x1F) == Sp;
        };
        auto const allocates = [&](std::size_t at) {
            return isForm(words[at], Mnemonic::SubImmediateX) && (words[at] & 0x1F) == Sp
                   && ((words[at] >> 5) & 0x1F) == Sp;
        };
        auto prologue = start;
        while (prologue > 0 && !pushesRecord(prologue))
            --prologue;
        auto allocation = prologue;
        while (allocation < start && !allocates(allocation))
            ++allocation;
        auto body = int64_t { 0 };
        while (isForm(words[allocation], Mnemonic::SubImmediateX) && (words[allocation] & 0x1F) == Sp)
            body += arithmeticImmediateOf(words[allocation++]);
        CHECK(*modifier == -pairOffsetOf(words[prologue]) + body);
        // sp's one move to the callee's entry, then the branch.
        auto const move = immediateInto(index + 2, Sp, Sp);
        REQUIRE(move.has_value());
        differences.push_back(*move - *modifier);
    }
    std::ranges::sort(differences);
    CHECK(differences == std::vector<int64_t> { -64, 32 });
}

TEST_CASE("Arm64TailCall.contextSlotFramesOfEveryShape")
{
    // A module that reloads its context (a cross-instance return_call_indirect) keeps the context slot at
    // [x29, #16], the saves past it, all one save area rounded to 16 (frameShapeOf()); the register
    // allocator's frame must count it so (StackRule::saveAreaBytes()), or a frame of an even count of saves
    // and an odd count of spill slots is 16 bytes short of its shape. Functions of 1 to 40 values live across
    // a call reach every parity of saves (x19–x26, d8–d15) and spills; each runs as the reference does.
    for (auto const live: std::views::iota(1, 41))
    {
        CAPTURE(live);
        auto locals = std::string {};
        auto sets = std::string {};
        auto sum = std::string { "(i64.const 0)" };
        for (auto const index: std::views::iota(0, live))
        {
            locals += index % 3 == 0 ? " f64" : " i64";
            auto const value = std::format("(i64.add (local.get 0) (i64.const {}))", index + 1);
            sets += index % 3 == 0 ? std::format(" (local.set {} (f64.convert_i64_s {}))", index + 1, value)
                                   : std::format(" (local.set {} {})", index + 1, value);
            auto const read = index % 3 == 0 ? std::format("(i64.trunc_f64_s (local.get {}))", index + 1)
                                             : std::format("(local.get {})", index + 1);
            sum = std::format("(i64.add {} {})", sum, read);
        }
        auto const wat = std::format(R"((module
  (type $step (func (param i64) (result i64)))
  (table $t 1 funcref)
  (elem (table $t) (i32.const 0) func $callee)
  (func $callee (type $step) (i64.add (local.get 0) (i64.const 1)))
  (func $tail (type $step) (return_call_indirect $t (type $step) (local.get 0) (i32.const 0)))
  (func (param i64) (result i64) (local{0}){1}
    (drop (call $tail (local.get 0)))
    {2})
))",
                                     locals,
                                     sets,
                                     sum);
        auto const module = moduleOf(wat);
        auto instance = compiled(module);
        auto const arguments = std::vector<Value> { I64 { 5 } };
        CHECK(instance->call(2, arguments) == runReference(module, 2, arguments).outcome);
    }
}
