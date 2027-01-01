// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Corpus.hpp"
#include "Crossings.hpp"
#include "DifferentialRunner.hpp"
#include "Observation.hpp"
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline;
using namespace isoline::differential;

namespace
{

/// The binary of a module given as text.
[[nodiscard]] std::vector<std::byte> compiled(std::string_view text)
{
    auto module = text::compileText(text, text::TextLimits {});
    REQUIRE(module.has_value());
    return std::move(*module);
}

/// A provider whose functions each read or write its own global and memory: one that is only called, two that
/// call back through its table, whose slots 1 and 2 are the consumer's to fill, one that re-enters through
/// the host, and one that traps past its write.
///
/// It and Consumer have the same shape (one type, one host import first, memory 0 and global 0 of their own,
/// the shared table as table 0), so that code of either runs within bounds in the other's context: what
/// ContextFault makes it do.
constexpr auto Provider = std::string_view { R"(
(module
  (type $u (func (param i32) (result i32)))
  (import "env" "reenter" (func $reenter (type $u)))
  (memory 1)
  (global $g (mut i32) (i32.const 5))
  (table (export "table") 3 funcref)
  (elem (i32.const 0) func $touch)
  (func $touch (export "touch") (type $u)
    (global.set $g (i32.add (global.get $g) (local.get 0)))
    (i32.store (i32.const 8) (global.get $g))
    (global.get $g))
  (func (export "back") (type $u)
    (i32.add (call_indirect (type $u) (local.get 0) (i32.const 1)) (global.get $g)))
  (func (export "backTraps") (type $u)
    (i32.add (call_indirect (type $u) (local.get 0) (i32.const 2)) (global.get $g)))
  (func (export "reenters") (type $u) (i32.add (call $reenter (local.get 0)) (global.get $g)))
  (func (export "traps") (type $u)
    (global.set $g (local.get 0))
    (i32.store (i32.const 12) (local.get 0))
    (unreachable)))
)" };

/// The consumer of Provider: it writes its own functions over slots 1 and 2 of the provider's table, and
/// each of its exports reads its own global after the provider's function returned.
constexpr auto Consumer = std::string_view { R"(
(module
  (type $u (func (param i32) (result i32)))
  (import "env" "reenter" (func $reenter (type $u)))
  (import "provider" "touch" (func $touch (type $u)))
  (import "provider" "back" (func $back (type $u)))
  (import "provider" "reenters" (func $reenters (type $u)))
  (import "provider" "traps" (func $traps (type $u)))
  (import "provider" "table" (table 3 funcref))
  (memory 1)
  (global $h (mut i32) (i32.const 1000))
  (elem (i32.const 1) func $mine $mineTraps)
  (func $mine (type $u)
    (global.set $h (i32.add (global.get $h) (i32.const 1)))
    (i32.store (i32.const 16) (global.get $h))
    (global.get $h))
  (func $mineTraps (type $u) (global.set $h (local.get 0)) (unreachable))
  (func (export "callsTouch") (type $u) (i32.add (call $touch (local.get 0)) (global.get $h)))
  (func (export "callsBack") (type $u) (i32.add (call $back (local.get 0)) (global.get $h)))
  (func (export "callsReenters") (type $u) (i32.add (call $reenters (local.get 0)) (global.get $h)))
  (func (export "callsTraps") (type $u) (i32.add (call $traps (local.get 0)) (global.get $h))))
)" };

/// Two modules' bytes, and the run that links them: the provider, then the consumer.
class Pair
{
  public:
    Pair(std::string_view provider, std::string_view consumer):
        _provider { compiled(provider) }, _consumer { compiled(consumer) }
    {
    }

    [[nodiscard]] std::array<LinkedModule, 2> modules() const noexcept
    {
        return { LinkedModule { .name = "provider", .bytes = _provider },
                 LinkedModule { .name = "consumer", .bytes = _consumer } };
    }

    [[nodiscard]] std::vector<LoadedModule> loaded() const
    {
        auto run = loadForComparison(modules());
        REQUIRE(run.has_value());
        return std::move(*run);
    }

  private:
    std::vector<std::byte> _provider;
    std::vector<std::byte> _consumer;
};

/// The seeds a hand-written pair is run with: enough that the host's re-entries, whose target the arguments
/// choose, reach every export.
constexpr auto PairSeeds = uint64_t { 16 };

/// Why @p outcome is none, for a failed check; empty when there is one.
[[nodiscard]] std::string whyNot(std::expected<Verdict, Divergence> const& outcome)
{
    if (outcome)
        return {};
    return outcome.error().participant + " in " + outcome.error().field + "\n  expected "
           + outcome.error().expected + "\n  actual   " + outcome.error().actual;
}

/// The reference interpreter, which changes @p field's state of the instance of the run that a call did not
/// call, and only where that call trapped: an engine that loses what a trap in one instance left in another.
class StateFault final: public runtime::ICodeExecutor
{
  public:
    using Change = std::function<void(runtime::Store&, runtime::ModuleInstance const&)>;

    explicit StateFault(Change change): _change { std::move(change) } {}

    [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override { return _inner.engine(); }

    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> const& args,
        std::span<runtime::Value> const& results) override
    {
        auto outcome = _inner.invoke(store, function, args, results);
        if (!outcome && std::holds_alternative<runtime::Trap>(outcome.error()))
            _change(store, store.moduleInstance(1 - store.function(function).moduleInstance));
        return outcome;
    }

  private:
    reference::ReferenceInterpreter _inner;
    Change _change;
};

/// The compiled engine with the callee-context reload lost: after each instantiation every function's
/// dispatch row holds the context of the newest instance, so that a call into another instance runs its
/// callee in the caller's. In a store of one instance the rows are what they were.
class ContextFault final: public runtime::ICodeExecutor
{
  public:
    ContextFault(std::unique_ptr<runtime::ICodeExecutor> inner, std::shared_ptr<uint64_t> misdirected):
        _inner { std::move(inner) }, _misdirected { std::move(misdirected) }
    {
    }

    [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override { return _inner->engine(); }

    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> const& args,
        std::span<runtime::Value> const& results) override
    {
        return _inner->invoke(store, function, args, results);
    }

    void prepareInstance(runtime::Store& store, uint32_t moduleInstance) noexcept override
    {
        _inner->prepareInstance(store, moduleInstance);
        auto const* const newest = store.dispatchRows()[firstOf(store, moduleInstance)].context;
        for (auto const instance: std::views::iota(uint32_t { 0 }, moduleInstance + 1))
        {
            auto const first = firstOf(store, instance);
            auto const count = store.moduleInstance(instance).module->code.size();
            auto entries = std::vector<runtime::DispatchEntry> {};
            for (auto const& row: std::span { store.dispatchRows() + first, count })
            {
                entries.push_back({ .code = row.code, .tailCode = row.tailCode });
                if (row.context != newest)
                    ++*_misdirected;
            }
            store.bindDispatch(first, instance, entries, newest);
        }
    }

  private:
    /// The address of the first function @p instance defines: each of the modules here defines one.
    [[nodiscard]] static runtime::FuncAddr firstOf(runtime::Store const& store, uint32_t instance) noexcept
    {
        auto const& module = store.moduleInstance(instance);
        return module.functions[module.module->importedCount(binary::ExternKind::Func)];
    }

    std::unique_ptr<runtime::ICodeExecutor> _inner;
    std::shared_ptr<uint64_t> _misdirected; ///< The rows given another instance's context.
};

} // namespace

TEST_CASE("Differential.linkedModulesAgree")
{
    // Every engine agrees on the pair in both lanes, and the run it agrees on really crossed: into the
    // provider, back into the waiting consumer through the provider's table, and back from an invocation the
    // host's reenter import nested.
    auto const pair = Pair { Provider, Consumer };
    auto const loaded = pair.loaded();
    for (auto const lane: EveryLane)
    {
        auto const crossings = std::make_shared<Crossings>();
        auto participants = everyEngine(lane);
        participants.push_back(crossingsParticipant(loaded, crossings));
        auto const runner =
            DifferentialRunner { std::move(participants), lane, FuzzLimits, InterruptionPlan {} };
        for (auto const seed: std::views::iota(uint64_t { 0 }, PairSeeds))
        {
            auto const outcome = runner.run(pair.modules(), seedBytes(seed));
            INFO("seed " << seed << " in lane " << nameOf(lane) << ": " << whyNot(outcome));
            REQUIRE(outcome.has_value());
            CHECK(*outcome == Verdict::Agree);
        }
        INFO(nameOf(lane));
        CHECK(crossings->calls[binary::Opcode::Call] > 0);
        CHECK(crossings->calls[binary::Opcode::CallIndirect] > 0);
        CHECK(crossings->back > 0);
        CHECK(crossings->backWithinReentry > 0);
        CHECK(crossings->back > crossings->backWithinReentry);
    }
}

TEST_CASE("Differential.linkedModulesObserveEveryInstance")
{
    // Both modules' exports are called, the provider's first, and each observation holds both instances'
    // memories, globals and tables, in the order they were instantiated.
    auto const pair = Pair { Provider, Consumer };
    auto const runner =
        DifferentialRunner { { referenceParticipant(),
                               interpreterParticipant(interpreter::availableDispatches().front()) },
                             Lane::Deterministic,
                             FuzzLimits,
                             InterruptionPlan {} };
    auto const observations = runner.observe(pair.loaded(), seedBytes(1));
    REQUIRE(!observations.empty());
    REQUIRE(observations.front().observation.has_value());
    auto const& observed = *observations.front().observation;
    CHECK(observed.instantiation.empty());
    CHECK(observed.instantiated.exportName == "provider.(instantiation)");
    CHECK(observed.instantiated.globals == std::vector<runtime::Value> { runtime::I32 { 5 } });
    auto const expected = std::to_array<std::string_view>({
        "consumer.(instantiation)",
        "provider.touch",
        "provider.back",
        "provider.backTraps",
        "provider.reenters",
        "provider.traps",
        "consumer.callsTouch",
        "consumer.callsBack",
        "consumer.callsReenters",
        "consumer.callsTraps",
    });
    // The instantiation, then the nine exports CallRounds times.
    REQUIRE(observed.calls.size() == 1 + ((expected.size() - 1) * DifferentialRunner::CallRounds));
    for (auto const& [call, name]: std::views::zip(observed.calls, expected))
        CHECK(call.exportName == name);
    for (auto const& call: observed.calls)
    {
        CHECK(call.memoryHashes.size() == 2);
        CHECK(call.globals.size() == 2);
        CHECK(call.tables.size() == 2);
    }
}

TEST_CASE("Differential.linkedModulesCompareTheOtherInstanceAfterATrap")
{
    // A call that traps leaves both instances' state compared: a change of the instance that was not called,
    // made only where the call trapped, is found, whichever of the two was called.
    struct Row
    {
        std::string_view field; ///< The field that differs.
        std::string_view
            called; ///< The module whose trapping calls the fault follows, as its exports are named.
        StateFault::Change change; ///< What the fault does to the other instance.
    };
    auto const addToGlobal = [](runtime::Store& store, runtime::ModuleInstance const& other) {
        auto& global = store.global(other.globals.front());
        global.assign(runtime::I32 { std::get<runtime::I32>(global.value()).bits + 1 });
    };
    auto const flipMemory = [](runtime::Store& store, runtime::ModuleInstance const& other) {
        store.memory(other.memories.front()).bytes().back() ^= std::byte { 1 };
    };
    for (auto const& row: std::to_array<Row>({
             { .field = "globals", .called = "provider.", .change = addToGlobal },
             { .field = "memoryHashes", .called = "provider.", .change = flipMemory },
             { .field = "globals", .called = "consumer.", .change = addToGlobal },
         }))
    {
        INFO(row.field << " after a call of " << row.called);
        auto const pair = Pair { Provider, Consumer };
        auto const change = [&](runtime::Store& store, runtime::ModuleInstance const& other) {
            auto const consumerCalled = &other == &store.moduleInstance(0);
            if (consumerCalled == (row.called == "consumer."))
                row.change(store, other);
        };
        auto const faulty = Participant {
            .name = "reference.state-fault",
            .makeExecutor = [&change](runtime::StoreLimits const& /*limits*/)
                -> std::unique_ptr<runtime::ICodeExecutor> { return std::make_unique<StateFault>(change); },
            .lowerModule = referenceParticipant().lowerModule,
        };
        auto const runner = DifferentialRunner {
            { referenceParticipant(), faulty }, Lane::Deterministic, FuzzLimits, InterruptionPlan {}
        };
        auto const outcome = runner.run(pair.modules(), seedBytes(1));
        REQUIRE(!outcome.has_value());
        CHECK(outcome.error().participant.starts_with("reference.state-fault"));
        CHECK(outcome.error().field == row.field);
        CHECK(outcome.error().expected.contains(row.called));
    }
}

TEST_CASE("Differential.linkedModulesFindALostContextReload")
{
    // What the pair adds: compiled code whose calls run the callee in its caller's instance context is found
    // by a pair, and by no module that runs alone, where every callee's context is the caller's.
    if (!hasCompiledEngine())
        SKIP("this host runs no compiled code");
    auto const pair = Pair { Provider, Consumer };
    auto const alone = compiled(Provider);
    for (auto const lane: EveryLane)
    {
        INFO(nameOf(lane));
        auto const misdirected = std::make_shared<uint64_t>(0);
        auto const sound = compiledParticipant(modeOf(lane), execution::HostCpuFeatureProbe {}.features());
        auto faulty = sound;
        faulty.name = "compiled.context-fault";
        faulty.makeExecutor =
            [make = sound.makeExecutor,
             misdirected](runtime::StoreLimits const& limits) -> std::unique_ptr<runtime::ICodeExecutor> {
            return std::make_unique<ContextFault>(make(limits), misdirected);
        };
        auto const runner = DifferentialRunner {
            { referenceParticipant(), sound, faulty }, lane, FuzzLimits, InterruptionPlan {}
        };
        for (auto const seed: std::views::iota(uint64_t { 0 }, PairSeeds))
        {
            auto const single = runner.run(alone, seedBytes(seed));
            INFO("seed " << seed << ": " << whyNot(single));
            REQUIRE(single.has_value());
            CHECK(*single == Verdict::Agree);
        }
        CHECK(*misdirected == 0);

        auto const linked = runner.run(pair.modules(), seedBytes(1));
        CHECK(*misdirected > 0);
        REQUIRE(!linked.has_value());
        INFO(whyNot(linked));
        CHECK(linked.error().participant.starts_with("compiled.context-fault"));
    }
}

TEST_CASE("Differential.linkedModulesCallTheProviderPastAFailedConsumer")
{
    // A consumer whose start function traps leaves its functions in the provider's table: every engine still
    // calls the provider's exports, which reach them, and agrees.
    auto const consumer = std::string { Consumer.substr(0, Consumer.rfind(')')) }
                          + "  (func $start (unreachable)) (start $start))";
    auto const pair = Pair { Provider, consumer };
    for (auto const lane: EveryLane)
    {
        INFO(nameOf(lane));
        auto const runner = DifferentialRunner { everyEngine(lane), lane, FuzzLimits, InterruptionPlan {} };
        auto const observations = runner.observe(pair.loaded(), seedBytes(1));
        for (auto const& observation: observations)
        {
            INFO(observation.participant);
            REQUIRE(observation.observation.has_value());
            CHECK(!observation.observation->instantiation.empty());
            auto const& calls = observation.observation->calls;
            REQUIRE(calls.size() == 1 + (5 * DifferentialRunner::CallRounds));
            CHECK(std::holds_alternative<runtime::Abrupt>(calls[0].outcome));
            REQUIRE(calls[2].exportName == "provider.back");
            CHECK(std::holds_alternative<std::vector<runtime::Value>>(calls[2].outcome));
        }
        auto const outcome = runner.compare(pair.modules(), seedBytes(1), observations);
        INFO(whyNot(outcome));
        CHECK(outcome.has_value());
    }
}

TEST_CASE("Differential.linkedModulesRefuseAMissingExport")
{
    // An import that names no export of the provider is not made up by the host: such a pair is not compared.
    auto const pair = Pair { R"((module (func (export "touch")) (table (export "table") 3 funcref)))",
                             R"((module (import "provider" "absent" (func))))" };
    auto const loaded = loadForComparison(pair.modules());
    REQUIRE(!loaded.has_value());
    CHECK(loaded.error() == Applicability::UnsupportedImport);
    // Nor is one that names an export of another kind.
    auto const other =
        Pair { R"((module (func (export "touch"))))", R"((module (import "provider" "touch" (memory 1))))" };
    CHECK(!loadForComparison(other.modules()).has_value());
    auto const runner = DifferentialRunner { { referenceParticipant(), referenceParticipant() },
                                             Lane::Deterministic,
                                             FuzzLimits,
                                             InterruptionPlan {} };
    CHECK(runner.run(pair.modules(), seedBytes(1)) == Verdict::Inconclusive);
}
