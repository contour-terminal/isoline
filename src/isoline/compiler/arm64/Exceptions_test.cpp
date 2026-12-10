// SPDX-License-Identifier: Apache-2.0
// Exception handling on arm64 (P5b Task 15, Decisions D15–D18): throw sites that record the exit frame with
// adr, landing pads that start with bti j where the row pads (and reload x27 from the context slot), the
// resume sequence with GCS's pop of the native frames left, and the executed parity with the reference
// interpreter: every catch clause, rethrow through throw_ref, a host's throw through CallHost (and through a
// host tail call's Discarded site), traps that no clause catches, deep recursion, and unwinding across
// instances and modules. Executed where the host runs arm64 code (natively, or under qemu-user:
// scripts/arm64-cross.sh), compiled and then skipped elsewhere; the shapes are read on every host, for each
// OS's row.

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostArchitecture.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/StackMapBuilder.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Hardening.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/FrameWalker.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/RequireShadowStacks.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::Feature;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompiledCode;
using isoline::compiler::arm64::codeWordAt;
using isoline::compiler::arm64::Mnemonic;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Thrown;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

using Called = std::expected<std::vector<Value>, Abrupt>;

/// A compile for arm64 in @p mode with exception handling among its features, as an engine that enables it
/// compiles (its calls then sites, whatever the module uses).
[[nodiscard]] CompileConfig exceptionConfig(ExecutionMode mode, OperatingSystemAbi abi)
{
    auto config = configFor(Architecture::Arm64, mode, {});
    config.target.abi = abi;
    config.features = config.features.with(Feature::ExceptionHandling).with(Feature::TailCall);
    return config;
}

/// @p module compiled for arm64 in @p mode and instantiated with @p options; compiled, then skipped, on a
/// host that runs no arm64 code.
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(
    std::shared_ptr<isoline::validate::ValidatedModule const> const& module,
    ExecutionMode mode,
    InstanceOptions options = {})
{
    auto const config = exceptionConfig(mode, isoline::HostOperatingSystemAbi);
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

/// The code of @p wat compiled for arm64 under @p abi's row, on any host.
[[nodiscard]] CompiledCode codeFor(std::string_view wat, OperatingSystemAbi abi)
{
    auto const code = compileModule(*moduleOf(wat), exceptionConfig(ExecutionMode::Deterministic, abi));
    if (!code)
        UNSCOPED_INFO("refused: " << describe(code.error()));
    REQUIRE(code.has_value());
    return (*code)->compiled();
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

/// The word of @p code at byte offset @p offset.
[[nodiscard]] uint32_t wordAt(CompiledCode const& code, std::size_t offset)
{
    return codeWordAt(std::as_bytes(std::span { code.code }), offset);
}

/// ldr x27, [x29, #slot]: the context slot's reload, at the frame offset contextSlot() names.
[[nodiscard]] uint32_t contextReloadWord()
{
    auto const slot = isoline::compiler::contextSlot(Architecture::Arm64).frameOffset;
    REQUIRE(slot >= 0);
    // LDR (unsigned offset, 64-bit): imm12 = slot / 8, Rn = x29, Rt = x27.
    return 0xF940'0000U | (static_cast<uint32_t>(slot / 8) << 10) | (29U << 5) | 27U;
}

/// str x27, [x29, #slot]: the prologue's store of the context to its slot.
[[nodiscard]] uint32_t contextStoreWord()
{
    return contextReloadWord() & ~(uint32_t { 1 } << 22);
}

/// Whether @p called ended with @p trap.
[[nodiscard]] bool trapped(Called const& called, TrapCode trap)
{
    if (called)
        return false;
    auto const* ended = std::get_if<Trap>(&called.error());
    return ended != nullptr && ended->code == trap;
}

/// Whether @p called ended with an uncaught exception.
[[nodiscard]] bool threw(Called const& called)
{
    return !called && std::holds_alternative<Thrown>(called.error());
}

/// The results @p values, as a call's.
[[nodiscard]] Called resultsOf(std::vector<Value> values)
{
    return Called { std::move(values) };
}

/// Every catch clause, rethrow, an uncaught throw, a null throw_ref, a trap no clause catches, recursion that
/// throws from its bottom, locals the handlers read, and a catch to a loop's label.
constexpr auto Clauses = std::string_view { R"((module
  (tag $e (param i32))
  (tag $other (param i64))
  (func $thrower (param i32) (throw $e (local.get 0)))
  (func $middle (param i32) (call $thrower (local.get 0)))
  ;; 2: catch by tag; the handler reads a local set before the call.
  (func (param i32) (result i32) (local $kept i32)
    (local.set $kept (i32.mul (local.get 0) (i32.const 3)))
    (block $h (result i32)
      (drop
        (block $o (result i64)
          (try_table (catch $other $o) (catch $e $h) (call $middle (local.get 0)))
          (i64.const 0)))
      (i32.const -1)
      (return))
    (i32.add (local.get $kept)))
  ;; 3: catch_ref, then throw_ref, caught again outside.
  (func (param i32) (result i32) (local $caught exnref)
    (block $outer (result i32)
      (try_table (catch $e $outer)
        (block $h (result i32 exnref)
          (try_table (catch_ref $e $h) (call $middle (local.get 0)))
          (unreachable))
        (local.set $caught)
        (drop)
        (throw_ref (local.get $caught)))
      (unreachable))
    (i32.add (i32.const 1000)))
  ;; 4: catch_all.
  (func (param i32) (result i32)
    (block $h
      (try_table (catch_all $h) (call $middle (local.get 0)))
      (return (i32.const -1)))
    (i32.const 42))
  ;; 5: catch_all_ref, rethrown and caught by tag.
  (func (param i32) (result i32)
    (block $outer (result i32)
      (try_table (catch $e $outer)
        (block $h (result exnref)
          (try_table (catch_all_ref $h) (call $middle (local.get 0)))
          (unreachable))
        (throw_ref))
      (unreachable))
    (i32.mul (i32.const 2)))
  ;; 6: uncaught.
  (func (param i32) (result i32) (call $middle (local.get 0)) (i32.const 0))
  ;; 7: throw_ref of a null.
  (func (param i32) (result i32)
    (block $h (try_table (catch_all $h) (throw_ref (ref.null exn))))
    (i32.const 0))
  ;; 8: a trap inside a catch_all is no exception.
  (func (param i32) (result i32)
    (block $h (try_table (catch_all $h) (unreachable)))
    (i32.const 0))
  ;; 9: recursion of depth n, thrown at its bottom.
  (func $recurse (param i32)
    (if (i32.eqz (local.get 0)) (then (throw $e (i32.const 7))))
    (call $recurse (i32.sub (local.get 0) (i32.const 1))))
  ;; 10: catches recursion's throw.
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $recurse (local.get 0)))
      (i32.const -1)
      (return))
    (i32.add (local.get 0)))
  ;; 11: a catch to a loop's label: each throw goes round once more, until n is 0.
  (func (param i32) (result i32) (local $sum i32)
    (i32.const 0)
    (loop $again (param i32)
      (local.set $sum (i32.add (local.get $sum)))
      (if (i32.eqz (local.get 0)) (then (return (local.get $sum))))
      (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
      (try_table (catch $e $again) (call $thrower (local.get 0))))
    (i32.const -1))
  ;; 13 is below: the inner try_table's clause misses, the outer's catches.
  ;; 12: a throw caught in its own frame.
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (throw $e (i32.add (local.get 0) (i32.const 5))))
      (i32.const -1))
    (i32.add (i32.const 100)))
  ;; 13: the inner try_table's clause (by $other) misses, the outer's catches: the outer's pad is the
  ;; site's second, after the inner's.
  (func (param i32) (result i32)
    (block $outer (result i32)
      (try_table (catch $e $outer)
        (drop
          (block $x (result i64)
            (try_table (catch $other $x) (call $middle (local.get 0)))
            (i64.const 0))))
      (i32.const -1)
      (return))
    (i32.add (i32.const 10)))
))" };

/// Clauses' functions, by code index.
enum class Clause : uint8_t
{
    ByTag = 2,
    RefRethrown = 3,
    All = 4,
    AllRefRethrown = 5,
    Uncaught = 6,
    NullReference = 7,
    TrapInside = 8,
    Recursion = 10,
    LoopLabel = 11,
    OwnFrame = 12,
    InnerMisses = 13,
};

/// Calls Clauses' @p function with @p argument compiled in @p mode, and on the reference interpreter,
/// checking that both end alike and poll alike at every site (the Unwind polls among them).
void checkParity(ExecutionMode mode, Clause function, int32_t argument)
{
    auto const module = moduleOf(Clauses);
    auto const arguments = std::vector<Value> { I32 { static_cast<uint32_t>(argument) } };
    auto polls = isoline::runtime::testing::PollCounter {};
    auto instance = compiled(module, mode, InstanceOptions { .observer = &polls });
    auto const outcome = instance->call(std::to_underlying(function), arguments);
    auto referencePolls = isoline::runtime::testing::PollCounter {};
    auto const reference = runReference(
        module, std::to_underlying(function), arguments, InstanceOptions { .observer = &referencePolls });
    INFO("function " << std::to_underlying(function) << ", argument " << argument);
    if (threw(reference.outcome))
        CHECK(threw(outcome));
    else
        CHECK(outcome == reference.outcome);
    for (auto const& row: isoline::runtime::PollSiteTable)
    {
        INFO(row.name);
        CHECK(polls.count(row.site) == referencePolls.count(row.site));
    }
    // Every frame the catch left was released: the store is back at its depth and stack before the call.
    CHECK(instance->call(std::to_underlying(Clause::OwnFrame), arguments)
          == resultsOf({ I32 { static_cast<uint32_t>(argument + 105) } }));
}

} // namespace

TEST_CASE("Arm64Exceptions.landingPadsAreBtiJ")
{
    // Every landing pad of every site (CompiledCode::landingPads) starts with bti j where the row pads with
    // BTI (SystemV), then reloads x27 from the context slot, which the prologue stored at the same offset;
    // without pads (Apple, Windows) the reload is its first word. The resume sequence enters it by br x17
    // (BTYPE 01), which bti j accepts.
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple, OperatingSystemAbi::Windows })
    {
        INFO("abi " << static_cast<int>(abi));
        auto const code = codeFor(Clauses, abi);
        REQUIRE_FALSE(code.landingPads.empty());
        // Each site's pads are its own run: one per clause along its handler chain, the runs tiling the
        // table.
        auto padsCovered = uint64_t { 0 };
        for (auto const& site: code.exceptionSites)
        {
            auto clauses = uint32_t { 0 };
            for (auto link = site.innermostHandler; link != isoline::compiler::NoHandler;
                 link = code.handlers[link].parent)
                clauses += code.handlers[link].clausesCount;
            CHECK(site.landingPadCount == clauses);
            CHECK(site.firstLandingPad == padsCovered);
            padsCovered += site.landingPadCount;
        }
        CHECK(padsCovered == code.landingPads.size());
        auto const pads =
            isoline::compiler::arm64::hardeningFor(abi).pads == isoline::compiler::arm64::LandingPads::Bti;
        for (auto const pad: code.landingPads)
        {
            INFO("pad at " << pad);
            auto at = std::size_t { pad };
            if (pads)
            {
                CHECK(wordAt(code, at) == wordOf(Mnemonic::BtiJ));
                at += 4;
            }
            CHECK(wordAt(code, at) == contextReloadWord());
        }
        // The prologue keeps the context where the pads read it.
        auto const bytes = code.code.size();
        auto stores = std::size_t { 0 };
        for (auto offset = std::size_t { 0 }; offset + 4 <= bytes; offset += 4)
            stores += wordAt(code, offset) == contextStoreWord() ? 1U : 0U;
        CHECK(stores >= code.functionOffsets.size());
    }
}

TEST_CASE("Arm64Exceptions.stubExitRecordsFrameAndReturn")
{
    // P5b Decision D17 with adr: before every call that may unwind (Throw, ThrowReference, CallHost), adr x17
    // of the return address the walk starts at, then stp x29, x17 into the exit frame. That address is the
    // call's own (five words on) for a throw and a host tail call's Discarded site, or the dispatched call's
    // in-line return address for its host path; either way a site of the code.
    constexpr auto Wat = std::string_view { R"((module
  (import "host" "f" (func $host (param i32)))
  (tag $e (param i32))
  (func (param i32) (throw $e (local.get 0)))
  (func (param exnref) (throw_ref (local.get 0)))
  (func (param i32) (call $host (local.get 0)))
  (func (param i32) (return_call $host (local.get 0)))
))" };
    auto const code = codeFor(Wat, OperatingSystemAbi::SystemV);
    auto const exitAt =
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::ExitFramePointer).offset;
    // stp x29, x17, [x28, #exit]: STP (signed offset, 64-bit), imm7 = exit / 8.
    auto const exitPair =
        0xA900'0000U | ((static_cast<uint32_t>(exitAt / 8) & 0x7FU) << 15) | (17U << 10) | (28U << 5) | 29U;
    auto recorded = std::vector<uint32_t> {};
    for (auto offset = std::size_t { 4 }; offset + 4 <= code.code.size(); offset += 4)
    {
        if (wordAt(code, offset) != exitPair)
            continue;
        auto const adr = wordAt(code, offset - 4);
        REQUIRE(isForm(adr, Mnemonic::Adr));
        REQUIRE((adr & 0x1FU) == 17U);
        auto immediate = static_cast<int64_t>(((adr >> 5) & 0x7FFFFU) << 2 | ((adr >> 29) & 0x3U));
        if (immediate >= (int64_t { 1 } << 20))
            immediate -= int64_t { 1 } << 21;
        recorded.push_back(static_cast<uint32_t>(static_cast<int64_t>(offset - 4) + immediate));
    }
    // One per throw, throw_ref and host call (the tail one's too).
    CHECK(recorded.size() == 4);
    for (auto const returnOffset: recorded)
    {
        INFO("exit at " << returnOffset);
        CHECK(isoline::compiler::findExceptionSite(code.exceptionSites, returnOffset) != nullptr);
    }
    // The host tail call's site is Discarded: a native frame only.
    CHECK(std::ranges::count(code.exceptionSites,
                             isoline::compiler::SiteKind::Discarded,
                             &isoline::compiler::ExceptionSite::kind)
          == 1);
}

TEST_CASE("Arm64Exceptions.resumeSequenceShape")
{
    // The resume sequence (P5b Decision D15): Resume tested in w0 (anything else to the pending exit), the
    // GCS row's pop of physicalFrames entries (count in w17), then sp, x29 and br x17 to the pad, read from
    // ExecutionState::resume.
    auto const code = codeFor(Clauses, OperatingSystemAbi::SystemV);
    auto const pop = isoline::compiler::machine::shadowStackRow(Architecture::Arm64).popCode;
    REQUIRE_FALSE(pop.empty());
    auto const bytes = std::as_bytes(std::span { code.code });
    auto found = std::size_t { 0 };
    for (auto offset = std::size_t { 0 }; offset + pop.size() <= bytes.size(); offset += 4)
    {
        if (!std::ranges::equal(bytes.subspan(offset, pop.size()), pop))
            continue;
        ++found;
        // ldr w17, [x28, #physicalFrames] right before.
        CHECK(isForm(wordAt(code, offset - 4), Mnemonic::LdrW));
        CHECK((wordAt(code, offset - 4) & 0x3FFU) == ((28U << 5) | 17U));
        // b.ne to the pending exit, after cmp w0, #2.
        CHECK(isForm(wordAt(code, offset - 8), Mnemonic::BCond));
        CHECK(isForm(wordAt(code, offset - 12), Mnemonic::SubsImmediateW));
        auto const after = offset + pop.size();
        CHECK(isForm(wordAt(code, after), Mnemonic::LdrX));     // x16 = resume.stackPointer
        CHECK(isForm(wordAt(code, after + 8), Mnemonic::LdrX)); // x29 = resume.framePointer
        CHECK((wordAt(code, after + 8) & 0x1FU) == 29U);
        CHECK(isForm(wordAt(code, after + 12), Mnemonic::LdrX)); // x17 = resume.landingPad
        CHECK(wordAt(code, after + 16) == (wordOf(Mnemonic::Br) | (17U << 5)));
    }
    // One per function that may take Resume.
    CHECK(found >= 4);
}

TEST_CASE("Arm64Exceptions.catchClausesMatchTheReference")
{
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        INFO("mode " << static_cast<int>(mode));
        checkParity(mode, Clause::ByTag, 5);
        checkParity(mode, Clause::RefRethrown, 6);
        checkParity(mode, Clause::All, 7);
        checkParity(mode, Clause::AllRefRethrown, 8);
        checkParity(mode, Clause::OwnFrame, 9);
        checkParity(mode, Clause::LoopLabel, 4);
        checkParity(mode, Clause::InnerMisses, 6);
    }
}

TEST_CASE("Arm64Exceptions.trapsAndUncaughtMatchTheReference")
{
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto instance = compiled(moduleOf(Clauses), mode);
        auto const one = std::vector<Value> { I32 { 1 } };
        CHECK(threw(instance->call(std::to_underlying(Clause::Uncaught), one)));
        CHECK(trapped(instance->call(std::to_underlying(Clause::NullReference), one),
                      TrapCode::NullExceptionReference));
        CHECK(trapped(instance->call(std::to_underlying(Clause::TrapInside), one), TrapCode::Unreachable));
        // The instance runs on, every frame released.
        CHECK(instance->call(std::to_underlying(Clause::ByTag), one) == resultsOf({ I32 { 4 } }));
        checkParity(mode, Clause::Uncaught, 3);
        checkParity(mode, Clause::NullReference, 3);
        checkParity(mode, Clause::TrapInside, 3);
    }
}

TEST_CASE("Arm64Exceptions.deepRecursionUnwinds")
{
    // Depths 0 to 200: the frames the throw leaves, released one by one, as the reference counts them.
    for (auto const depth: { 0, 1, 2, 17, 200 })
        checkParity(ExecutionMode::Deterministic, Clause::Recursion, depth);
    // Past the call depth: the recursion traps before it throws, and no catch hides it.
    auto instance = compiled(moduleOf(Clauses), ExecutionMode::Deterministic);
    CHECK(
        trapped(instance->call(std::to_underlying(Clause::Recursion), std::vector<Value> { I32 { 100'000 } }),
                TrapCode::CallStackExhausted));
    CHECK(instance->call(std::to_underlying(Clause::Recursion), std::vector<Value> { I32 { 3 } })
          == resultsOf({ I32 { 10 } }));
}

TEST_CASE("Arm64Exceptions.payloadOfEveryTypeArrives")
{
    // A payload of every number type, a null and a non-null externref and funcref, an exnref, and 40 values
    // (past the registers, and past one cell window), each where its pad reads it. (No v128: arm64 defers
    // SIMD to P5b-c, so a tag of one is refused.)
    constexpr auto Wat = std::string_view { R"((module
  (tag $mixed (param i32 i64 f32 f64 externref externref funcref funcref))
  (elem declare func $throwMixed)
  (tag $wide (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
                    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64))
  (tag $holds (param exnref))
  (tag $small (param i32))
  (func $throwMixed (param externref)
    (throw $mixed (i32.const -7) (i64.const 0x1122334455667788) (f32.const 1.5) (f64.const -2.25)
                  (ref.null extern) (local.get 0) (ref.null func) (ref.func $throwMixed)))
  (func (param externref) (result i32 i64 f32 f64 externref externref funcref funcref)
    (block $h (result i32 i64 f32 f64 externref externref funcref funcref)
      (try_table (catch $mixed $h) (call $throwMixed (local.get 0)))
      (unreachable)))
  (func $throwWide (param i64)
    (throw $wide
      (local.get 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5) (i64.const 6)
      (i64.const 7) (i64.const 8) (i64.const 9) (i64.const 10) (i64.const 11) (i64.const 12) (i64.const 13)
      (i64.const 14) (i64.const 15) (i64.const 16) (i64.const 17) (i64.const 18) (i64.const 19)
      (i64.const 20) (i64.const 21) (i64.const 22) (i64.const 23) (i64.const 24) (i64.const 25)
      (i64.const 26) (i64.const 27) (i64.const 28) (i64.const 29) (i64.const 30) (i64.const 31)
      (i64.const 32) (i64.const 33) (i64.const 34) (i64.const 35) (i64.const 36) (i64.const 37)
      (i64.const 38) (i64.add (local.get 0) (i64.const 39))))
  (func (param i64) (result i64) (local $i i32)
    (block $h (result i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
                      i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
      (try_table (catch $wide $h) (call $throwWide (local.get 0)))
      (unreachable))
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add)
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add)
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add)
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add))
  (func (param i32) (result i32)
    (block $got (result exnref)
      (try_table (catch $holds $got)
        (block $h (result exnref)
          (try_table (catch_all_ref $h) (throw $small (local.get 0)))
          (unreachable))
        (throw $holds))
      (unreachable))
    (block $last (param exnref) (result i32)
      (try_table (param exnref) (catch $small $last) (throw_ref))
      (unreachable))
    (block $null (result exnref)
      (try_table (catch $holds $null) (throw $holds (ref.null exn)))
      (unreachable))
    (ref.is_null)
    (i32.add))
))" };
    auto const module = moduleOf(Wat);
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto instance = compiled(module, mode);
        auto const external =
            isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Extern,
                                    .heap = { .kind = isoline::binary::AbstractHeapType::Extern },
                                    .address = 42 };
        auto const mixedArguments = std::vector<Value> { external };
        auto const mixed = instance->call(1, mixedArguments);
        CHECK(mixed == runReference(module, 1, mixedArguments).outcome);
        auto const wideArguments = std::vector<Value> { I64 { 1000 } };
        auto const wide = instance->call(3, wideArguments);
        CHECK(wide == runReference(module, 3, wideArguments).outcome);
        CHECK(wide == resultsOf({ I64 { 1000 + 741 + 1039 } }));
        auto const references = std::vector<Value> { I32 { 0 } };
        CHECK(instance->call(4, references) == runReference(module, 4, references).outcome);
    }
}

TEST_CASE("Arm64Exceptions.crossInstanceCatchReloadsContext")
{
    // Instance B throws from its own frame, with its own memory; instance A, which imports B's thrower and
    // tag, catches it, then reads its memory: the pad reloaded A's x27 from A's context slot, so the read is
    // A's byte, not B's, and the dispatch view is A's (a call through A's table after the catch).
    constexpr auto Thrower = std::string_view { R"((module
  (memory (export "memory") 1)
  (data (i32.const 0) "\0b")
  (tag $e (export "e") (param i32))
  (func (export "throw") (param i32) (throw $e (i32.load8_u (i32.const 0))))
))" };
    constexpr auto Catcher = std::string_view { R"((module
  (import "b" "throw" (func $throw (param i32)))
  (import "b" "e" (tag $e (param i32)))
  (memory 1)
  (data (i32.const 0) "\0a")
  (table funcref (elem $seven))
  (func $seven (result i32) (i32.const 7))
  (func (export "catch") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $throw (local.get 0)))
      (i32.const -1)
      (return))
    (i32.shl (i32.const 8))
    (i32.add (i32.load8_u (i32.const 0)))
    (i32.shl (i32.const 8))
    (i32.add (call_indirect (result i32) (i32.const 0))))
))" };
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto thrower = compiled(moduleOf(Thrower), mode);
        auto& store = thrower->store();
        auto const& own = store.moduleInstance(thrower->context().moduleInstance);
        using isoline::runtime::ExternValue;
        auto const catcher = thrower->instantiateBeside(
            moduleOf(Catcher),
            { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = own.functions[0] },
              ExternValue { .kind = isoline::binary::ExternKind::Tag, .address = own.tags[0] } });
        REQUIRE(catcher.has_value());
        // The catcher's functions: the import, $seven, then "catch".
        auto const result = thrower->invoke((*catcher)[2], std::vector<Value> { I32 { 1 } });
        CHECK(result == resultsOf({ I32 { (0x0bU << 16) | (0x0aU << 8) | 7U } }));
    }
}

TEST_CASE("Arm64Exceptions.unwindsAcrossModulesWithAndWithoutSites")
{
    // A frame of a module compiled without exception handling, its calls no sites (D15, frames without
    // sites), between the thrower and the catcher, both of modules with sites: the walk leaves it as a frame
    // without handlers, never reading its context slot, and the catch lands in the catcher's own frame.
    constexpr auto Thrower = std::string_view { R"((module
  (tag $e (export "e") (param i32))
  (func (export "throw") (param i32) (throw $e (local.get 0)))
))" };
    constexpr auto Plain = std::string_view { R"((module
  (import "a" "throw" (func $throw (param i32)))
  (func (export "pass") (param i32) (call $throw (i32.add (local.get 0) (i32.const 1))))
))" };
    constexpr auto Catcher = std::string_view { R"((module
  (import "p" "pass" (func $pass (param i32)))
  (import "a" "e" (tag $e (param i32)))
  (func (export "catch") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $pass (local.get 0)))
      (i32.const -1))
    (i32.add (i32.const 100)))
))" };
    auto const plainConfig = configFor(Architecture::Arm64, ExecutionMode::Deterministic, {});
    REQUIRE_FALSE(plainConfig.features.has(Feature::ExceptionHandling));
    auto const plain = compileModule(*moduleOf(Plain), plainConfig);
    REQUIRE(plain.has_value());
    CHECK((*plain)->compiled().exceptionSites.empty());
    if (!hostRuns(Architecture::Arm64))
        SKIP("the code is arm64's");
    auto thrower = compiled(moduleOf(Thrower), ExecutionMode::Deterministic);
    auto const& own = thrower->store().moduleInstance(thrower->context().moduleInstance);
    using isoline::runtime::ExternValue;
    // The plain module compiled without the feature, in the same store: its frame has no site.
    auto const passing = thrower->instantiateBeside(
        moduleOf(Plain),
        plainConfig,
        { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = own.functions[0] } });
    REQUIRE(passing.has_value());
    REQUIRE(thrower->besideCode().size() == 1);
    CHECK(thrower->besideCode()[0]->compiled().exceptionSites.empty());
    CHECK_FALSE(thrower->besideCode()[0]->compiled().config.features.has(Feature::ExceptionHandling));
    auto const catcher = thrower->instantiateBeside(
        moduleOf(Catcher),
        { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = (*passing)[1] },
          ExternValue { .kind = isoline::binary::ExternKind::Tag, .address = own.tags[0] } });
    REQUIRE(catcher.has_value());
    CHECK(thrower->invoke((*catcher)[1], std::vector<Value> { I32 { 5 } }) == resultsOf({ I32 { 106 } }));
}

TEST_CASE("Arm64Exceptions.hostThrowsThroughCallHost")
{
    // A host function that throws (Thrown) through CallHost: the unwinding starts at the dispatched call's
    // site, which the host path recorded as its exit, and the catcher's clause catches it; through a host
    // tail call, from its Discarded site, whose frame is popped physically only. Both as the reference ends
    // them.
    constexpr auto Wat = std::string_view { R"((module
  (import "host" "tag" (tag $t (param i32)))
  (import "host" "throws" (func $throws (param i32)))
  (func $tail (param i32) (return_call $throws (local.get 0)))
  (func $indirectTail (param i32) (return_call_indirect (param i32) (local.get 0) (i32.const 0)))
  (table funcref (elem $throws))
  ;; 3: through a call of the import.
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $t $h) (call $throws (local.get 0)))
      (i32.const -1)
      (return))
    (i32.add (i32.const 1)))
  ;; 4: through a tail call of it, then an indirect one.
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $t $h) (call $tail (local.get 0)))
      (i32.const -1)
      (return))
    (block $g (result i32)
      (try_table (catch $t $g) (call $indirectTail (local.get 0)))
      (i32.const -1)
      (return))
    (i32.add))
  ;; 5: uncaught.
  (func (param i32) (result i32) (call $throws (local.get 0)) (i32.const 0))
))" };
    auto const module = moduleOf(Wat);
    auto tag = isoline::runtime::TagAddr {};
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        tag = store
                  .addTag(store.internType(
                      isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} }))
                  .value();
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} },
            isoline::runtime::makeHostFunction(
                [&](isoline::runtime::HostContext& context,
                    std::span<Value const> arguments,
                    std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const exception = context.addException(tag, std::vector<Value> { arguments[0] });
                    if (!exception)
                        return std::unexpected { exception.error() };
                    return std::unexpected { Abrupt { Thrown { .exception = *exception } } };
                }));
        REQUIRE(address.has_value());
        return std::vector {
            isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Tag, .address = tag },
            isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address }
        };
    };
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto instance = compiled(module, mode, options);
        auto const arguments = std::vector<Value> { I32 { 20 } };
        // Code indices: the import is function 0.
        CHECK(instance->call(2, arguments) == resultsOf({ I32 { 21 } }));
        CHECK(instance->call(2, arguments) == runReference(module, 2, arguments, options).outcome);
        CHECK(instance->call(3, arguments) == resultsOf({ I32 { 40 } }));
        CHECK(instance->call(3, arguments) == runReference(module, 3, arguments, options).outcome);
        CHECK(threw(instance->call(4, arguments)));
        CHECK(instance->call(2, arguments) == resultsOf({ I32 { 21 } }));
    }
}

TEST_CASE("Arm64Exceptions.gcsPopsPhysicalFrames", "[gcs][shadow-stack]")
{
    // Under GCS (qemu -cpu max, glibc.cpu.aarch64_gcs=3): every catch pops exactly the native frames it left,
    // a host tail call's Discarded one among them, so that the catching frame's ret, and every one after it,
    // meets its own entry. A wrong count ends the process at the next ret.
    isoline::execution::testing::requireShadowStacks();
    for (auto const depth: { 0, 1, 50 })
        checkParity(ExecutionMode::Deterministic, Clause::Recursion, depth);
    checkParity(ExecutionMode::Deterministic, Clause::RefRethrown, 3);
    checkParity(ExecutionMode::Deterministic, Clause::OwnFrame, 3);
}

TEST_CASE("Arm64Exceptions.specBinariesCompile")
{
    // Every module of the pinned suite's exception-handling scripts that validates compiles for arm64 under
    // every OS row and mode: no refusal but a module's own.
    auto binaries = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator {
             std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec" / "wasm3" / "core"
             / "exceptions" })
        if (entry.is_regular_file() && entry.path().extension() == ".wasm")
            binaries.push_back(entry.path());
    std::ranges::sort(binaries);
    REQUIRE(binaries.size() > 10);
    for (auto const& path: binaries)
    {
        auto const bytes = core::platform::NativeFileSystem::instance().readFile(path);
        REQUIRE(bytes.has_value());
        auto const loaded = isoline::validate::ValidatedModule::load(std::as_bytes(std::span { *bytes }),
                                                                     isoline::FeatureSet::all(),
                                                                     isoline::binary::DecodeLimits {});
        if (!loaded)
            continue;
        for (auto const abi:
             { OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple, OperatingSystemAbi::Windows })
            for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
            {
                auto const code = compileModule(**loaded, exceptionConfig(mode, abi));
                INFO(path.filename().string() << ": " << (code ? std::string {} : describe(code.error())));
                CHECK(code.has_value());
            }
    }
}

TEST_CASE("Arm64Exceptions.noStaleExitFrame")
{
    // Module X records sites: A calls D, whose host call records its exit and returns normally; D returns. A
    // then calls B of module Y, compiled without the feature, whose CallHost records no exit, and whose host
    // throws. The exit a stub recorded is spent when it returns, so the walk from B's CallHost starts at none
    // and the exception leaves as Thrown, never at D's frame, which has returned (an invariant's abort, or a
    // frame's charge released twice). An engine compiles all its modules with one feature set (D15), so a
    // site-less module beside one with sites arises only here.
    constexpr auto X = std::string_view { R"((module
  (import "h" "ok" (func $ok))
  (table (export "t") 1 funcref)
  (func $d (call $ok))
  (func (result i32)
    (call $d)
    (block $h (try_table (catch_all $h) (call_indirect (i32.const 0))) (return (i32.const 0)))
    (i32.const 1))
))" };
    constexpr auto Y = std::string_view { R"((module
  (import "x" "t" (table 1 funcref))
  (import "h" "throws" (func $throws))
  (func $b (call $throws))
  (elem (i32.const 0) $b)
))" };
    auto tag = isoline::runtime::TagAddr {};
    auto throws = isoline::runtime::FuncAddr {};
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        tag = store.addTag(store.internType(isoline::binary::FuncType {})).value();
        auto const ok = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> /*arguments*/,
                   std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> { return {}; }));
        auto const thrower = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [&](isoline::runtime::HostContext& context,
                    std::span<Value const> /*arguments*/,
                    std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const exception = context.addException(tag, {});
                    if (!exception)
                        return std::unexpected { exception.error() };
                    return std::unexpected { Abrupt { Thrown { .exception = *exception } } };
                }));
        REQUIRE(ok.has_value());
        REQUIRE(thrower.has_value());
        throws = *thrower;
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *ok } };
    };
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        auto const plainConfig = configFor(Architecture::Arm64, mode, {});
        auto x = compiled(moduleOf(X), mode, options);
        auto const& own = x->store().moduleInstance(x->context().moduleInstance);
        using isoline::runtime::ExternValue;
        auto const y = x->instantiateBeside(
            moduleOf(Y),
            plainConfig,
            { ExternValue { .kind = isoline::binary::ExternKind::Table, .address = own.tables[0] },
              ExternValue { .kind = isoline::binary::ExternKind::Func, .address = throws } });
        REQUIRE(y.has_value());
        REQUIRE(x->besideCode().back()->compiled().exceptionSites.empty());
        CHECK(threw(x->call(1, {})));
        // And again: the instance runs on, every frame released.
        CHECK(threw(x->call(1, {})));
    }
}

TEST_CASE("Arm64Exceptions.noHostPathNoCost")
{
    // P5b D15's no cost on the normal path: exit recording and Resume (D17) are out of line, at the stubs
    // that may unwind. A module of the core suite that imports nothing and has no table or element segment
    // (so no call goes through a dispatch row and its host path) and uses no exception handling compiles to
    // the same bytes with the feature in the compile's set and without it: its sites are records only.
    auto const root = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "spec" / "wasm3" / "core";
    auto compared = std::size_t { 0 };
    for (auto const& entry: std::filesystem::directory_iterator { root })
    {
        if (!entry.is_directory())
            continue;
        for (auto const& file: std::filesystem::directory_iterator { entry.path() })
        {
            if (file.path().extension() != ".wasm")
                continue;
            auto const bytes = core::platform::NativeFileSystem::instance().readFile(file.path());
            REQUIRE(bytes.has_value());
            auto const loaded = isoline::validate::ValidatedModule::load(std::as_bytes(std::span { *bytes }),
                                                                         isoline::FeatureSet::all(),
                                                                         isoline::binary::DecodeLimits {});
            if (!loaded)
                continue;
            auto const& module = (*loaded)->module();
            if (!module.imports.empty() || !module.tables.empty() || !module.elements.empty()
                || !module.tags.empty())
                continue;
            auto const without = configFor(Architecture::Arm64, ExecutionMode::Production, {});
            auto const plain = compileModule(**loaded, without);
            auto const with =
                compileModule(**loaded, exceptionConfig(ExecutionMode::Production, without.target.abi));
            if (!plain || !with || !(*plain)->compiled().exceptionSites.empty())
                continue; // refused, or a module that uses exception handling itself
            INFO(file.path().filename().string());
            CHECK((*with)->compiled().code == (*plain)->compiled().code);
            ++compared;
        }
    }
    INFO(compared << " modules compared");
    CHECK(compared > 200);
}

TEST_CASE("Arm64Exceptions.rootCellsAreWhereTheMapSays")
{
    // P5b Decision D16 on arm64's frame: x29 points at the frame record, the bottom of the save area (the
    // context slot and the callee-saved registers lie above it), so a root cell's frame-pointer-relative slot
    // is measured from there, not from the top of the frame as x86-64's push rbp has it. Read by a host
    // function through the exit frame's walk: each cell of the caller's map holds the exnref it was passed
    // (or a null not yet set), $x's at the first call, $x's and $y's at the second. Every callee-saved
    // register is saved (a call with edges clobbers them all), so a slot measured from the wrong end misses
    // by the whole save area.
    constexpr auto Wat = std::string_view { R"((module
  (import "host" "check" (func $check (param exnref)))
  (tag $e (param i32))
  (func (param i32) (result i32) (local $x exnref) (local $y exnref)
    (local.set $x
      (block $h (result exnref)
        (try_table (catch_all_ref $h) (throw $e (local.get 0)))
        (unreachable)))
    (call $check (local.get $x))
    (local.set $y (local.get $x))
    (call $check (local.get $y))
    (i32.const 1))
))" };
    CompiledInstance* running = nullptr;
    auto matches = std::vector<std::size_t> {};
    auto strays = std::size_t { 0 };
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::ExnRef }, .results = {} },
            isoline::runtime::makeHostFunction(
                [&](isoline::runtime::HostContext& /*context*/,
                    std::span<Value const> arguments,
                    std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const root = std::get<isoline::runtime::Ref>(arguments[0]);
                    auto walker =
                        isoline::execution::FrameWalker { *running->record().codeIndex, running->state() };
                    auto const frame = walker.next();
                    auto const* site = frame ? isoline::execution::exceptionSiteOf(*frame) : nullptr;
                    if (site == nullptr)
                    {
                        ++strays;
                        return {};
                    }
                    auto const& code = *frame->code.code;
                    auto const& map = code.stackMaps[site->stackMap];
                    auto matched = std::size_t { 0 };
                    for (auto const slot:
                         std::span { code.stackMapSlots }.subspan(map.firstSlot, map.slotCount))
                    {
                        auto word = uint64_t { 0 };
                        std::memcpy(&word,
                                    reinterpret_cast<void const*>(
                                        frame->framePointer
                                        + static_cast<std::uintptr_t>(static_cast<std::intptr_t>(slot))),
                                    sizeof(word));
                        auto const cell = isoline::execution::decodeReferenceWord(word);
                        if (cell == root)
                            ++matched;
                        else if (cell.kind != isoline::runtime::RefKind::Null)
                            ++strays;
                    }
                    matches.push_back(matched);
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto const module = moduleOf(Wat);
    for (auto const mode: { ExecutionMode::Deterministic, ExecutionMode::Production })
    {
        INFO("mode " << static_cast<int>(mode));
        auto instance = compiled(module, mode, options);
        running = instance.get();
        matches.clear();
        strays = 0;
        CHECK(instance->call(0, std::vector<Value> { I32 { 4 } }) == resultsOf({ I32 { 1 } }));
        CHECK(matches == std::vector<std::size_t> { 1, 2 });
        CHECK(strays == 0);
    }
}
