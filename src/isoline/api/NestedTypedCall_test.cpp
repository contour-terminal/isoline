// SPDX-License-Identifier: Apache-2.0
//
// Nested typed calls (#416, milestone 2): a host function that calls back into its guest, its every way of
// calling back held to the checked path's, HostContext::invoke() from a generic host function. These are the
// oracle a nested lane is measured against: every case passes on the checked path, which every nested call
// takes today, and must keep passing once some of them take a faster one.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

/// The compiler's alloca(): room on the caller's own frame, which no function can take for it.
#ifdef _MSC_VER
    #include <malloc.h>
    #define ISOLINE_NESTED_TEST_ALLOCA _alloca
#else
    #define ISOLINE_NESTED_TEST_ALLOCA __builtin_alloca
#endif

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/SettledStack.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::api::Abrupt;
using isoline::api::CallError;
using isoline::api::Engine;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::api::FuncType;
using isoline::api::HostContext;
using isoline::api::I32;
using isoline::api::Imports;
using isoline::api::Instance;
using isoline::api::Limit;
using isoline::api::Store;
using isoline::api::StoreLimits;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::Value;
using isoline::api::testing::EngineRow;
using isoline::api::testing::onSettledStack;

namespace
{

/// The ping-pong guest. The host's h(k) calls down(k - 1) back and adds one to what it returns, so that
/// down(k) is k after k hops, guest to host to guest; run(n) calls h(1) n times, one hop each. The other
/// exports are what a host calls back into, or calls h a way of their own.
constexpr auto Guest = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (import "host" "h" (func $h (type $t)))
  (import "host" "interrupt" (func $interrupt))
  (tag $e (export "e") (param i32))
  (memory 1 1)
  (table $table 1 funcref)
  (elem (table $table) (i32.const 0) func $h)
  (elem declare func $h)
  (func (export "down") (param $k i32) (result i32)
    (if (result i32) (i32.eqz (local.get $k)) (then (i32.const 0)) (else (call $h (local.get $k)))))
  (func (export "run") (param $n i32) (result i32) (local $sum i32)
    (block $done (loop $next
      (br_if $done (i32.eqz (local.get $n)))
      (local.set $sum (i32.add (local.get $sum) (call $h (i32.const 1))))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br $next)))
    (local.get $sum))
  (func (export "trap") (param i32) (result i32) (unreachable))
  (func (export "load") (param i32) (result i32) (i32.load (local.get 0)))
  (func (export "faultAfter") (param i32) (result i32)
    (drop (call $h (local.get 0)))
    (i32.load (i32.const 0x10000)))
  (func (export "raise") (param i32) (result i32) (throw $e (local.get 0)))
  (func (export "catch") (param i32) (result i32)
    (block $caught (result i32)
      (try_table (catch $e $caught) (return (call $h (local.get 0))))
      (unreachable)))
  (func (export "signal") (param i32) (result i32) (call $interrupt) (local.get 0))
  (func (export "tail") (param i32) (result i32) (return_call $h (local.get 0)))
  (func (export "indirect") (param i32) (result i32)
    (call_indirect $table (type $t) (local.get 0) (i32.const 0)))
  (func (export "byRef") (param i32) (result i32) (call_ref $t (local.get 0) (ref.func $h))))
)" };

/// The features Guest's modules use past WebAssembly 2.0.
constexpr auto GuestFeatures = isoline::FeatureSet::wasm2()
                                   .with(isoline::Feature::ExceptionHandling)
                                   .with(isoline::Feature::TailCall)
                                   .with(isoline::Feature::TypedFunctionReferences);

/// How the host function h is made.
enum class HostKind : uint8_t
{
    Generic, ///< makeHostFunction(): values in spans.
    Typed,   ///< makeTypedHostFunction() of a context callable: uint32_t(HostContext&, uint32_t).
};

/// How the host function calls back into its guest. Form B of the plan, TypedCall::call(HostContext&, …),
/// joins these as a third row once it exists (#416 milestone 2, Task 5); its oracle is Invoke.
enum class Reentry : uint8_t
{
    Invoke,     ///< HostContext::invoke(): the checked path, and the oracle.
    TypedStore, ///< TypedCall::call(Store&, …) of the captured api::Store (form A).
};

/// Every way of making the host function and calling back, the oracle's first.
constexpr auto Ways = std::to_array<std::pair<HostKind, Reentry>>({
    { HostKind::Generic, Reentry::Invoke },
    { HostKind::Generic, Reentry::TypedStore },
    { HostKind::Typed, Reentry::Invoke },
    { HostKind::Typed, Reentry::TypedStore },
});

/// What each entry into the host function saw of the store.
struct HostEntry
{
    uint32_t argument = 0;          ///< Its argument.
    uint64_t steps = 0;             ///< Store::used(Limit::Steps).
    uint64_t stackValues = 0;       ///< Store::used(Limit::StackValues).
    uint64_t nestedInvocations = 0; ///< Store::used(Limit::NestedInvocations).

    bool operator==(HostEntry const&) const = default;
};

/// Whether the rig's store instantiated the guest: a step limit below what its element segments take
/// refuses it, the same for every way.
enum class Instantiation : uint8_t
{
    Refused,
    Done,
};

/// What one outermost call ended with, and what it left behind.
struct Observed
{
    Instantiation instantiation = Instantiation::Done; ///< Whether the guest was instantiated to call.
    std::optional<uint32_t> value;                     ///< Its result, if it returned.
    std::optional<CallError> error;                    ///< How it failed, if it did.
    uint64_t steps = 0;                                ///< Store::used(Limit::Steps) after it.
    uint64_t stackValues = 0;                          ///< Store::used(Limit::StackValues) after it.
    uint64_t nestedInvocations = 0;                    ///< Store::used(Limit::NestedInvocations) after it.
    std::vector<HostEntry> entries;                    ///< Every entry into h, in order.
    std::vector<uint32_t> notes;                       ///< What the host's script noted, in order.
};

/// The trap @p error ended with; nullopt for none or another failure.
[[nodiscard]] std::optional<TrapCode> trapOf(std::optional<CallError> const& error)
{
    if (!error)
        return std::nullopt;
    auto const* const trap = std::get_if<Trap>(&error->detail);
    return trap == nullptr ? std::nullopt : std::optional { trap->code };
}

/// The trap @p abrupt is; nullopt for another end.
[[nodiscard]] std::optional<TrapCode> trapOf(Abrupt const& abrupt)
{
    auto const* const trap = std::get_if<Trap>(&abrupt);
    return trap == nullptr ? std::nullopt : std::optional { trap->code };
}

/// How @p error reads in a failure's report: none, or its CallFailure and its trap code, as numbers.
[[nodiscard]] std::string describe(std::optional<CallError> const& error)
{
    if (!error)
        return "none";
    auto const trap = trapOf(error);
    return std::format(
        "failure {} trap {}", static_cast<int>(error->failure()), trap ? static_cast<int>(*trap) : -1);
}

/// What a note records of a nested call's end: its value, or 1000 plus its trap code, or 2000 for any other
/// failure.
[[nodiscard]] uint32_t noteOf(std::expected<uint32_t, Abrupt> const& result)
{
    if (result)
        return *result;
    if (auto const trap = trapOf(result.error()))
        return 1000 + static_cast<uint32_t>(*trap);
    return 2000;
}

/// The most frames, and stack values, a Deterministic case's store allows: far past what any case takes.
constexpr auto DeterministicCallDepth = uint32_t { 1'000 };
constexpr auto DeterministicStackValues = uint64_t { 1 } << 16U;

/// An engine of a row, in a mode, under limits, with the guest loaded.
class Setup
{
  public:
    /// @param row The engine row.
    /// @param mode The execution mode.
    /// @param limits The store limits every store of the engine keeps to; in Deterministic mode, at most
    ///               DeterministicCallDepth frames and DeterministicStackValues values, so that the compiled
    ///               engine's grant for them fits the settled stack.
    /// @param nativeStackBytes The compiled engine's native stack grant; none for the engine's default.
    Setup(EngineRow const& row,
          ExecutionMode mode,
          StoreLimits const& limits,
          std::optional<uint64_t> nativeStackBytes = std::nullopt):
        _engine { [&] {
            auto config = isoline::api::testing::contract::configOf(limits, row);
            if (mode == ExecutionMode::Deterministic)
            {
                config.store.maxCallDepth = std::min(config.store.maxCallDepth, DeterministicCallDepth);
                config.store.maxStackValues = std::min(config.store.maxStackValues, DeterministicStackValues);
            }
            config.mode = mode;
            if (nativeStackBytes)
                config.nativeStackBytes = *nativeStackBytes;
            if (auto const rule = isoline::api::hostFrameRule();
                rule && mode == ExecutionMode::Deterministic && row.engine == ExecutionEngine::Compiled)
                config.nativeStackBytes =
                    isoline::api::requiredNativeStack(*rule, config.store, isoline::api::WideValues::Yes);
            return config;
        }() },
        _module { [&] {
            auto const bytes = isoline::text::compileText(Guest, isoline::text::TextLimits {});
            REQUIRE(bytes.has_value());
            auto module = _engine.load(*bytes);
            REQUIRE(module.has_value());
            return *std::move(module);
        }() }
    {
    }

    [[nodiscard]] Engine const& engine() const noexcept { return _engine; }
    [[nodiscard]] isoline::api::Module const& module() const noexcept { return _module; }

  private:
    Engine _engine;
    isoline::api::Module _module;
};

class Rig;

/// What the host function h does with its argument, given the rig to call back through.
using Script = std::function<std::expected<uint32_t, Abrupt>(Rig&, HostContext&, uint32_t)>;

/// A store of a setup's engine with the guest instantiated, its h made and calling back one way.
class Rig
{
  public:
    /// @param setup The engine and the guest's module.
    /// @param host How h is made.
    /// @param reentry How h calls back.
    /// @param script What h does.
    Rig(Setup const& setup, HostKind host, Reentry reentry, Script script):
        _allocator { setup.engine().defaultMemoryAllocator() },
        _store { setup.engine(), *_allocator },
        _reentry { reentry },
        _script { std::move(script) }
    {
        auto imports = Imports {};
        auto const type =
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
        if (host == HostKind::Typed)
            imports.define("host",
                           "h",
                           type,
                           isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                               [this](HostContext& context, uint32_t argument) noexcept {
                                   return enter(context, argument);
                               }));
        else
            imports.define("host",
                           "h",
                           type,
                           isoline::api::makeHostFunction(
                               [this](HostContext& context,
                                      std::span<Value const> arguments,
                                      std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                   auto const result = enter(context, std::get<I32>(arguments[0]).bits);
                                   if (!result)
                                       return std::unexpected { result.error() };
                                   results[0] = I32 { *result };
                                   return {};
                               }));
        imports.define(
            "host",
            "interrupt",
            FuncType {},
            isoline::api::makeHostFunction([this](HostContext&,
                                                  std::span<Value const>,
                                                  std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                _store.interrupter()->interrupt();
                return {};
            }));
        if (auto made = _store.instantiate(setup.module(), imports))
            _instance.emplace(*std::move(made));
    }

    Rig(Rig const&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig const&) = delete;
    Rig& operator=(Rig&&) = delete;
    ~Rig() = default;

    /// Calls the export @p name with @p argument, outermost, through its TypedCall.
    /// @return How it ended and what it left behind.
    [[nodiscard]] Observed call(std::string_view name, uint32_t argument)
    {
        _entries.clear();
        _notes.clear();
        if (!_instance)
        {
            auto refused = Observed {};
            refused.instantiation = Instantiation::Refused;
            return refused;
        }
        auto const typed = _instance->typed<uint32_t(uint32_t)>(name);
        REQUIRE(typed.has_value());
        auto observed = Observed {};
        auto result = typed->call(_store, argument);
        if (result)
            observed.value = *result;
        else
            observed.error = std::move(result.error());
        observed.steps = _store.used(Limit::Steps);
        observed.stackValues = _store.used(Limit::StackValues);
        observed.nestedInvocations = _store.used(Limit::NestedInvocations);
        observed.entries = _entries;
        observed.notes = _notes;
        return observed;
    }

    /// Calls the guest's export @p name with @p argument back from inside h, the rig's way.
    /// @return Its result, or how it ended as h's own abrupt end would say it.
    [[nodiscard]] std::expected<uint32_t, Abrupt> reenter(HostContext& context,
                                                          std::string_view name,
                                                          uint32_t argument)
    {
        switch (_reentry)
        {
            case Reentry::Invoke: {
                auto const arguments = std::array { Value { I32 { argument } } };
                auto results = std::array { Value { I32 {} } };
                if (auto const invoked =
                        context.invoke(_instance->function(name)->address(), arguments, results);
                    !invoked)
                    return std::unexpected { invoked.error() };
                return std::get<I32>(results[0]).bits;
            }
            case Reentry::TypedStore: {
                auto const typed = _instance->typed<uint32_t(uint32_t)>(name);
                if (!typed)
                    return std::unexpected { Abrupt { isoline::api::HostFailure {} } };
                auto const result = typed->call(_store, argument);
                if (result)
                    return *result;
                return std::unexpected { abruptOf(context, result.error()) };
            }
        }
        return std::unexpected { Abrupt { isoline::api::HostFailure {} } };
    }

    /// Throws tag e with @p payload from inside h.
    /// @return The abrupt end h returns to throw it.
    [[nodiscard]] Abrupt raise(HostContext& context, uint32_t payload) const
    {
        auto values = std::vector { Value { I32 { payload } } };
        auto const exception = context.addException(_instance->tag("e")->address(), std::move(values));
        if (!exception)
            return exception.error();
        return Abrupt { isoline::api::Thrown { .exception = *exception } };
    }

    /// Records @p value in the call's notes.
    void note(uint32_t value) { _notes.push_back(value); }

    [[nodiscard]] Store& store() noexcept { return _store; }

  private:
    /// h's body: records the entry, then runs the script.
    std::expected<uint32_t, Abrupt> enter(HostContext& context, uint32_t argument)
    {
        _entries.push_back(HostEntry { .argument = argument,
                                       .steps = _store.used(Limit::Steps),
                                       .stackValues = _store.used(Limit::StackValues),
                                       .nestedInvocations = _store.used(Limit::NestedInvocations) });
        return _script(*this, context, argument);
    }

    /// What a host that called back through a TypedCall returns for its CallError: a trap or host failure as
    /// it is, and an uncaught exception added again (HostContext::addException()), to be thrown on.
    [[nodiscard]] static Abrupt abruptOf(HostContext& context, CallError const& error)
    {
        if (auto const* const trap = std::get_if<Trap>(&error.detail))
            return *trap;
        if (auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail))
            return *failure;
        if (auto const* const uncaught = std::get_if<isoline::api::UncaughtException>(&error.detail))
        {
            auto const exception = context.addException(uncaught->tag, uncaught->payload);
            if (!exception)
                return exception.error();
            return Abrupt { isoline::api::Thrown { .exception = *exception } };
        }
        return Abrupt { isoline::api::HostFailure {} };
    }

    std::unique_ptr<isoline::api::IMemoryAllocator> _allocator;
    Store _store;
    std::optional<Instance> _instance;
    Reentry _reentry;
    Script _script;
    std::vector<HostEntry> _entries;
    std::vector<uint32_t> _notes;
};

/// The ping-pong: h(k) is down(k - 1) + 1, called back; how that ended, it passes on.
std::expected<uint32_t, Abrupt> pingPong(Rig& rig, HostContext& context, uint32_t argument)
{
    return rig.reenter(context, "down", argument - 1).transform([](uint32_t value) { return value + 1; });
}

/// What a host does with a nested call's abrupt end.
enum class OnFailure : uint8_t
{
    PassOn,  ///< Returns it: the outer guest ends as the nested one did.
    Swallow, ///< Notes it and returns its argument: the outer guest goes on.
};

/// Calls @p name(@p argument) once on a fresh rig made @p way.
Observed observe(Setup const& setup,
                 std::pair<HostKind, Reentry> way,
                 Script const& script,
                 std::string_view name,
                 uint32_t argument)
{
    auto rig = Rig { setup, way.first, way.second, script };
    return rig.call(name, argument);
}

/// Requires @p actual, a call made another way, to agree with @p oracle, the checked path's.
void requireAgreement(Observed const& oracle, Observed const& actual)
{
    CAPTURE(describe(oracle.error), describe(actual.error));
    CHECK(actual.instantiation == oracle.instantiation);
    CHECK(actual.value == oracle.value);
    CHECK(actual.error == oracle.error);
    CHECK(actual.steps == oracle.steps);
    CHECK(actual.stackValues == oracle.stackValues);
    CHECK(actual.nestedInvocations == oracle.nestedInvocations);
    CHECK(actual.entries == oracle.entries);
    CHECK(actual.notes == oracle.notes);
}

/// Calls @p name(@p argument) every way on @p setup, each on a fresh store, and requires every way to agree
/// with the oracle's.
/// @return The oracle's observation.
Observed agreeEveryWay(Setup const& setup, Script const& script, std::string_view name, uint32_t argument)
{
    auto const oracle = observe(setup, Ways[0], script, name, argument);
    CAPTURE(describe(oracle.error));
    for (auto const& way: Ways | std::views::drop(1))
    {
        CAPTURE(static_cast<int>(way.first), static_cast<int>(way.second), name, argument);
        requireAgreement(oracle, observe(setup, way, script, name, argument));
    }
    return oracle;
}

/// The execution modes every case runs in.
constexpr auto Modes = std::to_array({ ExecutionMode::Production, ExecutionMode::Deterministic });

/// Runs @p body for every engine row this build runs and every mode, on a stack the typed lane takes.
void onEveryEngine(std::function<void(EngineRow const&, ExecutionMode)> const& body)
{
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    auto const mode = GENERATE(from_range(Modes));
    CAPTURE(row, static_cast<int>(mode));
    isoline::api::testing::skipUnlessWithin(row, GuestFeatures);
    onSettledStack([&] { body(row, mode); });
}

} // namespace

TEST_CASE("NestedTypedCall.everyWayBackAgreesWithTheCheckedPathAtEveryLimit", "[typed-host]")
{
    // At depth 1 (run(3): three hops one after another) and at depth N (down(4): four hops, each inside the
    // last), under every step limit up to the run's steps and every stack-value, call-depth and nesting limit
    // up to what it needs: the same outcome, the same use of both budgets after it and at every host entry,
    // and the same nesting.
    auto const [name, argument] =
        GENERATE(table<std::string_view, uint32_t>({ { "run", 3 }, { "down", 4 } }));
    onEveryEngine([&](EngineRow const& row, ExecutionMode mode) {
        auto const unlimited = agreeEveryWay(Setup { row, mode, StoreLimits {} }, pingPong, name, argument);
        CAPTURE(describe(unlimited.error));
        REQUIRE(unlimited.value == (name == "run" ? 3U : argument));
        auto const peakStackValues = std::ranges::max(
            unlimited.entries | std::views::transform([](auto const& entry) { return entry.stackValues; }));
        auto const sweep = [&](StoreLimits const& limits) {
            CAPTURE(limits.maxSteps, limits.maxStackValues, limits.maxCallDepth, limits.maxNestedInvocations);
            std::ignore = agreeEveryWay(Setup { row, mode, limits }, pingPong, name, argument);
        };
        for (auto const steps: std::views::iota(uint64_t { 1 }, unlimited.steps + 2))
            sweep(StoreLimits { .maxSteps = steps });
        for (auto const values: std::views::iota(uint64_t { 0 }, peakStackValues + 8))
            sweep(StoreLimits { .maxStackValues = values });
        for (auto const depth: std::views::iota(uint32_t { 0 }, (2 * argument) + 3))
            sweep(StoreLimits { .maxCallDepth = depth });
        for (auto const nestings: std::views::iota(uint32_t { 0 }, argument + 3))
            sweep(StoreLimits { .maxNestedInvocations = nestings });
    });
}

TEST_CASE("NestedTypedCall.aTrapInTheNestedCallIsSwallowedByTheHost", "[typed-host]")
{
    onEveryEngine([](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto const swallow = [](Rig& rig, HostContext& context, uint32_t argument) {
            rig.note(noteOf(rig.reenter(context, "trap", argument)));
            return std::expected<uint32_t, Abrupt> { argument + 100 };
        };
        auto const oracle = agreeEveryWay(setup, swallow, "down", 1);
        CHECK(oracle.value == 101U);
        CHECK(oracle.notes == std::vector { 1000 + static_cast<uint32_t>(TrapCode::Unreachable) });
        // The store goes on: the next call, the ping-pong, is the checked path's.
        for (auto const& way: Ways)
        {
            CAPTURE(static_cast<int>(way.first), static_cast<int>(way.second));
            auto rig = Rig { setup, way.first, way.second, swallow };
            REQUIRE(rig.call("down", 1).value == 101U);
            auto const again = rig.call("run", 2);
            CHECK(again.value == 202U);
            CHECK(again.stackValues == 0);
            CHECK(again.nestedInvocations == 0);
        }
    });
}

TEST_CASE("NestedTypedCall.aFaultInTheNestedCallThenOneInTheOuter", "[typed-host]")
{
    // An out-of-bounds load in the nested call, which the host swallows, then one in the outer guest: each
    // leaves through its own invocation's entry. On a guard-page row both are faults the handler turns into
    // the trap.
    auto const row = GENERATE(from_range(isoline::api::testing::engineRowsWithGuardPages()));
    auto const mode = GENERATE(from_range(Modes));
    CAPTURE(row, static_cast<int>(mode));
    isoline::api::testing::skipUnlessWithin(row, GuestFeatures);
    onSettledStack([&] {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto const swallow = [](Rig& rig, HostContext& context, uint32_t argument) {
            rig.note(noteOf(rig.reenter(context, "load", 0x10000)));
            return std::expected<uint32_t, Abrupt> { argument };
        };
        auto const oracle = agreeEveryWay(setup, swallow, "faultAfter", 1);
        auto const outOfBounds = static_cast<uint32_t>(TrapCode::OutOfBoundsMemoryAccess);
        CHECK(oracle.notes == std::vector { 1000 + outOfBounds });
        CHECK(trapOf(oracle.error) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(oracle.stackValues == 0);
        CHECK(oracle.nestedInvocations == 0);
    });
}

TEST_CASE("NestedTypedCall.anInterruptRaisedInsideTheNestedCall", "[typed-host]")
{
    // The nested guest calls a host function that interrupts the store; its HostReturn poll traps, and the
    // host passes that on or swallows it.
    auto const onFailure = GENERATE(OnFailure::PassOn, OnFailure::Swallow);
    CAPTURE(static_cast<int>(onFailure));
    onEveryEngine([&](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto const script = [onFailure](Rig& rig, HostContext& context, uint32_t argument) {
            auto const nested = rig.reenter(context, "signal", argument);
            rig.note(noteOf(nested));
            if (!nested && onFailure == OnFailure::PassOn)
                return nested;
            return std::expected<uint32_t, Abrupt> { argument };
        };
        auto const oracle = agreeEveryWay(setup, script, "down", 5);
        CHECK(oracle.notes == std::vector { 1000 + static_cast<uint32_t>(TrapCode::Interrupted) });
        if (onFailure == OnFailure::PassOn)
            CHECK(trapOf(oracle.error) == TrapCode::Interrupted);
    });
}

TEST_CASE("NestedTypedCall.anInterruptRaisedInTheHostBetweenTwoNestedCalls", "[typed-host]")
{
    auto const onFailure = GENERATE(OnFailure::PassOn, OnFailure::Swallow);
    CAPTURE(static_cast<int>(onFailure));
    onEveryEngine([&](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto const script = [onFailure](Rig& rig, HostContext& context, uint32_t argument) {
            auto const first = rig.reenter(context, "down", 0);
            rig.note(noteOf(first));
            rig.store().interrupter()->interrupt();
            auto const second = rig.reenter(context, "down", 0);
            rig.note(noteOf(second));
            if (!second && onFailure == OnFailure::PassOn)
                return second;
            return std::expected<uint32_t, Abrupt> { argument };
        };
        auto const oracle = agreeEveryWay(setup, script, "down", 5);
        CHECK(oracle.notes
              == std::vector<uint32_t> { 0, 1000 + static_cast<uint32_t>(TrapCode::Interrupted) });
        if (onFailure == OnFailure::PassOn)
            CHECK(trapOf(oracle.error) == TrapCode::Interrupted);
    });
}

TEST_CASE("NestedTypedCall.anExceptionTheNestedGuestThrowsIsThrownOnByTheHost", "[typed-host]")
{
    // Through invoke() the host returns the Thrown it was given; through a TypedCall it adds the uncaught
    // exception again. Caught by the outer guest, or leaving the outermost call uncaught.
    onEveryEngine([](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto const script = [](Rig& rig, HostContext& context, uint32_t argument) {
            return rig.reenter(context, "raise", argument + 40);
        };
        CHECK(agreeEveryWay(setup, script, "catch", 2).value == 42U);
        auto const uncaught = agreeEveryWay(setup, script, "down", 2);
        REQUIRE(uncaught.error.has_value());
        CHECK(uncaught.error->failure() == isoline::api::CallFailure::UncaughtException);
        CHECK(uncaught.stackValues == 0);
    });
}

TEST_CASE("NestedTypedCall.anExceptionTheHostThrowsIsCaughtByTheNestedGuest", "[typed-host]")
{
    // down(2) calls h(2), which calls catch(1) back; that calls h(1), which throws; catch(1) catches it and
    // returns its payload, 41, to h(2), which adds one.
    onEveryEngine([](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto const script = [](Rig& rig, HostContext& context, uint32_t argument) {
            if (argument == 1)
                return std::expected<uint32_t, Abrupt> { std::unexpected { rig.raise(context, 41) } };
            return rig.reenter(context, "catch", argument - 1).transform([](uint32_t value) {
                return value + 1;
            });
        };
        auto const oracle = agreeEveryWay(setup, script, "down", 2);
        CHECK(oracle.value == 42U);
        CHECK(oracle.stackValues == 0);
    });
}

TEST_CASE("NestedTypedCall.recursionEndsAtMaxNestedInvocationsAtTheSameHop", "[typed-host]")
{
    // down(50) under at most 10 nested invocations: the same hop's call back traps, which the hosts pass on,
    // or which the innermost swallows.
    auto const onFailure = GENERATE(OnFailure::PassOn, OnFailure::Swallow);
    CAPTURE(static_cast<int>(onFailure));
    onEveryEngine([&](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits { .maxNestedInvocations = 10 } };
        auto const script = [onFailure](Rig& rig, HostContext& context, uint32_t argument) {
            auto const nested = rig.reenter(context, "down", argument - 1);
            if (!nested)
            {
                rig.note(noteOf(nested));
                if (onFailure == OnFailure::PassOn)
                    return nested;
                return std::expected<uint32_t, Abrupt> { 0 };
            }
            return std::expected<uint32_t, Abrupt> { *nested + 1 };
        };
        auto const oracle = agreeEveryWay(setup, script, "down", 50);
        CHECK(oracle.notes.size() == (onFailure == OnFailure::PassOn ? oracle.entries.size() : 1));
        CHECK(oracle.notes.front() == 1000 + static_cast<uint32_t>(TrapCode::CallStackExhausted));
        CHECK(oracle.entries.size() <= 10);
        if (onFailure == OnFailure::PassOn)
            CHECK(trapOf(oracle.error) == TrapCode::CallStackExhausted);
        else
            CHECK(oracle.value == oracle.entries.size() - 1);
    });
}

TEST_CASE("NestedTypedCall.recursionEndsAtTheNativeStack", "[typed-host]")
{
    // Every host frame takes 128 KiB of an 8 MiB grant, on a 16 MiB stack, so that the native stack ends long
    // before the nesting limit, and every way traps CallStackExhausted there, cleanly. Where it ends is each
    // way's own: their frames differ, by build (a Release build reached 2237 to 3025 hops, the oracle 2684),
    // so the hop is compared against no other way's. The compiled engine alone checks the native stack; the
    // interpreters rely on the nesting limit.
    constexpr auto Room = std::size_t { 128 } << 10U;
    constexpr auto Grant = uint64_t { 8 } << 20U;
    auto const rows = isoline::api::testing::engineRows();
    auto const compiled = std::ranges::find(rows, ExecutionEngine::Compiled, &EngineRow::engine);
    if (compiled == rows.end())
        SKIP("the compiled engine runs no code on this host");
    auto const& row = *compiled;
    isoline::api::testing::skipUnlessWithin(row, GuestFeatures);
    onSettledStack([&] {
        auto const setup = Setup { row,
                                   ExecutionMode::Production,
                                   StoreLimits { .maxCallDepth = 1'000'000,
                                                 .maxStackValues = 1'000'000'000,
                                                 .maxNestedInvocations = 100'000 },
                                   Grant };
        auto const script = [](Rig& rig, HostContext& context, uint32_t argument) {
            auto volatile* const room = static_cast<std::byte*>(ISOLINE_NESTED_TEST_ALLOCA(Room));
            *room = std::byte { 1 };
            auto const nested = rig.reenter(context, "down", argument - 1);
            if (!nested)
            {
                rig.note(noteOf(nested));
                return nested;
            }
            return std::expected<uint32_t, Abrupt> { *nested + 1 };
        };
        for (auto const& way: Ways)
        {
            CAPTURE(static_cast<int>(way.first), static_cast<int>(way.second));
            auto const observed = observe(setup, way, script, "down", 10'000);
            CHECK(trapOf(observed.error) == TrapCode::CallStackExhausted);
            REQUIRE_FALSE(observed.notes.empty());
            CHECK(observed.notes.front() == 1000 + static_cast<uint32_t>(TrapCode::CallStackExhausted));
            CHECK(observed.entries.size() > 10);
            CHECK(observed.stackValues == 0);
            CHECK(observed.nestedInvocations == 0);
        }
    });
}

TEST_CASE("NestedTypedCall.returnCallCallIndirectAndCallRefReachTheReenteringImport", "[typed-host]")
{
    auto const name =
        GENERATE(std::string_view { "tail" }, std::string_view { "indirect" }, std::string_view { "byRef" });
    CAPTURE(name);
    onEveryEngine([&](EngineRow const& row, ExecutionMode mode) {
        auto const unlimited = agreeEveryWay(Setup { row, mode, StoreLimits {} }, pingPong, name, 3);
        CHECK(unlimited.value == 3U);
        for (auto const steps: std::views::iota(uint64_t { 1 }, unlimited.steps + 2))
        {
            CAPTURE(steps);
            std::ignore =
                agreeEveryWay(Setup { row, mode, StoreLimits { .maxSteps = steps } }, pingPong, name, 3);
        }
    });
}

TEST_CASE("NestedTypedCall.reentryRootSlotsNeverMoveAsTheyGrow", "[typed-host]")
{
    // A registered slot is linked into the store's root list by its address: growing the stack's slots past
    // the inline ones adds chunks and moves none.
    using isoline::execution::LaneRootSlots;
    auto const index = isoline::execution::CompiledCodeIndex {};
    auto const state = isoline::compiler::ExecutionState {};
    auto const stack = isoline::runtime::NativeStackState {};
    auto slots = LaneRootSlots { index, state, stack };
    auto const lastInline = LaneRootSlots::InlineSlots - 1;
    auto* const first = slots.at(0);
    auto* const last = slots.at(lastInline);
    REQUIRE(first != nullptr);
    REQUIRE(last != nullptr);
    CHECK(slots.at(lastInline + 1) == nullptr);
    auto const deepIndex = lastInline + (2 * LaneRootSlots::ChunkSlots);
    REQUIRE(slots.grow(deepIndex));
    auto* const deep = slots.at(deepIndex);
    REQUIRE(deep != nullptr);
    CHECK(slots.at(deepIndex + LaneRootSlots::ChunkSlots) == nullptr);
    REQUIRE(slots.grow(deepIndex + (3 * LaneRootSlots::ChunkSlots)));
    CHECK(slots.at(0) == first);
    CHECK(slots.at(lastInline) == last);
    CHECK(slots.at(deepIndex) == deep);
    CHECK_FALSE(first->registration.has_value());
}

TEST_CASE("NestedTypedCall.reentryCallsBackPastTheInlineRootSlots", "[typed-host]")
{
    // A re-entry callable's calls back through the lane, 80 deep, under the default nesting limit (100): past
    // the stack's 64 inline root slots into a chunk, each depth's roots registered from its own slot as its
    // call begins and unregistered as it ends, so that the run returns 80 every time, and a deeper run after
    // a shallower one reuses the slots it made.
    static_assert(isoline::execution::LaneRootSlots::InlineSlots < 80);
    auto const rows = isoline::api::testing::engineRows();
    auto const compiled = std::ranges::find(rows, ExecutionEngine::Compiled, &EngineRow::engine);
    if (compiled == rows.end())
        SKIP("the compiled engine runs no code on this host");
    isoline::api::testing::skipUnlessWithin(*compiled, GuestFeatures);
    onSettledStack([&] {
        auto const setup = Setup { *compiled, ExecutionMode::Production, StoreLimits {} };
        auto const allocator = setup.engine().defaultMemoryAllocator();
        auto store = Store { setup.engine(), *allocator };
        auto down = std::optional<isoline::api::TypedCall<uint32_t(uint32_t)>> {};
        auto const type =
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
        auto imports = Imports {};
        imports.define("host",
                       "h",
                       type,
                       isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                           [&down](isoline::api::ReentryContext& context, uint32_t value) noexcept {
                               auto const nested = down->call(context, value - 1);
                               return nested ? *nested + 1 : 0;
                           }));
        imports.define(
            "host",
            "interrupt",
            FuncType {},
            isoline::api::makeHostFunction(
                [](HostContext& /*context*/,
                   std::span<Value const> /*arguments*/,
                   std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> { return {}; }));
        auto const instance = store.instantiate(setup.module(), imports);
        REQUIRE(instance.has_value());
        auto const typed = instance->typed<uint32_t(uint32_t)>("down");
        REQUIRE(typed.has_value());
        down.emplace(*typed);
        for (auto const depth: { uint32_t { 3 }, uint32_t { 80 }, uint32_t { 80 }, uint32_t { 12 } })
        {
            CAPTURE(depth);
            auto const result = down->call(store, depth);
            REQUIRE(result.has_value());
            CHECK(*result == depth);
            CHECK(store.used(Limit::NestedInvocations) == 0);
        }
    });
}
