// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/compiler/machine/WideValues.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

// The logical roots every engine reports for one Wasm state (P20 Decisions D6, D18): a host function walks
// the store's registered root sources at a call, and the count is equal on every engine, the compiled
// one's stack map (its slots and its opaque items) included.

using isoline::api::Engine;
using isoline::api::ExecutionMode;
using isoline::api::FuncType;
using isoline::api::HostContext;
using isoline::api::Imports;
using isoline::api::Store;
using isoline::api::StoreLimits;
using isoline::api::Value;
using isoline::api::testing::EngineRow;
using isoline::api::testing::engineRows;
using isoline::api::testing::runtimeOf;

namespace
{

/// A function that holds three locals (an externref, a caught exnref, an i64) and three operands (an i32
/// constant, the externref, the exnref) at its call of the probe: six logical roots, the exnref read twice.
constexpr auto Guest = R"((module
  (import "host" "probe" (func $probe))
  (tag $t)
  (func (export "run") (result i32)
    (local $x externref) (local $e exnref) (local i64)
    (local.set $e (block $h (result exnref) (try_table (catch_all_ref $h) (throw $t)) (unreachable)))
    (i32.const 7)
    (local.get $x)
    (local.get $e)
    (call $probe)
    (drop)
    (drop)))
)";

/// A collection's poll that never stops it.
class NeverStops final: public isoline::garbagecollection::ICollectionPoll
{
  public:
    [[nodiscard]] std::expected<void, isoline::garbagecollection::CollectionStop> poll() override
    {
        return {};
    }
};

/// A tracer that counts the exceptions roots reach and moves nothing.
class ReachCounter final: public isoline::garbagecollection::IRootTracer
{
  public:
    [[nodiscard]] isoline::garbagecollection::HeapOffset forward(
        isoline::garbagecollection::HeapOffset offset) noexcept override
    {
        return offset;
    }

    void reachException(uint32_t /*address*/) override { ++reached; }

    uint64_t reached = 0; ///< The exceptions reached, each reach counted.
};

/// What the probe saw of the registered root sources.
struct ProbedRoots
{
    uint64_t logicalRoots = 0; ///< Every root counted: each cell visited, and each opaque item.
    uint64_t exceptions = 0;   ///< The exceptions its cells reached.

    [[nodiscard]] bool operator==(ProbedRoots const&) const = default;
};

/// Limits whose Deterministic grant fits the test thread's stack. The default limits ask about 137 MiB
/// (execution::requiredNativeStack()), and a compiled outermost call refuses, with CallStackExhausted and
/// before anything runs, a grant the thread's stack cannot hold, whatever the module (#436).
/// @return The limits.
[[nodiscard]] StoreLimits fittingLimits()
{
    auto limits = StoreLimits {};
    limits.maxStackValues = 4'096;
    limits.maxCallDepth = 500;
    limits.maxNestedInvocations = 4;
    return limits;
}

/// Runs Guest on @p row in @p mode and returns what its probe saw.
/// @param row The engine and its features.
/// @param mode Production, or Deterministic under fittingLimits() and the grant they need.
/// @return What the probe saw.
[[nodiscard]] ProbedRoots probedOn(EngineRow const& row, ExecutionMode mode)
{
    auto const limits = mode == ExecutionMode::Deterministic ? fittingLimits() : StoreLimits {};
    auto config = isoline::api::testing::contract::configOf(limits, row);
    config.mode = mode;
    if (auto const rule = isoline::api::hostFrameRule(); rule && mode == ExecutionMode::Deterministic)
        config.nativeStackBytes =
            isoline::api::requiredNativeStack(*rule, limits, isoline::compiler::machine::WideValues::No);
    auto engine = Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = Store { engine, *allocator };
    auto const bytes = isoline::text::compileText(Guest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto probed = std::optional<ProbedRoots> {};
    auto imports = Imports {};
    imports.define(
        "host",
        "probe",
        FuncType {},
        isoline::api::makeHostFunction([&](HostContext&, std::span<Value const>, std::span<Value>) noexcept
                                           -> std::expected<void, isoline::api::Abrupt> {
            auto& runtime = runtimeOf(store);
            auto poll = NeverStops {};
            auto pacer = isoline::garbagecollection::CollectionPacer { poll };
            auto tracer = ReachCounter {};
            auto visitor = isoline::garbagecollection::RootVisitor { runtime.heap(), tracer, pacer };
            std::ignore = runtime.rootSources().visitRoots(visitor);
            probed = ProbedRoots { .logicalRoots = visitor.logicalRoots(), .exceptions = tracer.reached };
            return {};
        }));
    auto instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto run = instance->function("run");
    REQUIRE(run.has_value());
    auto results = std::vector<Value>(1);
    auto const called = store.call(*run, {}, results);
    REQUIRE(called.has_value());
    REQUIRE(probed.has_value());
    return *probed;
}

} // namespace

TEST_CASE("StackMaps.opaqueCountMatchesTheInterpreters")
{
    // At the probe's call the Wasm state is three locals and three operands below the call: six logical
    // roots on every engine, the exnref's cells read twice (its local and its operand) by the interpreters.
    // The compiled engine's stack map counts what it does not read as opaque items, where an interpreter
    // visits a null reference: the split may differ, the count may not (D18).
    // Both modes: the guest's throw, caught by a catch_all_ref in its own frame, leaves the frame's charge
    // intact in Deterministic mode, so that the probe's call after it is admitted (#436).
    auto const row = GENERATE(from_range(engineRows()));
    auto const mode = GENERATE(ExecutionMode::Production, ExecutionMode::Deterministic);
    INFO(row.name << (mode == ExecutionMode::Deterministic ? " Deterministic" : " Production"));
    auto const probed = probedOn(row, mode);
    CHECK(probed.logicalRoots == 6);
    // The compiled engine's Production code keeps neither of the exnref's cells, dead past the call (the
    // operand is dropped, the local never read again): it counts both among the opaque items (D6). Its
    // Deterministic code keeps every cell (RootPolicy::AbstractStack), as the interpreters do.
    auto const keepsLiveOnly =
        row.engine == isoline::api::ExecutionEngine::Compiled && mode == ExecutionMode::Production;
    CHECK(probed.exceptions == (keepsLiveOnly ? 0U : 2U));
}
