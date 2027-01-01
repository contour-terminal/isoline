// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/BodyUnits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/LiveInCharge.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/compiler/intermediate/testing/FixedInterruption.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/machine/testing/ForwardingTarget.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/testing/CodeDigest.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/FloatEnvironment.hpp>

using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompiledCode;
using isoline::compiler::CompileError;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::Compiler;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::moduleOf;
using isoline::runtime::CountingArena;
using isoline::runtime::ExecutionMode;

namespace
{

/// A budget no test module reaches.
constexpr auto LargeBudget = uint64_t { 1 } << 32;

/// A module that throws: compiled on every target, whatever exception handling the configuration enables.
constexpr auto ThrowModule = std::string_view { "(module (tag $e) (func (throw $e)))" };

/// A module of several functions over most of what the compiler compiles: calls, loops, memory, tables,
/// globals, float folding and a host import.
constexpr auto Mixed = std::string_view { R"((module
  (import "host" "f" (func $host (param i32) (result i32)))
  (memory 1) (table 2 funcref) (global $g (mut i64) (i64.const 7))
  (type $t (func (param i32) (result i32)))
  (elem (i32.const 0) $host $square)
  (func $square (type $t) (i32.mul (local.get 0) (local.get 0)))
  (func $sum (param i32) (result i32) (local i32)
    (loop $l
      (local.set 1 (i32.add (local.get 1) (call_indirect (type $t) (local.get 0) (i32.rem_u (local.get 0) (i32.const 2)))))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (i32.store (i32.const 8) (local.get 1))
    (global.set $g (i64.extend_i32_u (local.get 1)))
    (i32.load (i32.const 8)))
  (func $floats (result f64)
    (f64.add (f64.mul (f64.const 0x1p-1022) (f64.const 0.5))
             (f64.promote_f32 (f32.div (f32.const 1) (f32.const 3)))))
  (func $switch (param i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (local.get 0)))
      (return (i32.const 10))) (return (i32.const 20))) (i32.const 30)))
)" };

/// A compile of @p wat for @p config on @p arena (cancelled through @p cancellation).
[[nodiscard]] std::expected<CompiledCode, CompileError> compileOf(std::string_view wat,
                                                                  CompileConfig const& config,
                                                                  isoline::runtime::ICountingArena& arena,
                                                                  CompileCancellation const& cancellation)
{
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    return Compiler { config, **target, arena, cancellation }.compile(*moduleOf(wat), {});
}

/// A compile of @p wat for @p config on a large budget.
[[nodiscard]] std::expected<CompiledCode, CompileError> compileOf(std::string_view wat,
                                                                  CompileConfig const& config)
{
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    return compileOf(wat, config, arena, cancellation);
}

/// A counting arena that cancels a compile at its @p at-th allocation.
class CancellingArena final: public isoline::runtime::ICountingArena
{
  public:
    CancellingArena(CompileCancellation& cancellation, uint64_t at) noexcept:
        _arena { LargeBudget, *std::pmr::new_delete_resource() }, _cancellation { &cancellation }, _at { at }
    {
    }

    [[nodiscard]] uint64_t budget() const noexcept override { return _arena.budget(); }
    [[nodiscard]] uint64_t charged() const noexcept override { return _arena.charged(); }
    [[nodiscard]] uint64_t reserved() const noexcept override { return _arena.reserved(); }
    [[nodiscard]] uint64_t peak() const noexcept override { return _arena.peak(); }
    [[nodiscard]] std::expected<void, isoline::runtime::ArenaBudgetExceeded> reserve(
        uint64_t bytes) noexcept override
    {
        return _arena.reserve(bytes);
    }
    void release(uint64_t bytes) noexcept override { _arena.release(bytes); }
    [[nodiscard]] std::optional<isoline::runtime::ArenaRefusal> lastRefusal() const noexcept override
    {
        return _arena.lastRefusal();
    }

    /// The allocations made so far.
    [[nodiscard]] uint64_t allocations() const noexcept { return _allocations; }

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        if (++_allocations == _at)
            _cancellation->cancel();
        return _arena.allocate(bytes, alignment);
    }
    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        _arena.deallocate(pointer, bytes, alignment);
    }
    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    CountingArena _arena;
    CompileCancellation* _cancellation;
    uint64_t _at;
    uint64_t _allocations = 0;
};

/// A target that selects as another, then cancels the compile: what selectFunction() does after selection is
/// give the IR back.
class CancellingAfterSelection final: public isoline::compiler::machine::testing::ForwardingTarget
{
  public:
    /// Selects as @p target, then cancels @p cancellation; both must outlive it.
    CancellingAfterSelection(isoline::compiler::machine::ITarget const& target,
                             CompileCancellation& cancellation) noexcept:
        ForwardingTarget { target }, _cancellation { &cancellation }
    {
    }

    [[nodiscard]] std::expected<isoline::compiler::machine::MachineFunction, CompileError> select(
        isoline::compiler::intermediate::Function const& function,
        isoline::compiler::machine::SelectionContext const& context) const override
    {
        auto selected = ForwardingTarget::select(function, context);
        _cancellation->cancel();
        return selected;
    }

  private:
    CompileCancellation* _cancellation;
};

/// The text of @p count copies of @p text.
[[nodiscard]] std::string repeated(std::string_view text, std::size_t count)
{
    auto result = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        result.append(text);
    return result;
}

/// A function long enough that translation, the passes and register allocation each poll the cancellation
/// several times: a chain of 40'000 dependent additions.
[[nodiscard]] std::string longChain()
{
    return "(module (func (param i32) (result i32)"
           + repeated(" (local.set 0 (i32.add (local.get 0) (i32.const 3)))", 40'000) + " (local.get 0)))";
}

/// One change to compiled code's exception records or spill ranges, whose digest must then differ.
using RecordChange = void (*)(CompiledCode& code);

void setSpillOffset(CompiledCode& code)
{
    code.frames.front().spillOffset = -8;
}

void setSpillBytes(CompiledCode& code)
{
    code.frames.front().spillBytes = 8;
}

void addCallSite(CompiledCode& code)
{
    code.exceptionSites.emplace_back();
}

void addThrowSite(CompiledCode& code)
{
    auto site = isoline::compiler::ExceptionSite {};
    site.kind = isoline::compiler::SiteKind::Throw;
    code.exceptionSites.push_back(site);
}

void addHandler(CompiledCode& code)
{
    code.handlers.emplace_back();
}

void addCatch(CompiledCode& code)
{
    code.catches.emplace_back();
}

void addCatchAll(CompiledCode& code)
{
    auto clause = isoline::compiler::CatchRecord {};
    clause.kind = isoline::binary::CatchKind::CatchAll;
    code.catches.push_back(clause);
}

void addLandingPad(CompiledCode& code)
{
    code.landingPads.push_back(0);
}

void addStackMap(CompiledCode& code)
{
    code.stackMaps.emplace_back();
}

void addStackMapSlot(CompiledCode& code)
{
    code.stackMapSlots.push_back(-16);
}

/// Every record change, each a field or a section the digest must cover.
constexpr auto RecordChanges = std::array<RecordChange, 10> {
    &setSpillOffset, &setSpillBytes, &addCallSite,   &addThrowSite, &addHandler,
    &addCatch,       &addCatchAll,   &addLandingPad, &addStackMap,  &addStackMapSlot,
};

} // namespace

TEST_CASE("Compiler.trampolineFollowsZerosOnEveryTarget")
{
    // UBSan's function check reads the 8 bytes before the trampoline, the one entry C++ calls indirectly, as
    // a signature (0xc105cafe, at -8) and a type hash: a guest constant ending the code before it would make
    // a sanitized executor report a type mismatch on its call (EntryPrefixBytes). Each module ends its
    // functions in a constant holding the signature: a vector of the pool, or a scalar literal.
    using isoline::compiler::machine::Architecture;
    auto const architecture = GENERATE(Architecture::X64, Architecture::Arm64);
    auto const module = GENERATE(as<std::string> {},
                                 "(module)",
                                 "(module (func))",
                                 "(module (func (result v128) (v128.const i32x4 1 2 0xc105cafe 0x897b58be)))",
                                 "(module (func (result v128) (v128.const i32x4 0 0 0xc105cafe 0)) (func))",
                                 "(module (func (result f64) (f64.const 0x1.12345c105cafep-3)))",
                                 "(module (func (result i64) (i64.const 0x12345678c105cafe)))");
    INFO(module);
    auto const code = compileOf(module, configFor(architecture, ExecutionMode::Production, {}));
    REQUIRE(code.has_value());
    CAPTURE(std::to_underlying(architecture), code->trampolineOffset);
    CHECK(isoline::compiler::hasZeroEntryPrefix(code->code, code->trampolineOffset));
}

TEST_CASE("Compiler.isDeterministic")
{
    // The same module and configuration give the same CompiledCode, byte for byte, whatever the heap looked
    // like (tests/determinism checks the same across two processes).
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            auto config = hostConfig(mode, {});
            config.target.abi = abi;
            auto const first = compileOf(Mixed, config);
            REQUIRE(first.has_value());
            // Churn the heap, so that a second compile's allocations land elsewhere.
            auto churn = std::vector<std::vector<std::byte>> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 2'000 }))
                churn.emplace_back(((index * 7919) % 4096) + 1);
            for (auto const index: std::views::iota(std::size_t { 0 }, churn.size()))
                if (index % 3 != 0)
                    churn[index] = {};
            auto const second = compileOf(Mixed, config);
            REQUIRE(second.has_value());
            CHECK(*first == *second);
            CHECK(isoline::compiler::testing::digestOf(*first)
                  == isoline::compiler::testing::digestOf(*second));
            CHECK(first->functionOffsets.size() == 4);
            CHECK(first->adapterOffsets.size() == 4);
            CHECK(first->hostScratchValues == std::vector<uint32_t> { 1 });
        }
}

TEST_CASE("Compiler.digestCoversTheExceptionRecords")
{
    // The exception records and the frames' spill ranges (P5b D15, D16) enter the digest once code has any,
    // each of them; code without any keeps the digest it had before they existed, which the determinism
    // goldens hold it to.
    auto const compiled = compileOf(Mixed, hostConfig(ExecutionMode::Production, {}));
    REQUIRE(compiled.has_value());
    REQUIRE_FALSE(compiled->frames.empty());
    using isoline::compiler::testing::digestOf;
    auto digests = std::vector { digestOf(*compiled) };
    for (auto const change: RecordChanges)
    {
        auto code = *compiled;
        change(code);
        auto const digest = digestOf(code);
        CHECK(std::ranges::find(digests, digest) == digests.end());
        digests.push_back(digest);
    }
}

TEST_CASE("Compiler.hostFloatEnvironmentDoesNotLeak")
{
    // I9: constant folding runs on host float arithmetic, under the IEEE defaults whatever the caller set:
    // rounding upward and flushing subnormals change no byte of the code. Each function folds to a value the
    // departed environment computes otherwise: a subnormal product (flushed to zero), and 1/7 (whose nearest
    // f32 lies below it).
    constexpr auto Folding = std::string_view { R"((module
  (func (result f64) (f64.mul (f64.const 0x1p-1022) (f64.const 0.5)))
  (func (result f32) (f32.div (f32.const 1) (f32.const 7))))
)" };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        auto const config = hostConfig(mode, {});
        auto const expected = compileOf(Folding, config);
        REQUIRE(expected.has_value());
        auto const host = isoline::runtime::testing::HostFloatEnvironment {};
        isoline::runtime::testing::departFromIeeeDefaults();
        auto const departed = compileOf(Folding, config);
        REQUIRE(departed.has_value());
        CHECK(isoline::compiler::testing::digestOf(*departed)
              == isoline::compiler::testing::digestOf(*expected));
        // The caller's environment is its own again, after a compile that succeeded and one that failed: on a
        // body-unit limit no function fits, refused inside the compile on every host alike. (Not a 1-byte
        // arena: MSVC's debug iterators allocate a container proxy even for an empty pmr container, so a
        // noexcept constructor would terminate there instead of the compile refusing.)
        CHECK(std::fegetround() == FE_UPWARD);
        auto refusing = config;
        refusing.limits.maxFunctionBodyUnits = 1;
        auto const failed = compileOf(Folding, refusing);
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().code == CompileErrorCode::FunctionTooLarge);
        CHECK(std::fegetround() == FE_UPWARD);
    }
}

TEST_CASE("Compiler.compilesExceptionHandlingOnEveryTarget")
{
    // Exception handling is Compiled on every target since P5b-b's gate (#254), so a throw compiles for each,
    // from any host and for any host ABI alike: under a configuration whose features include it (the
    // default, compiledFeatures()), and under one whose features leave it out, where the module's own use of
    // it makes its calls and throws sites (P5b Decision D6, translation::exceptionSitesOf()).
    REQUIRE(isoline::compiler::compiledFeatures().has(isoline::Feature::ExceptionHandling));
    for (auto const& row: isoline::compiler::machine::ArchitectureTable)
    {
        INFO(static_cast<int>(row.architecture));
        auto config = configFor(row.architecture, ExecutionMode::Production, {});
        auto const enabled = compileOf(ThrowModule, config);
        REQUIRE(enabled.has_value());
        CHECK_FALSE(enabled->exceptionSites.empty());
        config.features = config.features.without(isoline::Feature::ExceptionHandling);
        auto const byUse = compileOf(ThrowModule, config);
        REQUIRE(byUse.has_value());
        CHECK_FALSE(byUse->exceptionSites.empty());
    }
}

TEST_CASE("Compiler.inconsistentFeaturesRefused")
{
    // D25: a target whose CPU features hold one without what it implies is no CPU's, and a tier masked to it
    // could select a row it cannot run: the compiler refuses it, named, before it compiles anything.
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    auto config = hostConfig(ExecutionMode::Production, {});
    config.target = isoline::compiler::machine::TargetDescription {
        .architecture = isoline::compiler::machine::Architecture::X64,
        .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV,
        .features = CpuFeatures {}.with(CpuFeature::Avx512Vl)
    };
    auto const refused = compileOf("(module (func))", config);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::InconsistentCpuFeatures);
    CHECK(isoline::compiler::compileErrorRow(CompileErrorCode::InconsistentCpuFeatures).text
          == "inconsistent CPU features");
    CHECK(isoline::compiler::checkConsistent(CpuFeatures {}.with(CpuFeature::Avx2)).error().code
          == CompileErrorCode::InconsistentCpuFeatures);
    // With what it implies, the same target compiles; so does every SIMD tier.
    config.target.features = config.target.features.with(CpuFeature::Avx512F);
    CHECK(compileOf("(module (func))", config).has_value());
    for (auto const& tier: isoline::compiler::x86_64::SimdTierTable)
    {
        CAPTURE(tier.name);
        CHECK(isoline::compiler::checkConsistent(tier.features).has_value());
    }
}

TEST_CASE("Compiler.refusesDeferredFeature")
{
    // A feature a target does not lower yet is refused by use on it, whatever the configuration enables,
    // compiled for from any host. The candidates are the rows still Staged on some target, each with a module
    // using it, in Feature order: SIMD, then relaxed SIMD. The first one some target refuses is the subject;
    // since P5b Task 23 every target lowers both, and the test skips until a Staged row is lowered in part.
    struct Candidate
    {
        isoline::Feature feature; ///< The row.
        std::string_view wat;     ///< A module using it, and no later feature.
    };
    constexpr auto Candidates = std::to_array<Candidate>({
        { .feature = isoline::Feature::Simd, .wat = "(module (func (param v128)))" },
        { .feature = isoline::Feature::RelaxedSimd,
          .wat = "(module (func (param v128) (result v128) (i8x16.relaxed_swizzle (local.get 0) (local.get "
                 "0))))" },
    });
    auto const& rows = isoline::compiler::machine::ArchitectureTable;
    for (auto const& candidate: Candidates)
    {
        auto const unlowered = std::ranges::find_if(rows, [&](auto const& row) {
            return isoline::compiler::refusesModules(candidate.feature, row.architecture);
        });
        if (unlowered == rows.end())
            continue;
        auto config = configFor(unlowered->architecture, ExecutionMode::Production, {});
        config.features = isoline::compiler::plannedFeatures();
        auto const compiled = compileOf(candidate.wat, config);
        REQUIRE_FALSE(compiled.has_value());
        CHECK(compiled.error().code == CompileErrorCode::UnsupportedFeature);
        CHECK(compiled.error().feature == candidate.feature);
        return;
    }
    SKIP("every target lowers every candidate");
}

TEST_CASE("Compiler.refusesByUseWhatNoTargetLowersYet")
{
    // Task 5's ruling: a compiler configured with every planned feature still refuses, by use, a module of
    // each feature checkModule() refuses (Deferred and Intermediate rows: SIMD, tail calls, exceptions, ...),
    // naming the feature, never compiling code it cannot produce. Data-driven over CompilerFeatureTable's
    // planned rows: the list shrinks as rows flip, and a row that turns refused without a sample fails here.
    struct Sample
    {
        isoline::Feature feature; ///< The row.
        std::string_view wat;     ///< A module using it.
        isoline::Feature refused; ///< The feature its refusal names: the first it uses, in Feature order.
    };
    using isoline::Feature;
    auto const samples = std::to_array<Sample>({
        { .feature = Feature::Simd,
          .wat = "(module (func (drop (v128.const i64x2 0 0))))",
          .refused = Feature::Simd },
        { .feature = Feature::RelaxedSimd,
          .wat =
              "(module (func (drop (i32x4.relaxed_laneselect (v128.const i64x2 0 0) (v128.const i64x2 0 0) "
              "(v128.const i64x2 0 0)))))",
          .refused = Feature::Simd },
        { .feature = Feature::TailCall,
          .wat = "(module (func $f) (func (return_call $f)))",
          .refused = Feature::TailCall },
        { .feature = Feature::ExceptionHandling,
          .wat = "(module (tag $e) (func (throw $e)))",
          .refused = Feature::ExceptionHandling },
        { .feature = Feature::GarbageCollection,
          .wat = "(module (type (struct (field i32))))",
          .refused = Feature::GarbageCollection },
    });
    // On every target, compiled for from any host: a row staged for one target is refused on the others.
    auto tried = 0;
    for (auto const& target: isoline::compiler::machine::ArchitectureTable)
    {
        auto config = configFor(target.architecture, ExecutionMode::Production, {});
        config.features = isoline::compiler::plannedFeatures();
        for (auto const& row: isoline::compiler::CompilerFeatureTable)
        {
            // Every planned row checkModule() refuses; a feature another plan owns (threads) no Compiler is
            // configured with.
            if (!isoline::compiler::refusesModules(row.feature, target.architecture)
                || !config.features.has(row.feature))
                continue;
            INFO(isoline::featureRow(row.feature).name << " on " << static_cast<int>(target.architecture));
            auto const sample = std::ranges::find(samples, row.feature, &Sample::feature);
            REQUIRE(sample != samples.end());
            auto const compiled = compileOf(sample->wat, config);
            REQUIRE_FALSE(compiled.has_value());
            CHECK(compiled.error().code == CompileErrorCode::UnsupportedFeature);
            // The first feature it uses that this target refuses: relaxed SIMD's own where SIMD compiles
            // (arm64, staged since P5b Task 25).
            auto const refused = isoline::compiler::refusesModules(sample->refused, target.architecture)
                                     ? sample->refused
                                     : row.feature;
            CHECK(compiled.error().feature == refused);
            ++tried;
        }
    }
    if (tried == 0)
        SKIP("every target lowers every planned feature");
}

namespace
{

/// A target answering as the one it is given, but lowering no SIMD: what a target whose vector lowering is
/// still open answers.
class LoweringNoSimdTarget final: public isoline::compiler::machine::testing::ForwardingTarget
{
  public:
    using ForwardingTarget::ForwardingTarget;

    [[nodiscard]] isoline::FeatureSet loweredFeatures() const noexcept override
    {
        return ForwardingTarget::loweredFeatures().without(isoline::Feature::Simd);
    }
};

} // namespace

TEST_CASE("Compiler.refusesByUseWhatItsTargetDoesNotLower")
{
    // The compile asks its own target what it lowers (ITarget::loweredFeatures()) before any function: a
    // module using a feature outside it is refused UnsupportedFeature naming it, one that does not use it
    // compiles. Compile-only: the host's target, answering for any host.
    auto const config = hostConfig(ExecutionMode::Production, {});
    auto const host = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(host.has_value());
    auto const target = LoweringNoSimdTarget { **host };
    auto const compile = [&](std::string_view wat) {
        auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
        auto const cancellation = CompileCancellation {};
        return Compiler { config, target, arena, cancellation }.compile(*moduleOf(wat), {});
    };
    auto const refused = compile("(module (func (param v128)))");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::UnsupportedFeature);
    CHECK(refused.error().feature == isoline::Feature::Simd);
    CHECK(compile("(module (func (param i64)))").has_value());
}

TEST_CASE("Compiler.refusesPastTheRootCellCap")
{
    // An exnref live across a call takes a root cell (P5b Decision D22): refused TooManyRootCells under a cap
    // of none, naming what it asked, and compiled under a cap of one. On every target, from any host.
    constexpr auto Wat = std::string_view {
        R"((module (import "m" "f" (func $f)) (func (param exnref) (result exnref) (call $f) (local.get 0))))"
    };
    for (auto const& row: isoline::compiler::machine::ArchitectureTable)
    {
        INFO(static_cast<int>(row.architecture));
        auto config = configFor(row.architecture, ExecutionMode::Production, {});
        config.limits.maxRootCells = 0;
        auto const refused = compileOf(Wat, config);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == CompileErrorCode::TooManyRootCells);
        CHECK(refused.error().requested == 1);
        CHECK(refused.error().limit == 0);
        config.limits.maxRootCells = 1;
        CHECK(compileOf(Wat, config).has_value());
    }
}

TEST_CASE("Compiler.cancels")
{
    // A cancelled compile fails Cancelled wherever the cancellation lands: before the compile, in
    // translation, in the passes or in register allocation; nothing of it stays charged.
    auto const config = hostConfig(ExecutionMode::Production, {});
    SECTION("before")
    {
        auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
        auto cancellation = CompileCancellation {};
        cancellation.cancel();
        auto const compiled = compileOf(Mixed, config, arena, cancellation);
        REQUIRE_FALSE(compiled.has_value());
        CHECK(compiled.error().code == CompileErrorCode::Cancelled);
        CHECK(arena.charged() == 0);
    }
    SECTION("midway")
    {
        auto const chain = longChain();
        auto uncancelled = CompileCancellation {};
        auto counting = CancellingArena { uncancelled, 0 };
        REQUIRE(compileOf(chain, config, counting, uncancelled).has_value());
        auto const allocations = counting.allocations();
        auto cancelledRuns = 0;
        for (auto const step: std::views::iota(uint64_t { 1 }, uint64_t { 12 }))
        {
            auto cancellation = CompileCancellation {};
            auto arena = CancellingArena { cancellation, allocations * step / 12 };
            auto const compiled = compileOf(chain, config, arena, cancellation);
            INFO("cancelled at allocation " << allocations * step / 12 << " of " << allocations);
            if (!compiled)
            {
                CHECK(compiled.error().code == CompileErrorCode::Cancelled);
                ++cancelledRuns;
            }
            CHECK(arena.charged() == 0);
        }
        // Past the compile's last poll a cancellation has nothing left to stop; before it, every one does.
        CHECK(cancelledRuns >= 9);
    }
}

TEST_CASE("Compiler.pollsCancellationBetweenFunctions")
{
    // A cancellation that lands in function 0 after its last poll is seen before function 1 does anything:
    // Cancelled at function 1, never the body-size refusal function 1 would get. Every allocation of the
    // compile is tried as the point it lands at.
    auto config = hostConfig(ExecutionMode::Production, {});
    config.limits.maxFunctionBodyUnits = 4;
    constexpr auto Functions =
        std::string_view { "(module (func) (func (drop (i32.add (i32.const 1) (i32.const 2)))))" };
    auto uncancelled = CompileCancellation {};
    auto counting = CancellingArena { uncancelled, 0 };
    auto const whole = compileOf(Functions, config, counting, uncancelled);
    REQUIRE_FALSE(whole.has_value());
    REQUIRE(whole.error().code == CompileErrorCode::FunctionTooLarge);
    auto atFunctionOne = 0;
    for (auto const at: std::views::iota(uint64_t { 1 }, counting.allocations() + 1))
    {
        auto cancellation = CompileCancellation {};
        auto arena = CancellingArena { cancellation, at };
        auto const compiled = compileOf(Functions, config, arena, cancellation);
        INFO("cancelled at allocation " << at << " of " << counting.allocations());
        REQUIRE_FALSE(compiled.has_value());
        CHECK(compiled.error().code == CompileErrorCode::Cancelled);
        if (compiled.error().function == 1)
            ++atFunctionOne;
        CHECK(arena.charged() == 0);
    }
    CHECK(atFunctionOne > 0);
}

TEST_CASE("Compiler.refusesPastTheBudgetAtTheFirstOverrun")
{
    // A 1 MiB budget on a body of 50'000 locals, each read: refused BudgetExceeded in that function before
    // its work, the arena never past its budget, and nothing left charged.
    auto const config = hostConfig(ExecutionMode::Production, {});
    auto const budget = uint64_t { 1 } << 20;
    auto arena = CountingArena { budget, *std::pmr::new_delete_resource() };
    auto body = std::string {};
    for (auto const index: std::views::iota(1, 50'000))
        body.append(" (drop (local.get ").append(std::to_string(index)).append("))");
    auto const wat =
        "(module (func $small) (func (param i32) (local" + repeated(" i64", 50'000) + ")" + body + "))";
    auto const reserved = moduleOf(wat);
    auto const reservation = isoline::compiler::compileReservationOf(
        reserved->module(), reserved->module().code[1], config.target.architecture, config.target.features);
    auto const compiled = compileOf(wat, config, arena, CompileCancellation {});
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::BudgetExceeded);
    CHECK(compiled.error().function == 1);
    CHECK(compiled.error().requested == reservation);
    CHECK(compiled.error().limit == budget);
    CHECK(arena.peak() <= budget);
    CHECK(arena.charged() == 0);
}

TEST_CASE("Compiler.refusesLivenessPastTheBudget")
{
    // A budget its function's bound fits in, and its liveness's first charge (LiveInChargeBatch entries,
    // CompileLiveInEntryBytes each) does not: refused BudgetExceeded in that function, for the charge's
    // bytes, and nothing left charged. The budget is found by raising it from the bound a page at a time,
    // since what the module holds besides is no constant of the compiler's.
    auto const config = hostConfig(ExecutionMode::Production, {});
    auto const wat = std::string { "(module (func (param i32) (result i32) (local i32) (local.set 1 (i32.add "
                                   "(local.get 0) (i32.const 1)))"
                                   " (block (loop (br_if 1 (local.get 0)) (br 0))) (local.get 1)))" };
    auto const reserved = moduleOf(wat);
    auto const reservation = isoline::compiler::compileReservationOf(
        reserved->module(), reserved->module().code[0], config.target.architecture, config.target.features);
    auto const charge = isoline::compiler::LiveInChargeBatch * isoline::compiler::CompileLiveInEntryBytes;
    auto refusedInLiveness = false;
    for (auto const pages: std::views::iota(uint64_t { 0 }, (charge / 4'096) + 64))
    {
        auto const budget = reservation + (pages * 4'096);
        auto arena = CountingArena { budget, *std::pmr::new_delete_resource() };
        auto const compiled = compileOf(wat, config, arena, CompileCancellation {});
        REQUIRE_FALSE(compiled.has_value()); // the charge does not fit until past the pages tried
        CHECK(compiled.error().code == CompileErrorCode::BudgetExceeded);
        CHECK(arena.charged() == 0);
        if (compiled.error().requested != charge)
            continue;
        CHECK(compiled.error().function == 0);
        CHECK(compiled.error().limit == budget);
        refusedInLiveness = true;
        break;
    }
    CHECK(refusedInLiveness);
}

namespace
{

/// Records what it is told to seal, and what the compile's arena charged then.
class RecordingSealer final: public isoline::compiler::ICodeSealer
{
  public:
    explicit RecordingSealer(isoline::runtime::ICountingArena const& arena) noexcept: _arena { arena } {}

    void seal(std::span<std::byte const> code, isoline::compiler::CompiledCode const& /*compiled*/) override
    {
        sealed.emplace_back(code.begin(), code.end());
        chargedThen = _arena.charged();
    }

    std::vector<std::vector<std::byte>> sealed; ///< Every code it was told to seal, in order.
    uint64_t chargedThen = 0;                   ///< What the arena charged at the last seal.

  private:
    isoline::runtime::ICountingArena const& _arena;
};

} // namespace

TEST_CASE("Compiler.sealsStraightFromTheCodeBuffer")
{
    // Given a sealer, the compile hands it the code while the code buffer still holds it, within the budget,
    // and keeps no copy of its own (D3): the code is the same bytes a compile without one holds.
    // x86-64's code on every host: the sealer is handed what the x86-64 target encodes.
    auto const config =
        configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Production, {});
    auto const held = compileOf(Mixed, config);
    REQUIRE(held.has_value());
    CHECK(held->codeBytes == held->code.size());
    auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(target.has_value());
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    auto sealer = RecordingSealer { arena };
    auto const sealed =
        Compiler { config, *target, arena, cancellation }.compile(*moduleOf(Mixed), {}, sealer);
    REQUIRE(sealed.has_value());
    REQUIRE(sealer.sealed.size() == 1);
    CHECK(sealer.sealed.front() == held->code);
    CHECK(sealer.chargedThen >= held->code.size());
    CHECK(sealed->code.empty());
    CHECK(sealed->codeBytes == held->codeBytes);
    auto metadata = *held;
    metadata.code.clear();
    CHECK(*sealed == metadata);
    SECTION("a refused compile seals nothing")
    {
        auto tight = config;
        tight.limits.artifactBytesCeiling = 1;
        auto refusing = RecordingSealer { arena };
        auto const refused =
            Compiler { tight, *target, arena, cancellation }.compile(*moduleOf(Mixed), {}, refusing);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refusing.sealed.empty());
    }
}

TEST_CASE("Compiler.mapsTheHostRunningOutOfMemory")
{
    // The host refuses the arena an allocation midway through a function: the compile fails
    // HostMemoryExhausted in that function, unwound, and nothing is left charged.
    class RefusingUpstream final: public std::pmr::memory_resource
    {
      public:
        explicit RefusingUpstream(uint64_t allowed) noexcept: _allowed { allowed } {}

      private:
        void* do_allocate(std::size_t bytes, std::size_t alignment) override
        {
            if (bytes > _allowed)
                throw std::bad_alloc {};
            _allowed -= bytes;
            return std::pmr::new_delete_resource()->allocate(bytes, alignment);
        }
        void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
        {
            _allowed += bytes;
            std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
        }
        [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
        {
            return this == &other;
        }

        uint64_t _allowed;
    };
    auto upstream = RefusingUpstream { uint64_t { 256 } * 1024 };
    auto arena = CountingArena { LargeBudget, upstream };
    auto const compiled =
        compileOf(longChain(), hostConfig(ExecutionMode::Production, {}), arena, CompileCancellation {});
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::HostMemoryExhausted);
    CHECK(compiled.error().function == 0);
    CHECK(compiled.error().requested > 0);
    CHECK(arena.charged() == 0);
}

TEST_CASE("Compiler.checksTheArtifactPerFunction")
{
    // Each function's code is checked against its own cap right after it: a function past it is refused at
    // that function, before the next one is compiled, naming its own bytes and its cap.
    auto const fits = compileOf(Mixed, hostConfig(ExecutionMode::Production, {}));
    REQUIRE(fits.has_value());
    auto const firstBytes = uint64_t { fits->functionOffsets[1] } - fits->functionOffsets[0];
    auto config = hostConfig(ExecutionMode::Production, {});
    config.limits.artifactBytesCeiling = 1;
    config.limits.artifactBytesPerMemoryAccess = 0;
    auto const compiled = compileOf(Mixed, config);
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::ArtifactTooLarge);
    CHECK(compiled.error().function == 0);
    CHECK(compiled.error().requested == firstBytes);
    CHECK(compiled.error().limit == 1);
    SECTION("the cap derives from the function's shape")
    {
        using isoline::compiler::artifactCapOf;
        using isoline::compiler::ArtifactShape;
        using isoline::compiler::machine::Architecture;
        auto const defaults = isoline::compiler::CompileLimits {};
        auto const& x64 = isoline::compiler::ArtifactExpansionTable[0];
        REQUIRE(x64.architecture == Architecture::X64);
        // The floor for a small function, the trampoline's empty shape among them.
        CHECK(artifactCapOf(defaults, Architecture::X64, ArtifactShape {}) == uint64_t { 64 } * 1024);
        CHECK(artifactCapOf(defaults, Architecture::X64, ArtifactShape { .bodyUnits = 10, .locals = 10 })
              == uint64_t { 64 } * 1024);
        // Past it, each body unit and each parameter, result or declared local adds its architecture's bytes.
        CHECK(artifactCapOf(defaults, Architecture::X64, ArtifactShape { .bodyUnits = 100'000, .locals = 0 })
              == uint64_t { x64.bytesPerUnit } * 100'000);
        CHECK(
            artifactCapOf(defaults, Architecture::X64, ArtifactShape { .bodyUnits = 2'000, .locals = 3'000 })
            == (uint64_t { x64.bytesPerUnit } * 2'000) + (uint64_t { x64.bytesPerLocal } * 3'000));
        auto const& arm64 = isoline::compiler::ArtifactExpansionTable[1];
        CHECK(artifactCapOf(defaults, Architecture::Arm64, ArtifactShape { .bodyUnits = 10'000, .locals = 0 })
              == uint64_t { arm64.bytesPerUnit } * 10'000);
        // Under the hard ceiling, whatever the shape derives.
        CHECK(artifactCapOf(
                  defaults,
                  Architecture::X64,
                  ArtifactShape { .bodyUnits = uint64_t { 1 } << 32U, .locals = uint64_t { 1 } << 32U })
              == defaults.artifactBytesCeiling);
        auto tight = defaults;
        tight.artifactBytesCeiling = 100;
        CHECK(artifactCapOf(tight, Architecture::X64, ArtifactShape {}) == 100);
        // Each memory access adds its fault site's record past the floor and the ceiling.
        CHECK(artifactCapOf(defaults, Architecture::X64, ArtifactShape { .memoryAccesses = 4'000 })
              == (uint64_t { 64 } * 1024) + 80'000);
        CHECK(artifactCapOf(defaults,
                            Architecture::X64,
                            ArtifactShape { .bodyUnits = 100'000, .locals = 0, .memoryAccesses = 30'000 })
              == (uint64_t { x64.bytesPerUnit } * 100'000) + 600'000);
        CHECK(artifactCapOf(tight, Architecture::X64, ArtifactShape { .memoryAccesses = 1 }) == 120);
    }
    SECTION("the shape counts the body's units, the parameters, the results and the declared locals")
    {
        auto const module = moduleOf(R"((module
          (func (param i32 i64) (result i32 i32 i32) (local f32 f64 i32 i32)
            (block (br_table 0 0 0 (i32.const 0))) (i32.const 1) (i32.const 2) (i32.const 3))))");
        auto const shape = isoline::compiler::artifactShapeOf(module->module(), 0);
        CHECK(shape.bodyUnits == isoline::binary::bodyUnits(module->module().code[0]));
        CHECK(shape.locals == 2 + 3 + 4);
    }
    SECTION("the trampoline counts too, against the empty shape's cap")
    {
        auto tight = hostConfig(ExecutionMode::Production, {});
        tight.limits.artifactBytesFloor = fits->adapterOffsets[0] - fits->trampolineOffset - 1;
        tight.limits.artifactBytesPerMemoryAccess = 0;
        auto const refused = compileOf(Mixed, tight);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == CompileErrorCode::ArtifactTooLarge);
        CHECK_FALSE(refused.error().function.has_value());
        CHECK(refused.error().limit == tight.limits.artifactBytesFloor);
    }
    SECTION("an entry adapter counts toward its function's cap")
    {
        // Every function's code within a ceiling of the largest one's: the largest one's adapter goes past.
        auto ends = std::vector<uint64_t>(fits->functionOffsets.begin() + 1, fits->functionOffsets.end());
        ends.push_back(fits->trampolineOffset);
        auto largest = uint64_t { 0 };
        auto largestIndex = uint32_t { 0 };
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(ends.size())))
            if (auto const bytes = ends[index] - fits->functionOffsets[index]; bytes > largest)
            {
                largest = bytes;
                largestIndex = index;
            }
        REQUIRE(fits->adapterOffsets[0] - fits->trampolineOffset <= largest);
        // Its cap also allows its stack maps' records (P5b Decision D22): one entry per site whose return
        // address lies in it, and their slots. A call may unwind since exception handling is compiled, so the
        // largest function's calls are such sites.
        auto allowance = uint64_t { 0 };
        for (auto const& entry: fits->stackMaps)
            if (entry.codeOffset > fits->functionOffsets[largestIndex]
                && entry.codeOffset <= ends[largestIndex])
                allowance += isoline::compiler::StackMapEntryBytes
                             + (uint64_t { isoline::compiler::StackMapSlotBytes } * entry.slotCount);
        auto tight = hostConfig(ExecutionMode::Production, {});
        tight.limits.artifactBytesCeiling = largest;
        tight.limits.artifactBytesPerMemoryAccess = 0;
        auto const refused = compileOf(Mixed, tight);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == CompileErrorCode::ArtifactTooLarge);
        CHECK(refused.error().function == largestIndex);
        CHECK(refused.error().limit == largest + allowance);
        CHECK(refused.error().requested > refused.error().limit);
    }
}

TEST_CASE("Compiler.checksTypedEntriesAndHostAdaptersAgainstTheEmptyShapesCap")
{
    // A typed entry and a typed leaf host adapter belong to no function: each is held to the empty shape's
    // cap, as the trampoline is, and one past it is refused at no function. Sixty arguments make the typed
    // entry of the wide function, and the host adapter of the wide import, larger than the trampoline and
    // than the typed entry of a function of no parameters.
    auto params = std::string {};
    auto arguments = std::string {};
    for (auto const index: std::views::iota(0, 60))
    {
        params += index % 2 == 0 ? " i64" : " f64";
        arguments += index % 2 == 0 ? " (i64.const 1)" : " (f64.const 1)";
    }
    auto const capOf = [](uint64_t floor) {
        auto config = hostConfig(ExecutionMode::Production, {});
        config.limits.artifactBytesFloor = floor;
        config.limits.artifactBytesPerMemoryAccess = 0;
        return config;
    };
    auto const refusedAt = [](std::expected<CompiledCode, CompileError> const& compiled, uint64_t floor) {
        REQUIRE_FALSE(compiled.has_value());
        CHECK(compiled.error().code == CompileErrorCode::ArtifactTooLarge);
        CHECK_FALSE(compiled.error().function.has_value());
        CHECK(compiled.error().limit == floor);
        CHECK(compiled.error().requested > floor);
    };
    SECTION("a typed entry")
    {
        auto const wat = std::format("(module (func (export \"wide\") (param{0})))", params);
        auto const fits = compileOf(wat, hostConfig(ExecutionMode::Production, {}));
        REQUIRE(fits.has_value());
        REQUIRE(fits->typedEntryOffsets.size() == 1);
        REQUIRE(fits->typedEntryOffsets[0] != 0);
        auto const trampolineBytes = uint64_t { fits->adapterOffsets[0] } - fits->trampolineOffset;
        REQUIRE(fits->code.size() - fits->typedEntryOffsets[0] > trampolineBytes);
        refusedAt(compileOf(wat, capOf(trampolineBytes)), trampolineBytes);
    }
    SECTION("a host adapter")
    {
        auto const wat = std::format(R"((module
          (import "env" "wide" (func $wide (param{0})))
          (func (export "narrow") (call $wide{1})))
        )",
                                     params,
                                     arguments);
        auto const fits = compileOf(wat, hostConfig(ExecutionMode::Production, {}));
        REQUIRE(fits.has_value());
        REQUIRE(fits->hostAdapterOffsets.size() == 1);
        auto const trampolineBytes = uint64_t { fits->adapterOffsets[0] } - fits->trampolineOffset;
        auto const typedEntryBytes =
            uint64_t { fits->hostAdapterOffsets[0] } - fits->typedEntryOffsets.back();
        auto const floor = std::max(trampolineBytes, typedEntryBytes);
        REQUIRE(fits->code.size() - fits->hostAdapterOffsets[0] > floor);
        refusedAt(compileOf(wat, capOf(floor)), floor);
    }
}

TEST_CASE("Compiler.compilesAThousandParametersUnderTheDefaultCaps")
{
    // The decode limit's thousand i64 parameters, each passed on to a host import of the same type: the entry
    // adapter and the call move every one, and the function's derived cap holds them (E5).
    auto params = std::string {};
    auto arguments = std::string {};
    for (auto const index: std::views::iota(0, 1'000))
    {
        params += " i64";
        arguments += std::format(" (local.get {})", index);
    }
    auto const wat = std::format(R"((module
      (import "env" "reenter" (func $reenter (param{0})))
      (func (export "nest") (param{0}) (call $reenter{1})))
    )",
                                 params,
                                 arguments);
    auto const compiled = compileOf(wat, hostConfig(ExecutionMode::Production, {}));
    INFO((compiled ? std::string { "compiled" } : isoline::compiler::describe(compiled.error())));
    CHECK(compiled.has_value());
}

TEST_CASE("Compiler.refusesAFunctionTooLarge")
{
    auto config = hostConfig(ExecutionMode::Production, {});
    config.limits.maxFunctionBodyUnits = 4;
    auto const compiled =
        compileOf("(module (func) (func (drop (i32.add (i32.const 1) (i32.const 2)))))", config);
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::FunctionTooLarge);
    CHECK(compiled.error().function == 1);
    CHECK(compiled.error().limit == 4);
    CHECK(compiled.error().requested == 5);
    // Before its bound is reserved: a body over the cap is refused for its size, never for a budget its
    // reservation would exceed.
    auto const tightWat = std::string_view { "(module (func (drop (i32.add (i32.const 1) (i32.const 2)))))" };
    auto const tightModule = moduleOf(tightWat);
    auto arena = CountingArena { isoline::compiler::compileReservationOf(tightModule->module(),
                                                                         tightModule->module().code.front(),
                                                                         config.target.architecture,
                                                                         config.target.features)
                                     - 1,
                                 *std::pmr::new_delete_resource() };
    auto const tight = compileOf(tightWat, config, arena, CompileCancellation {});
    REQUIRE_FALSE(tight.has_value());
    CHECK(tight.error().code == CompileErrorCode::FunctionTooLarge);
}

TEST_CASE("Compiler.reservationSumsItsUnitsWeights")
{
    // A function's reservation is the weight of each of its units, by class (CompileWeights), plus the
    // overhead: here a call, a call_indirect, a memory.fill, a load, a division, a br_table of 3 labels, 5
    // declared locals in two runs and a parameter, beside its plain instructions. Each architecture's
    // reservation sums its own column.
    using isoline::compiler::CompileWeightClass;
    using isoline::compiler::CompileWeights;
    using isoline::compiler::machine::Architecture;
    auto const config = hostConfig(ExecutionMode::Production, {});
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    CHECK(Compiler { config, **target, arena, cancellation }.config() == config);
    auto const module = moduleOf(R"((module
        (type $t (func))
        (memory 1)
        (table 1 funcref)
        (func $f (param i32) (local i32 i32) (local i64 i64 i64)
            (loop (loop))
            (drop (i32.div_u (i32.load (i32.const 0)) (i32.const 3)))
            (call $f (i32.const 0))
            (call_indirect (type $t) (i32.const 0))
            (memory.fill (i32.const 0) (i32.const 0) (i32.const 0))
            (block (block (br_table 0 1 0 (local.get 0)))))))");
    auto const& function = module->module().code.front();
    auto const plain = function.body.size() - 5;
    auto const empty = moduleOf("(module (func))");
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
    {
        auto const column = static_cast<std::size_t>(architecture);
        auto const weight = [column](CompileWeightClass weightClass) {
            return CompileWeights[static_cast<std::size_t>(weightClass)].bytesPerUnit[column];
        };
        auto const overhead = isoline::compiler::CompileFunctionOverheadBytes[column];
        CHECK(isoline::compiler::compileReservationOf(module->module(), function, architecture, {})
              == overhead + weight(CompileWeightClass::Parameter) + weight(CompileWeightClass::MemoryAccess)
                     + weight(CompileWeightClass::CheckedArithmetic) + weight(CompileWeightClass::Call)
                     + weight(CompileWeightClass::CallIndirect) + weight(CompileWeightClass::StubCall)
                     + (3 * weight(CompileWeightClass::SwitchLabel)) + (5 * weight(CompileWeightClass::Local))
                     + weight(CompileWeightClass::CallArgument) // call $f's one argument
                     + (plain * weight(CompileWeightClass::Plain)));
        // An empty body (its end alone) reserves the overhead and one plain unit.
        CHECK(isoline::compiler::compileReservationOf(
                  empty->module(), empty->module().code.front(), architecture, {})
              == overhead + weight(CompileWeightClass::Plain));
    }
}

TEST_CASE("Compiler.reservationTakesTheTargetsFeatureWeights")
{
    // A class whose units cost less with a CPU feature reserves that feature's weight on a target that has it
    // (CompileWeightsWithFeature), its column's elsewhere: an i8x16.shuffle on x86-64 reserves the SSE2
    // fallback's weight without SSSE3 and pshufb's with it, any tier above included; arm64's column has no
    // such row, so its features change nothing.
    using isoline::compiler::CompileWeightClass;
    using isoline::compiler::compileWeightOf;
    using isoline::compiler::machine::Architecture;
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    auto const module = moduleOf(R"((module
        (func (param v128 v128) (result v128)
            (i8x16.shuffle 17 0 3 30 21 6 9 12 27 2 15 24 29 8 1 18 (local.get 0) (local.get 1)))))");
    auto const& function = module->module().code.front();
    auto const ssse3 = CpuFeatures {}.with(CpuFeature::Ssse3);
    auto const avx2 = ssse3.with(CpuFeature::Sse41)
                          .with(CpuFeature::Sse42)
                          .with(CpuFeature::Avx)
                          .with(CpuFeature::Avx2)
                          .with(CpuFeature::Fma);
    auto const& weights =
        isoline::compiler::CompileWeights[static_cast<std::size_t>(CompileWeightClass::VectorShuffle)];
    auto const& withSsse3 = isoline::compiler::CompileWeightsWithFeature.front();
    REQUIRE(withSsse3.weightClass == CompileWeightClass::VectorShuffle);
    REQUIRE(withSsse3.features == ssse3);
    auto const x64 = static_cast<std::size_t>(Architecture::X64);
    auto const arm64 = static_cast<std::size_t>(Architecture::Arm64);
    CHECK(withSsse3.bytesPerUnit < weights.bytesPerUnit[x64]);
    CHECK(compileWeightOf(CompileWeightClass::VectorShuffle, Architecture::X64, {})
          == weights.bytesPerUnit[x64]);
    CHECK(compileWeightOf(CompileWeightClass::VectorShuffle, Architecture::X64, ssse3)
          == withSsse3.bytesPerUnit);
    CHECK(compileWeightOf(CompileWeightClass::VectorShuffle, Architecture::X64, avx2)
          == withSsse3.bytesPerUnit);
    CHECK(compileWeightOf(CompileWeightClass::VectorShuffle, Architecture::Arm64, {})
          == weights.bytesPerUnit[arm64]);
    // A class with no such row keeps its column's weight whatever the features.
    CHECK(compileWeightOf(CompileWeightClass::Plain, Architecture::X64, avx2)
          == isoline::compiler::CompileWeights[static_cast<std::size_t>(CompileWeightClass::Plain)]
                 .bytesPerUnit[x64]);
    // The function's reservation differs by the shuffle's weights alone.
    auto const reservation = [&](Architecture architecture, CpuFeatures features) {
        return isoline::compiler::compileReservationOf(module->module(), function, architecture, features);
    };
    CHECK(reservation(Architecture::X64, {}) - reservation(Architecture::X64, ssse3)
          == weights.bytesPerUnit[x64] - withSsse3.bytesPerUnit);
    CHECK(reservation(Architecture::X64, avx2) == reservation(Architecture::X64, ssse3));
}

TEST_CASE("Compiler.featureWeightsAreSimdTiers")
{
    // Each row of CompileWeightsWithFeature is an x86-64 SIMD tier's (x86_64::SimdTierTable): its features
    // the tier's, its name the tier's, as Hostile.everyVectorOpcodeStaysWithinItsWeight measures each tier;
    // and it weighs less than its class's column, which it would otherwise never replace (compileWeightOf()).
    // A class reserves the least of the rows a target has: a tier reserves no more than any tier below it.
    using isoline::compiler::compileWeightOf;
    using isoline::compiler::CompileWeights;
    using isoline::compiler::CompileWeightWithFeature;
    using isoline::compiler::machine::Architecture;
    using isoline::compiler::x86_64::SimdTierRow;
    using isoline::compiler::x86_64::SimdTierTable;
    for (auto const& row: isoline::compiler::CompileWeightsWithFeature)
    {
        INFO(CompileWeights[static_cast<std::size_t>(row.weightClass)].name << " with " << row.featuresName);
        CHECK(row.architecture == Architecture::X64);
        CHECK(std::ranges::any_of(SimdTierTable, [&](SimdTierRow const& tier) {
            return tier.name == row.featuresName && tier.features == row.features;
        }));
        CHECK(row.bytesPerUnit < CompileWeights[static_cast<std::size_t>(row.weightClass)]
                                     .bytesPerUnit[static_cast<std::size_t>(row.architecture)]);
        CHECK(compileWeightOf(row.weightClass, row.architecture, row.features) == row.bytesPerUnit);
        for (auto const& tier: SimdTierTable)
            if (tier.features.containsAll(row.features))
                CHECK(compileWeightOf(row.weightClass, row.architecture, tier.features) <= row.bytesPerUnit);
    }
}

TEST_CASE("Compiler.compilesABrTableOfOnlyItsDefault")
{
    // A br_table with no targets but its default is an unconditional branch through a switch of one entry
    // (found by the derived spec script of br_table.wast on compiled code): it compiles in both modes.
    constexpr auto OnlyDefault = std::string_view { R"((module
  (func (param i32) (result i32)
    (block (br_table 0 (local.get 0)) (return (i32.const 21)))
    (i32.const 22)))
)" };
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        auto const compiled = compileOf(OnlyDefault, hostConfig(mode, {}));
        INFO((compiled ? std::string {} : isoline::compiler::describe(compiled.error())));
        CHECK(compiled.has_value());
    }
}

TEST_CASE("Compiler.switchEntriesShareTheirTargetsEdge")
{
    // A br_table names a target once per entry; the entries to one block with the same arguments are one
    // edge, with one split block where it is critical: 2'000 entries to a loop and a block that each take an
    // argument cost their jump table entries and a few jumps, not a split block each (Hostile's 70 tables of
    // 65'520 such entries made 41 MB of code). A table whose every entry names one target, the block's exit,
    // whose moves go into the target, compiles too.
    auto labels = std::string {};
    for (auto const label: std::views::iota(0, 2'000))
        labels.append(label % 2 == 0 ? " 0" : " 1");
    auto const wat =
        "(module (type $t (func (param i32) (result i32)))"
        " (func (param i32) (result i32) (local i64)"
        "  (local.set 1 (i64.extend_i32_u (local.get 0)))"
        "  local.get 0 block (type $t) loop (type $t) local.get 0 br_table"
        + labels
        + " 0 end end drop"
          "  local.get 0 block (type $t) loop (type $t) local.get 0 br_table 1 1 1 1 end end drop"
          "  (i32.wrap_i64 (local.get 1))))";
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
    {
        auto const compiled = compileOf(wat, hostConfig(mode, {}));
        INFO((compiled ? std::string {} : isoline::compiler::describe(compiled.error())));
        REQUIRE(compiled.has_value());
        CHECK(compiled->code.size() < (2'000 * 4) + 4'000);
    }
}

TEST_CASE("Compiler.namesTheFunctionAllocationRefused")
{
    // Register allocation knows no code index; its refusals (here its live-set cap) name the function the
    // compiler was compiling, as every other stage's do.
    auto config = hostConfig(ExecutionMode::Production, {});
    config.limits.maxLiveInEntries = 1;
    auto const compiled = compileOf(R"((module
  (func)
  (func (param i32) (result i32) (local i32)
    (loop $l (local.set 1 (i32.add (local.get 1) (local.get 0)))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (local.get 1)))
)",
                                    config);
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::LiveSetTooLarge);
    CHECK(compiled.error().function == 1);
}

TEST_CASE("Compiler.selectionStopsInTheReleaseOfTheIr")
{
    // Cancelled once its selection is done, a function's selection ends Cancelled where the release of its IR
    // asks, a poll interval of instructions in, and ends selected where the IR is too small for the release
    // to ask: nothing but the release asks after selection.
    struct Row
    {
        uint32_t additions = 0;                   ///< The function's additions.
        std::optional<CompileErrorCode> expected; ///< How the selection ends; selected for none.
    };
    for (auto const& row: { Row { .additions = 24'000, .expected = CompileErrorCode::Cancelled },
                            Row { .additions = 1, .expected = std::nullopt } })
    {
        INFO(row.additions << " additions");
        auto wat = std::string { "(module (func (param i32) (result i32)" };
        for ([[maybe_unused]] auto const addition: std::views::iota(uint32_t { 0 }, row.additions))
            wat += " (local.set 0 (i32.add (local.get 0) (local.get 0)))";
        wat += " (local.get 0)))"; // the sum returned, so that no pass removes the additions
        auto const module = moduleOf(wat);
        auto const config =
            configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Production, {});
        auto const x64 = isoline::compiler::x86_64::X64Target::create(config.target);
        REQUIRE(x64.has_value());
        auto cancellation = CompileCancellation {};
        auto const target = CancellingAfterSelection { *x64, cancellation };
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const index = isoline::compiler::translation::ModuleIndex { module->module(), memory };
        auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*module, memory);
        auto const pageSizes = isoline::compiler::optimization::memoryPageSizeLog2sOf(*module, memory);
        auto const input =
            isoline::compiler::FunctionInput { .module = *module,
                                               .index = index,
                                               .config = config,
                                               .target = target,
                                               .cancellation = cancellation,
                                               .memoryMinimumBytes = minimums,
                                               .memoryPageSizeLog2s = pageSizes,
                                               .verification =
                                                   isoline::compiler::optimization::Verification::AtEnd,
                                               .importedFunctions = 0,
                                               .codeIndex = 0 };
        auto const selected = isoline::compiler::selectFunction(input, memory);
        CHECK(selected.has_value() == !row.expected.has_value());
        if (row.expected)
        {
            REQUIRE_FALSE(selected.has_value());
            CHECK(selected.error().code == *row.expected);
        }
    }
}

TEST_CASE("Compiler.selectionLowersTailCallsOnEveryTarget")
{
    // Task 5's ruling kept a tail-call terminator that reached selection on a target that did not lower it
    // from being miscompiled (its Unlowered rows refused it UnsupportedFeature). Since P5b Tasks 6 (x86-64)
    // and 7 (arm64) both lower every one: each is selected, and the whole module compiles for both, straight
    // from translation as the engine's compile runs it. One function per terminator: return_call (of the
    // module's own function and of an import), return_call_indirect, return_call_ref.
    auto const module = moduleOf(R"((module
  (import "m" "f" (func $f (param i32) (result i32)))
  (type $unary (func (param i32) (result i32)))
  (table 1 funcref)
  (func $own (param i32) (result i32) (return_call $own (local.get 0)))
  (func (param i32) (result i32) (return_call $f (local.get 0)))
  (func (param i32) (result i32) (return_call_indirect (type $unary) (local.get 0) (i32.const 0)))
  (func (param $g (ref null $unary)) (param i32) (result i32) (return_call_ref $unary (local.get 1) (local.get $g))))
)");
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        auto config = configFor(architecture, ExecutionMode::Production, {});
        config.features = isoline::compiler::plannedFeatures();
        auto const target = isoline::compiler::machine::createTarget(config.target);
        REQUIRE(target.has_value());
        auto const cancellation = CompileCancellation {};
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto const index = isoline::compiler::translation::ModuleIndex { module->module(), memory };
        auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*module, memory);
        auto const pageSizes = isoline::compiler::optimization::memoryPageSizeLog2sOf(*module, memory);
        for (auto const codeIndex: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
        {
            INFO(static_cast<int>(architecture) << ", function " << codeIndex);
            auto const input = isoline::compiler::FunctionInput {
                .module = *module,
                .index = index,
                .config = config,
                .target = **target,
                .cancellation = cancellation,
                .memoryMinimumBytes = minimums,
                .memoryPageSizeLog2s = pageSizes,
                .verification = isoline::compiler::optimization::Verification::AtEnd,
                .importedFunctions = 1,
                .codeIndex = codeIndex,
                .contextReload = isoline::compiler::translation::contextReloadOf(*module),
            };
            CHECK(isoline::compiler::selectFunction(input, memory).has_value());
        }
        auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
        CHECK(Compiler { config, **target, arena, cancellation }.compile(*module, {}).has_value());
    }
}

TEST_CASE("Compiler.selectionRefusesVectorsOnEveryTarget")
{
    // P5b Task 18: a function of any V128 value that reaches selection (straight from translation, past
    // checkModule(), the way a future bug would) is refused UnsupportedFeature naming SIMD on both targets,
    // whether a vector instruction makes the value or it only passes through a select and a call, never
    // lowered as words, until the targets' SIMD tasks lower them (checkValuesLowered(), the Unlowered rows).
    // In both modes: Production's relaxed operation is its production one.
    auto const module = moduleOf(R"((module
  (func $add (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))
  (func (param v128 v128 i32) (result v128) (call $add (select (local.get 0) (local.get 1) (local.get 2)) (local.get 0)))
  (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2))))
)");
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        {
            auto config = configFor(architecture, mode, {});
            config.features = isoline::compiler::plannedFeatures();
            auto const target = isoline::compiler::machine::createTarget(config.target);
            REQUIRE(target.has_value());
            auto const cancellation = CompileCancellation {};
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto const index = isoline::compiler::translation::ModuleIndex { module->module(), memory };
            auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*module, memory);
            auto const pageSizes = isoline::compiler::optimization::memoryPageSizeLog2sOf(*module, memory);
            for (auto const codeIndex: std::views::iota(uint32_t { 0 }, uint32_t { 3 }))
            {
                INFO(static_cast<int>(architecture)
                     << ", mode " << static_cast<int>(mode) << ", function " << codeIndex);
                auto const input = isoline::compiler::FunctionInput {
                    .module = *module,
                    .index = index,
                    .config = config,
                    .target = **target,
                    .cancellation = cancellation,
                    .memoryMinimumBytes = minimums,
                    .memoryPageSizeLog2s = pageSizes,
                    .verification = isoline::compiler::optimization::Verification::AtEnd,
                    .importedFunctions = 0,
                    .codeIndex = codeIndex,
                    .contextReload = isoline::compiler::translation::contextReloadOf(*module),
                };
                // A target that lowers SIMD (arm64, staged since P5b Task 25) selects the first two; the
                // third, relaxed, it refuses naming relaxed SIMD until it lowers that too.
                auto const refused = [&]() -> std::optional<isoline::Feature> {
                    if (isoline::compiler::refusesModules(isoline::Feature::Simd, architecture))
                        return isoline::Feature::Simd;
                    if (codeIndex == 2
                        && isoline::compiler::refusesModules(isoline::Feature::RelaxedSimd, architecture))
                        return isoline::Feature::RelaxedSimd;
                    return std::nullopt;
                }();
                auto const selected = isoline::compiler::selectFunction(input, memory);
                if (!refused)
                {
                    CHECK(selected.has_value());
                    continue;
                }
                REQUIRE_FALSE(selected.has_value());
                CHECK(selected.error().code == CompileErrorCode::UnsupportedFeature);
                CHECK(selected.error().feature == *refused);
                CHECK(selected.error().function == codeIndex);
            }
        }
    // The whole compile refuses the module before any of it is translated, on this host's target.
    auto config = hostConfig(ExecutionMode::Production, {});
    config.features = isoline::compiler::plannedFeatures();
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto const compiled = Compiler { config, **target, arena, cancellation }.compile(*module, {});
    // A target that lowers both (arm64, since P5b Task 26) compiles it.
    if (!isoline::compiler::refusesModules(isoline::Feature::Simd, config.target.architecture)
        && !isoline::compiler::refusesModules(isoline::Feature::RelaxedSimd, config.target.architecture))
    {
        CHECK(compiled.has_value());
        return;
    }
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().feature
          == (isoline::compiler::refusesModules(isoline::Feature::Simd, config.target.architecture)
                  ? isoline::Feature::Simd
                  : isoline::Feature::RelaxedSimd));
}

TEST_CASE("Compiler.guardPagesWithheldByTheRowAreRefused")
{
    // A GuardPages compile asks the target rows it is given (FunctionInput::targetRows) whether its backend
    // generates guard-page code: under a row withholding it the function is refused UnsupportedTarget before
    // anything is translated, never miscompiled; under the compiled backends' own table it is selected.
    auto const module =
        moduleOf("(module (memory 1) (func (param i32) (result i32) (i32.load (local.get 0))))");
    auto const host = configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Production, {});
    auto const config =
        CompileConfig { host.target,
                        host.mode,
                        host.spectre,
                        host.limits,
                        isoline::compiler::BoundsMode::GuardPages,
                        isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                         .guardBytes = uint64_t { 32 } << 20 } };
    auto const target = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(target.has_value());
    // The compiled backends' rows, x86-64's withholding guard pages.
    auto withheld = std::vector<isoline::compiler::machine::TargetRow>(
        isoline::compiler::machine::targetRows().begin(), isoline::compiler::machine::targetRows().end());
    for (auto& row: withheld)
        if (row.architecture == isoline::compiler::machine::Architecture::X64)
            row.guardPages = isoline::compiler::machine::GuardPageOffer::Withheld;
    REQUIRE_FALSE(isoline::compiler::machine::offersGuardPages(withheld, config.target.architecture));
    auto const cancellation = CompileCancellation {};
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const index = isoline::compiler::translation::ModuleIndex { module->module(), memory };
    auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*module, memory);
    auto const pageSizes = isoline::compiler::optimization::memoryPageSizeLog2sOf(*module, memory);
    auto const inputUnder = [&](std::span<isoline::compiler::machine::TargetRow const> rows) {
        return isoline::compiler::FunctionInput { .module = *module,
                                                  .index = index,
                                                  .config = config,
                                                  .target = *target,
                                                  .cancellation = cancellation,
                                                  .memoryMinimumBytes = minimums,
                                                  .memoryPageSizeLog2s = pageSizes,
                                                  .verification =
                                                      isoline::compiler::optimization::Verification::AtEnd,
                                                  .importedFunctions = 0,
                                                  .codeIndex = 0,
                                                  .targetRows = rows };
    };
    auto const refused = isoline::compiler::selectFunction(inputUnder(withheld), memory);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::UnsupportedTarget);
    CHECK(isoline::compiler::selectFunction(inputUnder(isoline::compiler::machine::targetRows()), memory)
              .has_value());
}

TEST_CASE("CompileCancellation.growAheadStopsInWhicheverPoolAsks")
{
    // Five full pools, each grown in turn, asking once for its copy and once for its free: a Stop at either
    // of a pool's questions ends the growth Cancelled there, the pools before it grown, it and those after it
    // as they were; no Stop grows them all.
    constexpr auto Pools = std::size_t { 5 };
    constexpr auto Elements = std::size_t { 16 };
    for (auto const continues: std::views::iota(uint64_t { 0 }, uint64_t { (2 * Pools) + 1 }))
    {
        INFO(continues << " questions answered Continue");
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto pools = std::array<std::pmr::vector<uint32_t>, Pools> {};
        for (auto& pool: pools)
        {
            pool = std::pmr::vector<uint32_t> { &memory };
            pool.reserve(Elements);
            pool.assign(pool.capacity(), 7);
        }
        auto capacities = std::array<std::size_t, Pools> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, Pools))
            capacities[index] = pools[index].capacity();
        auto const interruption =
            isoline::compiler::intermediate::testing::StoppingInterruption { continues, 1 };
        auto poll = isoline::compiler::CancellationPoll { interruption };
        auto const grown = std::apply([&](auto&... each) { return poll.growAhead(each...); }, pools);
        // The pool the Stop lands in; Pools when none does.
        auto const stopped = std::min(static_cast<std::size_t>(continues / 2), Pools);
        CHECK(grown.has_value() == (stopped == Pools));
        if (!grown)
            CHECK(grown.error().code == CompileErrorCode::Cancelled);
        for (auto const index: std::views::iota(std::size_t { 0 }, Pools))
        {
            INFO("pool " << index);
            CHECK((pools[index].capacity() > capacities[index])
                  == (index < stopped || (index == stopped && continues % 2 == 1)));
            CHECK(pools[index].size() == capacities[index]);
        }
    }
}

namespace
{

/// x86-64's target whose trampoline leaves the trap exit unbound: the one bound every target must give.
class TrapExitUnboundTarget final: public isoline::compiler::machine::testing::ForwardingTarget
{
  public:
    using ForwardingTarget::ForwardingTarget;

    void emitEntryTrampoline(isoline::compiler::machine::CodeBuffer& /*buffer*/,
                             isoline::compiler::machine::CodeLabel /*trapExit*/) const override
    {
    }
};

} // namespace

TEST_CASE("Contract.Compiler.trampolineBindsTheTrapExit", "[.contract]")
{
    // A target whose trampoline binds no trap exit: a fault at a site would resume at offset 0 of the code.
    // The module has no function, so nothing jumps to the label and the code resolves. Compile-only: x86-64's
    // target on any host.
    auto const config =
        configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Deterministic, {});
    auto const x64 = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(x64.has_value());
    auto const target = TrapExitUnboundTarget { *x64 };
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = Compiler { config, target, arena, cancellation }.compile(*moduleOf("(module)"), {});
    FAIL("SURVIVED");
}

namespace
{

/// x86-64's target whose entry adapter of a three-parameter type is refused FrameTooLarge, as arm64's is past
/// the largest frame: what the compile reports of it.
class AdapterRefusingTarget final: public isoline::compiler::machine::testing::ForwardingTarget
{
  public:
    using ForwardingTarget::ForwardingTarget;

    [[nodiscard]] std::expected<void, CompileError> emitEntryAdapter(
        isoline::binary::FuncType const& type, isoline::compiler::machine::CodeBuffer& buffer) const override
    {
        if (type.params.size() == 3)
            return std::unexpected { CompileError {
                .code = CompileErrorCode::FrameTooLarge, .requested = 4'112, .limit = 4'096 } };
        return ForwardingTarget::emitEntryAdapter(type, buffer);
    }
};

} // namespace

TEST_CASE("Compiler.refusesAnEntryAdapterTheTargetRefuses")
{
    // The refusal names the function whose adapter it is, by its index in the code section, and keeps what
    // the target reported. Compile-only: x86-64's target on any host.
    auto const config =
        configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Deterministic, {});
    auto const x64 = isoline::compiler::x86_64::X64Target::create(config.target);
    REQUIRE(x64.has_value());
    auto const target = AdapterRefusingTarget { *x64 };
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    auto const compiled = Compiler { config, target, arena, cancellation }.compile(
        *moduleOf("(module (func) (func (param i32 i64 f64)))"), {});
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().code == CompileErrorCode::FrameTooLarge);
    CHECK(compiled.error().function == std::optional<uint32_t> { 1 });
    CHECK(compiled.error().requested == 4'112);
    CHECK(compiled.error().limit == 4'096);
}

TEST_CASE("Compiler.checkArtifactCapsHoldsTheTrampolineToTheEmptyShape")
{
    // A module with no function, whose code is one trampoline far past what an empty shape may take: the cap
    // names no function and the empty shape's bound. Compile-only, under each ABI on any host: a System V
    // trampoline ends at the code's end, a Windows one where its unwind table starts, and the table after it
    // is data no function owns (the module's bound alone holds it), never the trampoline's.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(abi);
        auto config = configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Production, {});
        config.target.abi = abi;
        auto const x64 = isoline::compiler::x86_64::X64Target::create(config.target);
        REQUIRE(x64.has_value());
        auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
        auto const cancellation = CompileCancellation {};
        auto const empty = moduleOf("(module)");
        auto compiled = Compiler { config, *x64, arena, cancellation }.compile(*empty, {});
        REQUIRE(compiled.has_value());
        auto code = std::move(*compiled);
        auto const windows = abi == OperatingSystemAbi::Windows;
        REQUIRE((code.unwindTableBytes != 0) == windows);
        auto& trampolineEnd = windows ? code.unwindTableOffset : code.codeBytes;
        auto const compiledEnd = trampolineEnd;
        trampolineEnd = 1'048'576;
        auto const checked = checkArtifactCaps(code, empty->module());
        REQUIRE_FALSE(checked.has_value());
        CHECK(checked.error().code == CompileErrorCode::ArtifactTooLarge);
        CHECK_FALSE(checked.error().function.has_value());
        CHECK(checked.error().requested == uint64_t { trampolineEnd } - code.trampolineOffset);
        CHECK(checked.error().limit
              == artifactCapOf(
                     code.config.limits, code.config.target.architecture, isoline::compiler::ArtifactShape {})
                     + isoline::compiler::ArtifactPaddingBytes);
        trampolineEnd = compiledEnd;
        CHECK(checkArtifactCaps(code, empty->module()).has_value());
        // A Windows table, however large, is not the trampoline's; a System V trampoline that shrank fits.
        code.codeBytes = windows ? 1'048'576 : 16;
        CHECK(checkArtifactCaps(code, empty->module()).has_value());
    }
}

TEST_CASE("Compiler.checkArtifactCapsCountsEachFunctionsOwnFaultSites")
{
    // Many functions, each with fault sites of its own (fewer in all but one), under a cap each function fits
    // only by its own count: the one with the most is the first over a cap a byte below its total, and a
    // count that reached past a function's end, or missed its sites, would name another function or another
    // size. The sites are found by binary search, so the many sites cost the load no scan per function.
    // Compile-only and System V on any host, so the last adapter ends at the code's end; the section below
    // moves it to where a Windows target's unwind table starts.
    auto host = configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Production, {});
    host.target.abi = OperatingSystemAbi::SystemV;
    auto const x64 = isoline::compiler::x86_64::X64Target::create(host.target);
    REQUIRE(x64.has_value());
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    constexpr auto Functions = std::size_t { 1'000 };
    constexpr auto Busiest = Functions / 2;
    auto wat = std::string { "(module" };
    for ([[maybe_unused]] auto const function: std::views::iota(std::size_t { 0 }, Functions))
        wat += " (func (result i32) (i32.const 1))";
    wat += ")";
    auto const module = moduleOf(wat);
    auto compiled = Compiler { host, *x64, arena, cancellation }.compile(*module, {});
    REQUIRE(compiled.has_value());
    auto code = std::move(*compiled);
    auto const endOf = [&](std::size_t function) {
        return function + 1 < Functions ? code.functionOffsets[function + 1] : code.trampolineOffset;
    };
    // As many sites as the shortest function has bytes, one per byte, strictly ascending; half as many
    // elsewhere than in the busiest function.
    auto const shortest = std::ranges::min(std::views::iota(std::size_t { 0 }, Functions)
                                           | std::views::transform([&](std::size_t function) {
                                                 return endOf(function) - code.functionOffsets[function];
                                             }));
    REQUIRE(shortest >= 4);
    code.faultSites.clear();
    auto const sitesOf = [&](std::size_t function) {
        return function == Busiest ? shortest : shortest / 2;
    };
    for (auto const function: std::views::iota(std::size_t { 0 }, Functions))
        for (auto const site: std::views::iota(uint32_t { 0 }, sitesOf(function)))
            code.faultSites.push_back(
                isoline::compiler::FaultSite { .codeOffset = code.functionOffsets[function] + site });
    auto const bytesOf = [&](std::size_t function) {
        auto const adapterEnd =
            function + 1 < Functions ? code.adapterOffsets[function + 1] : uint64_t { code.codeBytes };
        return uint64_t { endOf(function) - code.functionOffsets[function] }
               + (adapterEnd - code.adapterOffsets[function])
               + (uint64_t { sitesOf(function) } * sizeof(isoline::compiler::FaultSite));
    };
    auto const most =
        std::ranges::max(std::views::iota(std::size_t { 0 }, Functions) | std::views::transform(bytesOf));
    auto const first = static_cast<uint32_t>(std::ranges::distance(
        std::views::iota(std::size_t { 0 }, Functions)
        | std::views::take_while([&](std::size_t function) { return bytesOf(function) < most; })));
    auto const padding = isoline::compiler::ArtifactPaddingBytes;
    REQUIRE(code.adapterOffsets.front() - code.trampolineOffset < most);
    // Every function's cap is the same: a floor and ceiling of one value, nothing per access.
    auto const capAt = [&](uint64_t limit) {
        code.config.limits.artifactBytesFloor = limit - padding;
        code.config.limits.artifactBytesCeiling = limit - padding;
        code.config.limits.artifactBytesPerMemoryAccess = 0;
        return checkArtifactCaps(code, module->module());
    };
    CHECK(capAt(most).has_value());
    auto const over = capAt(most - 1);
    REQUIRE_FALSE(over.has_value());
    CHECK(over.error().code == CompileErrorCode::ArtifactTooLarge);
    CHECK(over.error().function == std::optional<uint32_t> { first });
    CHECK(over.error().requested == most);
    CHECK(over.error().limit == most - 1);
    SECTION("a Windows target's last adapter ends at the unwind table, not at the code's end")
    {
        code.unwindTableOffset = code.codeBytes + 4'096;
        code.unwindTableBytes = 16;
        auto const last = capAt(most);
        REQUIRE_FALSE(last.has_value());
        CHECK(last.error().function == std::optional<uint32_t> { static_cast<uint32_t>(Functions - 1) });
        CHECK(last.error().requested == bytesOf(Functions - 1) + 4'096);
    }
}

namespace
{

/// A module that imports a get and a set of a context slot, as i32.
constexpr auto ContextSlotUser = std::string_view { R"((module
  (import "m" "get" (func $get (result i32)))
  (import "m" "set" (func $set (param i32)))
  (func (param i32) (result i32) (call $set (local.get 0)) (call $get)))
)" };

} // namespace

TEST_CASE("Compiler.recordsItsContextSlotImports")
{
    // The code keeps the list it was compiled with, held or sealed; the list decides the code, whose accesses
    // are neither sites nor stops: the function calls nothing, so its frame is only checked.
    using isoline::runtime::ContextSlotDirection;
    using isoline::runtime::ContextSlotImport;
    using isoline::runtime::ContextSlotWidth;
    auto const slots = std::vector<ContextSlotImport> {
        { .function = 0,
          .access = { .direction = ContextSlotDirection::Get,
                      .width = ContextSlotWidth::Bits32,
                      .slot = 1 } },
        { .function = 1,
          .access = { .direction = ContextSlotDirection::Set,
                      .width = ContextSlotWidth::Bits32,
                      .slot = 1 } },
    };
    for (auto const architecture:
         { isoline::compiler::machine::Architecture::X64, isoline::compiler::machine::Architecture::Arm64 })
    {
        CAPTURE(static_cast<int>(architecture));
        auto const config = configFor(architecture, ExecutionMode::Production, {});
        auto const target = isoline::compiler::machine::createTarget(config.target);
        REQUIRE(target.has_value());
        auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
        auto const cancellation = CompileCancellation {};
        auto const compiler = Compiler { config, **target, arena, cancellation };
        auto const module = moduleOf(ContextSlotUser);
        auto const listed = compiler.compile(*module, slots);
        auto const unlisted = compiler.compile(*module, {});
        REQUIRE(listed.has_value());
        REQUIRE(unlisted.has_value());
        CHECK(listed->contextSlots == slots);
        CHECK(unlisted->contextSlots.empty());
        CHECK(listed->code != unlisted->code);
        CHECK(listed->faultSites.empty());
        CHECK(listed->exceptionSites.empty());
        // Each access is far shorter than a call.
        CHECK(listed->adapterOffsets.front() < unlisted->adapterOffsets.front());
    }
}

TEST_CASE("Contract.Compiler.contextSlotImportOfAnotherType", "[.contract]")
{
    // Function 0 is a get of an i32, listed as one of an i64: its access would leave a value of another type.
    auto const config =
        configFor(isoline::compiler::machine::Architecture::X64, ExecutionMode::Production, {});
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto arena = CountingArena { LargeBudget, *std::pmr::new_delete_resource() };
    auto const cancellation = CompileCancellation {};
    auto const slots = std::array { isoline::runtime::ContextSlotImport {
        .function = 0,
        .access = { .direction = isoline::runtime::ContextSlotDirection::Get,
                    .width = isoline::runtime::ContextSlotWidth::Bits64,
                    .slot = 0 } } };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore =
        Compiler { config, **target, arena, cancellation }.compile(*moduleOf(ContextSlotUser), slots);
    FAIL("SURVIVED");
}
