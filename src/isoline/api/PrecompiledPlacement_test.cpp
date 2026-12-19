// SPDX-License-Identifier: Apache-2.0
// A sealed object is relocation-free (P8 D9): the code it holds runs wherever the engine that loads it maps
// it. One object is loaded by two engines whose code memories place it at two bases, alive together, and
// every program of a table gives the same results at both.

#include <core/Random.hpp>
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

using isoline::api::CallerModuleBytes;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;

/// Code memory that seals through the system's and remembers where, and what, it sealed.
class PlacementRecordingCodeMemory final: public isoline::api::ICodeMemory
{
  public:
    /// Seals through the system's code memory, recording the code's base and a copy of the code as requested.
    /// @param request What to seal.
    /// @return The sealed code, or the system's refusal.
    [[nodiscard]] std::expected<std::unique_ptr<isoline::api::ISealedCode>, isoline::api::CodeMemoryError>
    seal(isoline::api::SealRequest const& request) override
    {
        auto const lock = std::scoped_lock { _mutex };
        return isoline::execution::testing::systemCodeMemory().seal(request).transform(
            [&](std::unique_ptr<isoline::api::ISealedCode> sealed) {
                _bases.push_back(sealed->code().data());
                _requested.emplace_back(request.code.begin(), request.code.end());
                return sealed;
            });
    }

    /// @return The base address of each code sealed so far, in order.
    [[nodiscard]] std::vector<std::byte const*> bases() const
    {
        auto const lock = std::scoped_lock { _mutex };
        return _bases;
    }

    /// @return The code of each seal as it was asked for, in order.
    [[nodiscard]] std::vector<std::vector<std::byte>> requested() const
    {
        auto const lock = std::scoped_lock { _mutex };
        return _requested;
    }

  private:
    mutable std::mutex _mutex;                      ///< Guards the records.
    std::vector<std::byte const*> _bases;           ///< Where each seal landed.
    std::vector<std::vector<std::byte>> _requested; ///< What each seal was asked to map.
};

/// One program: a module exporting `run: [i32] -> [i32]`, and the arguments it is run with.
struct Program
{
    std::string_view name;            ///< What a failure names.
    std::string_view wat;             ///< The module's text.
    std::array<int32_t, 4> arguments; ///< The arguments of its runs.
};

/// Ten programs, each exercising another kind of code the object holds: arithmetic, loops, calls, tables,
/// memory, globals, floats, a trap, recursion and branches.
constexpr auto Programs = std::to_array<Program>({
    { "add",
      R"((module (func (export "run") (param i32) (result i32) (i32.add (local.get 0) (i32.const 41)))))",
      { 0, 1, -1, 1000 } },
    { "loop",
      R"((module (func (export "run") (param i32) (result i32) (local i32 i32)
           (block (loop (br_if 1 (i32.ge_u (local.get 1) (local.get 0)))
             (local.set 2 (i32.add (local.get 2) (local.get 1)))
             (local.set 1 (i32.add (local.get 1) (i32.const 1))) (br 0)))
           (local.get 2))))",
      { 0, 1, 10, 100 } },
    { "call",
      R"((module (func $d (param i32) (result i32) (i32.mul (local.get 0) (i32.const 2)))
           (func (export "run") (param i32) (result i32) (call $d (call $d (local.get 0))))))",
      { 0, 3, -7, 1 << 20 } },
    { "call_indirect",
      R"((module (type $t (func (param i32) (result i32))) (table 2 funcref) (elem (i32.const 0) $a $b)
           (func $a (type $t) (i32.add (local.get 0) (i32.const 1)))
           (func $b (type $t) (i32.sub (local.get 0) (i32.const 1)))
           (func (export "run") (param i32) (result i32) (call_indirect (type $t) (i32.const 5) (local.get 0)))))",
      { 0, 1, 2, 3 } },
    { "memory",
      R"((module (memory 1) (data (i32.const 8) "\01\02\03\04")
           (func (export "run") (param i32) (result i32)
             (i32.store (i32.const 64) (local.get 0))
             (i32.add (i32.load (i32.const 64)) (i32.load8_u (i32.const 9))))))",
      { 0, 5, -1, 123456 } },
    { "global",
      R"((module (global $g (mut i32) (i32.const 7))
           (func (export "run") (param i32) (result i32)
             (global.set $g (i32.add (global.get $g) (local.get 0))) (global.get $g))))",
      { 0, 1, 2, 3 } },
    { "float",
      R"((module (func (export "run") (param i32) (result i32)
           (i32.trunc_sat_f64_s (f64.mul (f64.sqrt (f64.convert_i32_u (local.get 0))) (f64.const 1.5))))))",
      { 0, 4, 100, -1 } },
    { "trap",
      R"((module (func (export "run") (param i32) (result i32) (i32.div_s (i32.const 100) (local.get 0)))))",
      { 0, 1, 7, -1 } },
    { "recursion",
      R"((module (func $f (export "run") (param i32) (result i32)
           (if (result i32) (i32.le_s (local.get 0) (i32.const 1)) (then (local.get 0))
             (else (i32.add (call $f (i32.sub (local.get 0) (i32.const 1)))
                            (call $f (i32.sub (local.get 0) (i32.const 2)))))))))",
      { 0, 1, 10, 15 } },
    { "br_table",
      R"((module (func (export "run") (param i32) (result i32)
           (block $c (block $b (block $a (br_table $a $b $c (local.get 0)))
             (return (i32.const 10)))
             (return (i32.const 20)))
           (i32.const 30))))",
      { 0, 1, 2, 99 } },
});

/// The outcome of one run: its result, or that it trapped.
using Outcome = std::variant<uint32_t, std::monostate>;

/// @p module's `run` on each of @p program's arguments, in a store of @p engine's.
/// @return The outcomes, in the arguments' order.
[[nodiscard]] std::vector<Outcome> runsOf(Engine const& engine,
                                          isoline::api::Module const& module,
                                          Program const& program)
{
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto instance = store.instantiate(module, isoline::api::Imports {});
    REQUIRE(instance.has_value());
    auto const run = instance->function("run");
    REQUIRE(run.has_value());
    auto outcomes = std::vector<Outcome> {};
    for (auto const argument: program.arguments)
    {
        auto results = std::array<isoline::api::Value, 1> {};
        auto const arguments =
            std::array<isoline::api::Value, 1> { isoline::api::I32 { static_cast<uint32_t>(argument) } };
        if (instance->call(*run, arguments, results))
            outcomes.emplace_back(std::get<isoline::api::I32>(results[0]).bits);
        else
            outcomes.emplace_back(std::monostate {});
    }
    return outcomes;
}

} // namespace

TEST_CASE("PrecompiledPlacement.runsAtTwoAddresses")
{
    if (isoline::api::bestExecutionEngine().engine != ExecutionEngine::Compiled)
        SKIP("this host runs no compiled code");
    auto const key = isoline::cache::MacKey::generate(core::systemRandom());
    auto const cpu = isoline::api::HostCpuFeatureProbe {}.features();
    auto const configFor = [&](std::shared_ptr<isoline::api::ICodeMemory> memory) {
        return EngineConfig { .features = isoline::api::compiledFeatures(),
                              .engine = ExecutionEngine::Compiled,
                              .cpuFeatures = cpu,
                              .codeMemory = std::move(memory) };
    };
    auto const firstMemory = std::make_shared<PlacementRecordingCodeMemory>();
    auto const secondMemory = std::make_shared<PlacementRecordingCodeMemory>();
    auto const first = Engine { configFor(firstMemory) };
    auto const second = Engine { configFor(secondMemory) };
    REQUIRE(first.identity() == second.identity()); // Code memory is no part of what the code depends on.

    // Every module of the table stays loaded in both engines until the end, so that no mapping is reused.
    auto firstModules = std::vector<isoline::api::Module> {};
    auto secondModules = std::vector<isoline::api::Module> {};
    for (auto const& program: Programs)
    {
        INFO(program.name);
        auto const bytes = isoline::text::compileText(program.wat, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto payload = first.precompile(*bytes);
        REQUIRE(payload.has_value());
        auto const sealed = isoline::cache::sealObject(
            key,
            isoline::cache::ObjectContents {
                .source =
                    isoline::cache::CoreModuleSource { .moduleHash = isoline::cache::hashModule(*bytes) },
                .identity = first.identity(),
                .moduleBytes = *bytes,
                .payload = std::move(*payload) });
        auto const atFirst = first.loadPrecompiled(sealed, CallerModuleBytes {});
        auto const atSecond = second.loadPrecompiled(sealed, CallerModuleBytes {});
        REQUIRE(atFirst.has_value());
        REQUIRE(atSecond.has_value());
        auto const outcomes = runsOf(first, *atFirst, program);
        CHECK(outcomes == runsOf(second, *atSecond, program));
        // The runs are not all traps: the table's results are real values.
        CHECK(std::ranges::any_of(outcomes, [](Outcome const& outcome) { return outcome.index() == 0; }));
        firstModules.push_back(*atFirst);
        secondModules.push_back(*atSecond);
    }

    auto const firstBases = firstMemory->bases();
    auto const secondBases = secondMemory->bases();
    REQUIRE(firstBases.size() == Programs.size());
    REQUIRE(secondBases.size() == Programs.size());
    // Two addresses: no code of one engine is where any code of the other is, all alive together.
    for (auto const [index, base]: core::views::enumerate(firstBases))
        CHECK(base != secondBases[static_cast<std::size_t>(index)]);
    CHECK(std::ranges::none_of(
        firstBases, [&](std::byte const* base) { return std::ranges::contains(secondBases, base); }));
    // Relocation-free: the bytes mapped at both are the same ones.
    CHECK(firstMemory->requested() == secondMemory->requested());
}
