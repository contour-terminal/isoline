// SPDX-License-Identifier: Apache-2.0
//
// Nested typed calls (#416, milestone 2): a host function that calls back into its guest, its every way of
// calling back held to the checked path's, HostContext::invoke() from a generic host function. A re-entry
// callable's call back (TypedCall::call(ReentryContext&, ...)) is one of those ways: it takes the re-entry
// lane on the compiled engine, which every case holds to the oracle, and the lane's own cases below show that
// a call back takes it and that each condition it checks, violated alone, sends the call to the checked path
// with the same result.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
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
#include <isoline/api/testing/Contract.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/api/testing/SettledStack.hpp>
#include <isoline/execution/ReentryLane.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/runtime/testing/FiberDriver.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::api::Abrupt;
using isoline::api::CallError;
using isoline::api::CallFailure;
using isoline::api::Engine;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::api::FuncType;
using isoline::api::HostContext;
using isoline::api::I32;
using isoline::api::Imports;
using isoline::api::Instance;
using isoline::api::Limit;
using isoline::api::ReentryContext;
using isoline::api::Store;
using isoline::api::StoreLimits;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::TypedCall;
using isoline::api::Value;
using isoline::api::testing::EngineRow;
using isoline::api::testing::onSettledStack;

namespace
{

/// Where a host frame publishes the room it took with ISOLINE_NESTED_TEST_ALLOCA. An alloca whose address
/// never escapes may be dropped at -O2 (Clang drops it, a volatile store into it notwithstanding), and the
/// frame then takes none of the native stack a stack case measures: the address escapes here, so the room is
/// kept.
std::byte volatile* volatile publishedRoom = nullptr;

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
    Reentry, ///< makeTypedHostFunction() of a re-entry callable: uint32_t(ReentryContext&, uint32_t).
};

/// How the host function calls back into its guest.
enum class Reentry : uint8_t
{
    Invoke,       ///< HostContext::invoke(): the checked path, and the oracle.
    TypedStore,   ///< TypedCall::call(Store&, ...) of the captured api::Store.
    TypedContext, ///< TypedCall::call(HostContext&, ...): the general form.
    TypedReentry, ///< TypedCall::call(ReentryContext&, ...): a re-entry callable's, the re-entry lane.
};

/// A way of making the host function and calling back.
using Way = std::pair<HostKind, Reentry>;

/// Every way of making the host function and calling back, the oracle's first.
constexpr auto Ways = std::to_array<Way>({
    { HostKind::Generic, Reentry::Invoke },
    { HostKind::Generic, Reentry::TypedStore },
    { HostKind::Generic, Reentry::TypedContext },
    { HostKind::Typed, Reentry::Invoke },
    { HostKind::Typed, Reentry::TypedStore },
    { HostKind::Typed, Reentry::TypedContext },
    { HostKind::Reentry, Reentry::TypedReentry },
});

/// The ways whose host holds a HostContext: those whose script may throw from the host (Rig::raise()),
/// which a re-entry callable cannot.
constexpr auto ContextWays = std::to_array<Way>({
    { HostKind::Generic, Reentry::Invoke },
    { HostKind::Generic, Reentry::TypedStore },
    { HostKind::Generic, Reentry::TypedContext },
    { HostKind::Typed, Reentry::Invoke },
    { HostKind::Typed, Reentry::TypedStore },
    { HostKind::Typed, Reentry::TypedContext },
});

/// The context the host function h was called with: a HostContext, or a re-entry callable's ReentryContext.
struct Caller
{
    HostContext* host = nullptr;       ///< A generic host's or a context callable's; null for a re-entry one.
    ReentryContext* reentry = nullptr; ///< A re-entry callable's; null otherwise.
};

/// What each entry into the host function saw of the store.
struct HostEntry
{
    uint32_t argument = 0; ///< Its argument.
    /// Store::used(Limit::Steps); none in a re-entry callable, whose call leaves the budget lent to its
    /// caller (the store's own counts read stale meanwhile).
    std::optional<uint64_t> steps;
    std::optional<uint64_t> stackValues; ///< Store::used(Limit::StackValues); none as steps.
    uint64_t nestedInvocations = 0;      ///< Store::used(Limit::NestedInvocations).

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

/// What the host function h does with its argument, given the rig to call back through and the context it
/// was called with.
using Script = std::function<std::expected<uint32_t, Abrupt>(Rig&, Caller const&, uint32_t)>;

/// The exports of Guest a host calls back, each (i32) -> i32.
constexpr auto CalledBack = std::to_array<std::string_view>(
    { "down", "run", "trap", "load", "faultAfter", "raise", "catch", "signal", "tail", "indirect", "byRef" });

/// A store of a setup's engine with the guest instantiated, its h made and calling back one way.
class Rig
{
  public:
    /// @param setup The engine and the guest's module.
    /// @param host How h is made.
    /// @param reentry How h calls back.
    /// @param script What h does.
    /// @param observer The store's poll observer; none for an unobserved store.
    Rig(Setup const& setup,
        HostKind host,
        Reentry reentry,
        Script script,
        isoline::api::IPollObserver* observer = nullptr):
        _allocator { setup.engine().defaultMemoryAllocator() },
        _store { setup.engine(),
                 *_allocator,
                 isoline::api::StoreOptions { .limits = {}, .observer = observer } },
        _reentry { reentry },
        _script { std::move(script) }
    {
        auto imports = Imports {};
        auto const type =
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
        switch (host)
        {
            case HostKind::Typed:
                imports.define("host",
                               "h",
                               type,
                               isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                                   [this](HostContext& context, uint32_t argument) noexcept {
                                       return enter(Caller { .host = &context }, argument);
                                   }));
                break;
            case HostKind::Reentry:
                imports.define("host",
                               "h",
                               type,
                               isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                                   [this](ReentryContext& context, uint32_t argument) noexcept {
                                       return enter(Caller { .reentry = &context }, argument);
                                   }));
                break;
            case HostKind::Generic:
                imports.define("host",
                               "h",
                               type,
                               isoline::api::makeHostFunction(
                                   [this](HostContext& context,
                                          std::span<Value const> arguments,
                                          std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                       auto const result = enter(Caller { .host = &context },
                                                                 std::get<I32>(arguments[0]).bits);
                                       if (!result)
                                           return std::unexpected { result.error() };
                                       results[0] = I32 { *result };
                                       return {};
                                   }));
                break;
        }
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
        {
            _instance.emplace(*std::move(made));
            // Every export h calls back, made ahead: a re-entry callable reaches nothing of the store but its
            // calls back.
            for (auto const name: CalledBack)
            {
                auto typed = _instance->typed<uint32_t(uint32_t)>(name);
                REQUIRE(typed.has_value());
                _typed.emplace(name, *typed);
            }
        }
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
    /// @param caller The context h was called with.
    /// @return Its result, or how it ended as h's own abrupt end would say it.
    [[nodiscard]] std::expected<uint32_t, Abrupt> reenter(Caller const& caller,
                                                          std::string_view name,
                                                          uint32_t argument)
    {
        auto const& typed = _typed.at(std::string { name });
        switch (_reentry)
        {
            case Reentry::Invoke: {
                auto const arguments = std::array { Value { I32 { argument } } };
                auto results = std::array { Value { I32 {} } };
                if (auto const invoked =
                        caller.host->invoke(_instance->function(name)->address(), arguments, results);
                    !invoked)
                    return std::unexpected { invoked.error() };
                return std::get<I32>(results[0]).bits;
            }
            case Reentry::TypedStore: {
                auto const result = typed.call(_store, argument);
                if (result)
                    return *result;
                return std::unexpected { abruptOf(*caller.host, result.error()) };
            }
            case Reentry::TypedContext: return typed.call(*caller.host, argument);
            case Reentry::TypedReentry: return typed.call(*caller.reentry, argument);
        }
        return std::unexpected { Abrupt { isoline::api::HostFailure {} } };
    }

    /// Throws tag e with @p payload from inside h, which holds a HostContext (ContextWays).
    /// @return The abrupt end h returns to throw it.
    [[nodiscard]] Abrupt raise(Caller const& caller, uint32_t payload) const
    {
        REQUIRE(caller.host != nullptr);
        auto values = std::vector { Value { I32 { payload } } };
        auto const exception = caller.host->addException(_instance->tag("e")->address(), std::move(values));
        if (!exception)
            return exception.error();
        return Abrupt { isoline::api::Thrown { .exception = *exception } };
    }

    /// The handle h calls @p name back through.
    [[nodiscard]] TypedCall<uint32_t(uint32_t)> const& typed(std::string_view name) const
    {
        return _typed.at(std::string { name });
    }

    /// Records @p value in the call's notes.
    void note(uint32_t value) { _notes.push_back(value); }

    [[nodiscard]] Store& store() noexcept { return _store; }

    /// The calls back that took the checked path though their function has compiled code
    /// (execution::ReentryLane::callsBackChecked()); none where the engine compiles nothing.
    [[nodiscard]] std::optional<uint64_t> callsBackChecked()
    {
        auto const* const target =
            isoline::api::testing::RuntimeAccess::typedTargetOf(_store, *_instance->function("down"));
        if (target == nullptr)
            return std::nullopt;
        return target->reentry->callsBackChecked();
    }

    [[nodiscard]] Instance const& instance() const noexcept { return *_instance; }

  private:
    /// h's body: records the entry, then runs the script.
    std::expected<uint32_t, Abrupt> enter(Caller const& caller, uint32_t argument)
    {
        auto const settled = caller.host != nullptr;
        _entries.push_back(HostEntry {
            .argument = argument,
            .steps = settled ? std::optional { _store.used(Limit::Steps) } : std::nullopt,
            .stackValues = settled ? std::optional { _store.used(Limit::StackValues) } : std::nullopt,
            .nestedInvocations = _store.used(Limit::NestedInvocations) });
        return _script(*this, caller, argument);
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
    std::map<std::string, TypedCall<uint32_t(uint32_t)>, std::less<>> _typed; ///< CalledBack's handles.
    Reentry _reentry;
    Script _script;
    std::vector<HostEntry> _entries;
    std::vector<uint32_t> _notes;
};

/// The ping-pong: h(k) is down(k - 1) + 1, called back; how that ended, it passes on.
std::expected<uint32_t, Abrupt> pingPong(Rig& rig, Caller const& caller, uint32_t argument)
{
    return rig.reenter(caller, "down", argument - 1).transform([](uint32_t value) { return value + 1; });
}

/// What a host does with a nested call's abrupt end.
enum class OnFailure : uint8_t
{
    PassOn,  ///< Returns it: the outer guest ends as the nested one did.
    Swallow, ///< Notes it and returns its argument: the outer guest goes on.
};

/// Calls @p name(@p argument) once on a fresh rig made @p way.
Observed observe(Setup const& setup, Way way, Script const& script, std::string_view name, uint32_t argument)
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
    // A re-entry callable's entries read no budget (HostEntry): the rest of each entry is compared.
    auto const seen = [&](std::vector<HostEntry> entries) {
        auto const reads =
            std::ranges::all_of(actual.entries, [](auto const& entry) { return entry.steps.has_value(); });
        if (!reads)
            for (auto& entry: entries)
                entry.steps = entry.stackValues = std::nullopt;
        return entries;
    };
    CHECK(seen(actual.entries) == seen(oracle.entries));
    CHECK(actual.notes == oracle.notes);
}

/// Calls @p name(@p argument) every way of @p ways (Ways, unless given) on @p setup, each on a fresh store,
/// and requires every way to agree with the oracle's, the first.
/// @return The oracle's observation.
Observed agreeEveryWay(Setup const& setup,
                       Script const& script,
                       std::string_view name,
                       uint32_t argument,
                       std::span<Way const> ways = Ways)
{
    auto const oracle = observe(setup, ways[0], script, name, argument);
    CAPTURE(describe(oracle.error));
    for (auto const& way: ways | std::views::drop(1))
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
        auto const peakStackValues =
            std::ranges::max(unlimited.entries | std::views::transform([](auto const& entry) {
                                 return entry.stackValues.value_or(0);
                             }));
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
        auto const swallow = [](Rig& rig, Caller const& caller, uint32_t argument) {
            rig.note(noteOf(rig.reenter(caller, "trap", argument)));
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
        auto const swallow = [](Rig& rig, Caller const& caller, uint32_t argument) {
            rig.note(noteOf(rig.reenter(caller, "load", 0x10000)));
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
        auto const script = [onFailure](Rig& rig, Caller const& caller, uint32_t argument) {
            auto const nested = rig.reenter(caller, "signal", argument);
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
        auto const script = [onFailure](Rig& rig, Caller const& caller, uint32_t argument) {
            auto const first = rig.reenter(caller, "down", 0);
            rig.note(noteOf(first));
            rig.store().interrupter()->interrupt();
            auto const second = rig.reenter(caller, "down", 0);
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
        auto const script = [](Rig& rig, Caller const& caller, uint32_t argument) {
            return rig.reenter(caller, "raise", argument + 40);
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
        auto const script = [](Rig& rig, Caller const& caller, uint32_t argument) {
            if (argument == 1)
                return std::expected<uint32_t, Abrupt> { std::unexpected { rig.raise(caller, 41) } };
            return rig.reenter(caller, "catch", argument - 1).transform([](uint32_t value) {
                return value + 1;
            });
        };
        auto const oracle = agreeEveryWay(setup, script, "down", 2, ContextWays);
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
        auto const script = [onFailure](Rig& rig, Caller const& caller, uint32_t argument) {
            auto const nested = rig.reenter(caller, "down", argument - 1);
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
        auto const script = [](Rig& rig, Caller const& caller, uint32_t argument) {
            auto volatile* const room = static_cast<std::byte*>(ISOLINE_NESTED_TEST_ALLOCA(Room));
            *room = std::byte { 1 };
            publishedRoom = room;
            auto const nested = rig.reenter(caller, "down", argument - 1);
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
    // Each slot's registration is made with it, unlinked until a call back links it.
    for (auto const* const slot: { first, last, deep })
    {
        REQUIRE(slot->link.has_value());
        CHECK(slot->link->state() == isoline::garbagecollection::RootSourceLinkState::Unlinked);
    }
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

namespace
{

/// The compiled engine's row, where this build runs one; else the case is skipped.
[[nodiscard]] EngineRow compiledRow()
{
    auto const rows = isoline::api::testing::engineRows();
    auto const compiled = std::ranges::find(rows, ExecutionEngine::Compiled, &EngineRow::engine);
    if (compiled == rows.end())
        SKIP("the compiled engine runs no code on this host");
    isoline::api::testing::skipUnlessWithin(*compiled, GuestFeatures);
    return *compiled;
}

/// A re-entry rig's ping-pong down(@p argument), checked against the oracle's and returned with the calls
/// back that took the checked path meanwhile.
struct LaneRun
{
    Observed observed;    ///< How it ended.
    uint64_t checked = 0; ///< The calls back of it the lane did not take.
};

/// Runs down(@p argument) on @p rig, whose host plays the ping-pong.
[[nodiscard]] LaneRun runOnRig(Rig& rig, std::string_view name, uint32_t argument)
{
    auto const before = rig.callsBackChecked();
    REQUIRE(before.has_value());
    auto observed = rig.call(name, argument);
    return LaneRun { .observed = std::move(observed), .checked = *rig.callsBackChecked() - *before };
}

} // namespace

TEST_CASE("NestedTypedCall.aCallBackTakesTheLane", "[typed-host]")
{
    // The store's first call back is checked (the lane, never prepared, compares no callable generation),
    // and readies the lane: every later one takes it, at depth 1 and at depth N, in both modes.
    auto const row = compiledRow();
    auto const mode = GENERATE(from_range(Modes));
    CAPTURE(static_cast<int>(mode));
    onSettledStack([&] {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto rig = Rig { setup, HostKind::Reentry, Reentry::TypedReentry, pingPong };
        auto const first = runOnRig(rig, "run", 3);
        CHECK(first.observed.value == 3U);
        CHECK(first.checked == 1);
        for (auto const& [name, argument]:
             { std::pair { std::string_view { "run" }, 5U }, std::pair { std::string_view { "down" }, 6U } })
        {
            CAPTURE(name, argument);
            auto const again = runOnRig(rig, name, argument);
            CHECK(again.observed.value == argument);
            CHECK(again.checked == 0);
            CHECK(again.observed.nestedInvocations == 0);
            CHECK(again.observed.stackValues == 0);
        }
    });
}

TEST_CASE("NestedTypedCall.eachRefusalAloneTakesTheCheckedPathWithTheSameResult", "[typed-host]")
{
    // One row of the lane's admission (execution::ReentryLane::admits(), D4) violated at a time, on a rig
    // whose lane is ready: the call back it refuses takes the checked path, and the run ends as the oracle's
    // (a generic host calling back through HostContext::invoke()) under the same violation.
    auto const row = compiledRow();
    onSettledStack([&] {
        SECTION("the nesting limit, reached")
        {
            // At most 4 nested invocations: the call back that would be the fifth is refused, and traps.
            auto const setup =
                Setup { row, ExecutionMode::Production, StoreLimits { .maxNestedInvocations = 4 } };
            auto rig = Rig { setup, HostKind::Reentry, Reentry::TypedReentry, pingPong };
            std::ignore = runOnRig(rig, "down", 1);
            auto const refused = runOnRig(rig, "down", 10);
            auto const oracle = observe(setup, Ways[0], pingPong, "down", 10);
            requireAgreement(oracle, refused.observed);
            CHECK(trapOf(refused.observed.error) == TrapCode::CallStackExhausted);
            CHECK(refused.checked == 1);
        }
        SECTION("the step budget, held")
        {
            // An invocation the embedder holds open (Store::openInvocation()) keeps the budget held.
            auto const setup = Setup { row, ExecutionMode::Production, StoreLimits {} };
            auto rig = Rig { setup, HostKind::Reentry, Reentry::TypedReentry, pingPong };
            std::ignore = runOnRig(rig, "run", 1);
            auto oracle = Rig { setup, HostKind::Generic, Reentry::Invoke, pingPong };
            auto const heldRun = [&](Rig& subject) {
                auto const held = subject.store().openInvocation();
                return subject.call("down", 3);
            };
            auto const before = *rig.callsBackChecked();
            auto const refused = heldRun(rig);
            requireAgreement(heldRun(oracle), refused);
            CHECK(refused.value == 3U);
            CHECK(*rig.callsBackChecked() - before == 3);
            // Released, the lane takes the next call back again.
            CHECK(runOnRig(rig, "down", 3).checked == 0);
        }
        SECTION("a poll observer")
        {
            auto const setup = Setup { row, ExecutionMode::Production, StoreLimits {} };
            auto counter = isoline::runtime::testing::PollCounter {};
            auto rig = Rig { setup, HostKind::Reentry, Reentry::TypedReentry, pingPong, &counter };
            auto oracleCounter = isoline::runtime::testing::PollCounter {};
            auto oracle = Rig { setup, HostKind::Generic, Reentry::Invoke, pingPong, &oracleCounter };
            std::ignore = runOnRig(rig, "run", 1);
            std::ignore = oracle.call("run", 1);
            auto const refused = runOnRig(rig, "down", 4);
            requireAgreement(oracle.call("down", 4), refused.observed);
            CHECK(refused.checked == 4);
            CHECK(counter.count(isoline::runtime::PollSite::FunctionEntry)
                  == oracleCounter.count(isoline::runtime::PollSite::FunctionEntry));
        }
        SECTION("code published since the lane was readied")
        {
            // A module instantiated in the store bumps its callable generation (D9): the next call back is
            // checked, synchronizes the thread and readies the lane again.
            auto const setup = Setup { row, ExecutionMode::Production, StoreLimits {} };
            auto rig = Rig { setup, HostKind::Reentry, Reentry::TypedReentry, pingPong };
            std::ignore = runOnRig(rig, "run", 1);
            REQUIRE(runOnRig(rig, "run", 2).checked == 0);
            auto const bytes =
                isoline::text::compileText(R"((module (func (export "f"))))", isoline::text::TextLimits {});
            REQUIRE(bytes.has_value());
            auto const module = setup.engine().load(*bytes);
            REQUIRE(module.has_value());
            REQUIRE(rig.store().instantiate(*module, Imports {}).has_value());
            auto const refused = runOnRig(rig, "run", 3);
            CHECK(refused.observed.value == 3U);
            CHECK(refused.checked == 1);
            CHECK(runOnRig(rig, "run", 3).checked == 0);
        }
        SECTION("the native stack, too short for the entry")
        {
            // Each host frame takes 64 KiB of a 1 MiB grant: the call back whose entry no longer fits above
            // the floor is refused, and traps CallStackExhausted on the checked path, which the hosts pass
            // on.
            constexpr auto Room = std::size_t { 64 } << 10U;
            auto const setup = Setup { row,
                                       ExecutionMode::Production,
                                       StoreLimits { .maxCallDepth = 1'000'000,
                                                     .maxStackValues = 1'000'000'000,
                                                     .maxNestedInvocations = 100'000 },
                                       uint64_t { 1 } << 20U };
            auto const script = [](Rig& rig, Caller const& caller, uint32_t argument) {
                auto volatile* const room = static_cast<std::byte*>(ISOLINE_NESTED_TEST_ALLOCA(Room));
                *room = std::byte { 1 };
                publishedRoom = room;
                return rig.reenter(caller, "down", argument - 1).transform([](uint32_t value) {
                    return value + 1;
                });
            };
            auto rig = Rig { setup, HostKind::Reentry, Reentry::TypedReentry, script };
            std::ignore = runOnRig(rig, "down", 1);
            auto const refused = runOnRig(rig, "down", 1'000);
            CHECK(trapOf(refused.observed.error) == TrapCode::CallStackExhausted);
            CHECK(refused.checked >= 1);
            CHECK(refused.observed.nestedInvocations == 0);
            CHECK(refused.observed.stackValues == 0);
            CHECK(runOnRig(rig, "down", 3).observed.value == 3U);
        }
    });
}

TEST_CASE("NestedTypedCall.anotherStoresTypedCallIsAnArgumentMismatch", "[typed-host]")
{
    // A TypedCall of another store's function, called back through a context of this one: refused, nothing
    // run, as HostContext::invoke() refuses a function its store does not hold, on every engine.
    onEveryEngine([](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto other = Rig { setup, HostKind::Generic, Reentry::Invoke, pingPong };
        auto const& foreign = other.typed("down");
        auto const mismatch = Abrupt { isoline::api::HostFailure {
            .kind = isoline::api::HostFailureKind::ArgumentMismatch, .code = 0, .mismatch = std::nullopt } };
        for (auto const& way: { Way { HostKind::Reentry, Reentry::TypedReentry },
                                Way { HostKind::Typed, Reentry::TypedContext },
                                Way { HostKind::Generic, Reentry::TypedContext } })
        {
            CAPTURE(static_cast<int>(way.first));
            auto const script = [&](Rig&, Caller const& caller, uint32_t argument) {
                auto const result = caller.reentry != nullptr ? foreign.call(*caller.reentry, argument)
                                                              : foreign.call(*caller.host, argument);
                CHECK(result == std::expected<uint32_t, Abrupt> { std::unexpected { mismatch } });
                return std::expected<uint32_t, Abrupt> { argument };
            };
            auto rig = Rig { setup, way.first, way.second, script };
            CHECK(rig.call("down", 3).value == 3U);
            CHECK(rig.call("down", 4).value == 4U);
        }
    });
}

TEST_CASE("NestedTypedCall.aLeafThatReentersIsRefused", "[typed-host]")
{
    // Owner ruling 1 of #416 milestone 2: a typed leaf, whose call leaves the budget lent to the generated
    // code that called it, captured the api::Store and calls into it: refused, HostFailure{LeafReentry},
    // nothing run or charged, and the store goes on. A re-entry callable that calls back through the store,
    // not its context, is refused alike. Every engine refuses it: an interpreter, which lends no budget,
    // calls the function through the generic host path, which closes the store to calls while it runs
    // (runtime::CallsIn).
    auto const leaf = GENERATE(true, false);
    CAPTURE(leaf);
    onEveryEngine([leaf](EngineRow const& row, ExecutionMode mode) {
        auto const setup = Setup { row, mode, StoreLimits {} };
        auto const allocator = setup.engine().defaultMemoryAllocator();
        auto store = Store { setup.engine(), *allocator };
        auto down = std::optional<TypedCall<uint32_t(uint32_t)>> {};
        auto seen = std::vector<std::expected<uint32_t, CallError>> {};
        auto const reenter = [&](uint32_t value) {
            seen.push_back(down->call(store, value - 1));
            return value;
        };
        auto imports = Imports {};
        auto const type =
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
        if (leaf)
            imports.define("host",
                           "h",
                           type,
                           isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                               [&](uint32_t value) noexcept { return reenter(value); }));
        else
            imports.define(
                "host",
                "h",
                type,
                isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                    [&](ReentryContext& /*context*/, uint32_t value) noexcept { return reenter(value); }));
        imports.define(
            "host",
            "interrupt",
            FuncType {},
            isoline::api::makeHostFunction([](HostContext&, std::span<Value const>, std::span<Value>) noexcept
                                               -> std::expected<void, Abrupt> { return {}; }));
        auto const instance = store.instantiate(setup.module(), imports);
        REQUIRE(instance.has_value());
        down.emplace(*instance->typed<uint32_t(uint32_t)>("down"));
        auto const result = down->call(store, 2);
        REQUIRE(result.has_value());
        CHECK(*result == 2U);
        REQUIRE(seen.size() == 1U);
        REQUIRE_FALSE(seen[0].has_value());
        CHECK(
            seen[0].error().detail
            == CallError::Detail { isoline::api::HostFailure {
                .kind = isoline::api::HostFailureKind::LeafReentry, .code = 0, .mismatch = std::nullopt } });
        CHECK(seen[0].error().failure() == CallFailure::HostFailure);
        CHECK(store.used(Limit::NestedInvocations) == 0);
        CHECK(store.used(Limit::StackValues) == 0);
        // The store goes on, by the checked path and by the typed lane.
        CHECK(down->call(store, 0) == std::expected<uint32_t, CallError> { 0U });
        CHECK(down->call(store, 0) == std::expected<uint32_t, CallError> { 0U });
    });
}

namespace
{

/// A guest whose import h, a re-entry callable, calls back exports of every signature the typed lane takes:
/// every number type, V128, more arguments than any convention passes in registers, and 0 to 4 results.
constexpr auto SignatureGuest = std::string_view { R"((module
  (import "host" "h" (func $h (param i32) (result i32)))
  (func (export "go") (param i32) (result i32) (call $h (local.get 0)))
  (func (export "nothing"))
  (func (export "i64") (param i64) (result i64) (i64.mul (local.get 0) (i64.const 3)))
  (func (export "f32") (param f32) (result f32) (f32.mul (local.get 0) (f32.const 2)))
  (func (export "f64") (param f64) (result f64) (f64.add (local.get 0) (f64.const 0.5)))
  (func (export "inverse") (param f32) (result f32) (f32.div (f32.const 1) (local.get 0)))
  (func (export "lanes") (param v128) (result v128) (i32x4.add (local.get 0) (local.get 0)))
  (func (export "pair") (param i32 i64) (result i64 i32) (local.get 1) (local.get 0))
  (func (export "triple") (param f32 f64 i32) (result i32 f64 f32) (local.get 2) (local.get 1) (local.get 0))
  (func (export "mixed") (param i32 i64 f32 f64 v128 i32 i64 f64 i32 i64 i32) (result i64 v128 f32 i32)
    (i64.add (local.get 1) (i64.add (local.get 6) (local.get 9)))
    (local.get 4)
    (f32.add (local.get 2) (f32.demote_f64 (f64.add (local.get 3) (local.get 7))))
    (i32.add (local.get 0) (i32.add (local.get 5) (i32.add (local.get 8) (local.get 10)))))
  (func (export "trapIf") (param i32) (result i64 v128)
    (if (local.get 0) (then (unreachable)))
    (i64.const 7) (v128.const i64x2 1 2)))
)" };

} // namespace

TEST_CASE("NestedTypedCall.everySignatureCallsBackAsTheReferenceInterpreterDoes", "[typed-host]")
{
    // Each call back's result is what the reference interpreter's checked call back returns, on every
    // engine; on the compiled one every call back after the first takes the lane, a trap in a call back of
    // cells included.
    using isoline::api::V128;
    using Mixed = std::tuple<int64_t, V128, float, int32_t>(
        int32_t, int64_t, float, double, V128, uint32_t, uint64_t, double, int32_t, int64_t, uint32_t);
    auto const vector = V128 { .lanes = { 0x0000'0002'0000'0001ULL, 0x0000'0004'0000'0003ULL } };
    onEveryEngine([&](EngineRow const& row, ExecutionMode mode) {
        auto engine = Engine { [&] {
            auto config = isoline::api::testing::contract::configOf(StoreLimits {}, row);
            config.mode = mode;
            if (mode == ExecutionMode::Deterministic)
            {
                config.store.maxCallDepth = DeterministicCallDepth;
                config.store.maxStackValues = DeterministicStackValues;
                if (auto const rule = isoline::api::hostFrameRule();
                    rule && row.engine == ExecutionEngine::Compiled)
                    config.nativeStackBytes =
                        isoline::api::requiredNativeStack(*rule, config.store, isoline::api::WideValues::Yes);
            }
            return config;
        }() };
        auto const bytes = isoline::text::compileText(SignatureGuest, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = engine.load(*bytes);
        REQUIRE(module.has_value());
        auto const allocator = engine.defaultMemoryAllocator();
        auto store = Store { engine, *allocator };
        struct Handles
        {
            TypedCall<void()> nothing;
            TypedCall<int64_t(int64_t)> i64;
            TypedCall<float(float)> f32;
            TypedCall<double(double)> f64;
            TypedCall<V128(V128)> lanes;
            TypedCall<std::tuple<int64_t, int32_t>(int32_t, int64_t)> pair;
            TypedCall<std::tuple<int32_t, double, float>(float, double, int32_t)> triple;
            TypedCall<Mixed> mixed;
            TypedCall<std::tuple<int64_t, V128>(int32_t)> trapIf;
        };
        auto handles = std::optional<Handles> {};
        auto failures = std::vector<std::string> {};
        auto const expect = [&](bool holds, std::string_view what) {
            if (!holds)
                failures.emplace_back(what);
        };
        auto imports = Imports {};
        imports.define(
            "host",
            "h",
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
            isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>([&](ReentryContext& context,
                                                                        uint32_t value) noexcept {
                auto const& calls = *handles;
                auto const signed64 = static_cast<int64_t>(value);
                expect(calls.nothing.call(context).has_value(), "nothing");
                expect(calls.i64.call(context, -signed64) == std::expected<int64_t, Abrupt> { -3 * signed64 },
                       "i64");
                expect(calls.f32.call(context, 1.25F) == std::expected<float, Abrupt> { 2.5F }, "f32");
                expect(calls.f64.call(context, 2.0) == std::expected<double, Abrupt> { 2.5 }, "f64");
                expect(calls.lanes.call(context, vector)
                           == std::expected<V128, Abrupt> { V128 {
                               .lanes = { 0x0000'0004'0000'0002ULL, 0x0000'0008'0000'0006ULL } } },
                       "lanes");
                expect(calls.pair.call(context, -5, signed64 << 40U)
                           == std::expected<std::tuple<int64_t, int32_t>, Abrupt> { std::tuple {
                               signed64 << 40U, -5 } },
                       "pair");
                expect(calls.triple.call(context, 0.75F, -1.5, 9)
                           == std::expected<std::tuple<int32_t, double, float>, Abrupt> { std::tuple {
                               9, -1.5, 0.75F } },
                       "triple");
                auto const mixed = calls.mixed.call(context,
                                                    -1,
                                                    -2,
                                                    1.5F,
                                                    2.25,
                                                    vector,
                                                    0xffff'fff0U,
                                                    0xffff'ffff'ffff'fff0ULL,
                                                    4.5,
                                                    100,
                                                    1000,
                                                    value);
                expect(mixed
                           == std::expected<std::tuple<int64_t, V128, float, int32_t>, Abrupt> { std::tuple {
                               int64_t { -2 - 16 + 1000 },
                               vector,
                               8.25F,
                               static_cast<int32_t>(-1 - 16 + 100 + value) } },
                       "mixed");
                expect(calls.trapIf.call(context, 0)
                           == std::expected<std::tuple<int64_t, V128>, Abrupt> { std::tuple {
                               int64_t { 7 }, V128 { .lanes = { 1, 2 } } } },
                       "trapIf(0)");
                auto const trapped = calls.trapIf.call(context, 1);
                expect(!trapped && trapOf(trapped.error()) == TrapCode::Unreachable, "trapIf(1)");
                return value + 1;
            }));
        auto const instance = store.instantiate(*module, imports);
        REQUIRE(instance.has_value());
        handles.emplace(Handles {
            .nothing = *instance->typed<void()>("nothing"),
            .i64 = *instance->typed<int64_t(int64_t)>("i64"),
            .f32 = *instance->typed<float(float)>("f32"),
            .f64 = *instance->typed<double(double)>("f64"),
            .lanes = *instance->typed<V128(V128)>("lanes"),
            .pair = *instance->typed<std::tuple<int64_t, int32_t>(int32_t, int64_t)>("pair"),
            .triple = *instance->typed<std::tuple<int32_t, double, float>(float, double, int32_t)>("triple"),
            .mixed = *instance->typed<Mixed>("mixed"),
            .trapIf = *instance->typed<std::tuple<int64_t, V128>(int32_t)>("trapIf") });
        auto const go = instance->typed<uint32_t(uint32_t)>("go");
        REQUIRE(go.has_value());
        auto const* const target =
            isoline::api::testing::RuntimeAccess::typedTargetOf(store, *instance->function("nothing"));
        for (auto const value: { 1U, 2U, 3U })
        {
            CAPTURE(value);
            auto const checkedBefore = target != nullptr ? target->reentry->callsBackChecked() : 0;
            CHECK(go->call(store, value) == std::expected<uint32_t, CallError> { value + 1 });
            CAPTURE(failures);
            CHECK(failures.empty());
            failures.clear();
            // The first call back readied the lane: every one after takes it.
            if (target != nullptr && value > 1)
                CHECK(target->reentry->callsBackChecked() == checkedBefore);
            CHECK(store.used(Limit::NestedInvocations) == 0);
            CHECK(store.used(Limit::StackValues) == 0);
        }
    });
}

namespace
{

/// A guest for calls back on a fiber: h makes h(k) = down(k - 1) + id(1), calling back; down(0) calls pause,
/// which suspends the fiber the store runs on, once; drive runs the case's host function, which starts the
/// fiber and resumes it from inside its guest call, whose budget the fiber's invocations charge (P12 D6).
constexpr auto FiberGuest = std::string_view { R"((module
  (import "host" "h" (func $h (param i32) (result i32)))
  (import "host" "pause" (func $pause))
  (import "host" "drive" (func $drive))
  (func (export "down") (param $k i32) (result i32)
    (if (result i32) (i32.eqz (local.get $k))
      (then (call $pause) (i32.const 0))
      (else (call $h (local.get $k)))))
  (func (export "id") (param i32) (result i32) (local.get 0))
  (func (export "drive") (param i32) (result i32) (call $drive) (local.get 0)))
)" };

} // namespace

TEST_CASE("NestedTypedCall.callsBackOnAFiberSuspendedInsideAndResumedOnAnotherThread", "[typed-host]")
{
    // Inside drive's host call, a fiber runs down(3): its calls back take the lane on its own stack, their
    // roots registered from its own slots, until down(0) suspends it three calls back deep. Meanwhile the
    // thread calls down(2) back on its own stack, its roots linked and unlinked out of LIFO order with the
    // fiber's; then another thread resumes the fiber, and the fiber's calls back after the move take the lane
    // too: the pause host call it was suspended in synchronized the thread it returned on (D9; a re-entry
    // callable itself reaches nothing that could move it), and the stack's floor is its own again. A context
    // callable calling back through its HostContext, the oracle, ends the same.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = compiledRow();
    auto const kind = GENERATE(HostKind::Typed, HostKind::Reentry);
    CAPTURE(static_cast<int>(kind));
    auto engine = Engine { isoline::api::testing::contract::configOf(StoreLimits {}, row) };
    auto const bytes = isoline::text::compileText(FiberGuest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = Store { engine, *allocator };
    auto stacks = isoline::fiber::testing::SystemFiberStacks {};
    auto driver = isoline::runtime::testing::FiberDriver { isoline::api::testing::runtimeOf(store), stacks };
    auto down = std::optional<TypedCall<uint32_t(uint32_t)>> {};
    auto id = std::optional<TypedCall<uint32_t(uint32_t)>> {};
    auto paused = false;
    auto failed = std::vector<std::string_view> {};
    auto onFiber = std::optional<std::expected<uint32_t, CallError>> {};
    auto onThread = std::optional<std::expected<uint32_t, Abrupt>> {};
    auto imports = Imports {};
    auto const none = FuncType {};
    auto const sum = [&](auto& context, uint32_t k) {
        auto const nested = down->call(context, k - 1);
        auto const one = id->call(context, 1);
        if (!nested || !one)
            failed.emplace_back("a call back");
        return (nested ? *nested : 0) + (one ? *one : 0);
    };
    auto const hType = FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
    if (kind == HostKind::Reentry)
        imports.define("host",
                       "h",
                       hType,
                       isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                           [&](ReentryContext& context, uint32_t k) noexcept { return sum(context, k); }));
    else
        imports.define("host",
                       "h",
                       hType,
                       isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                           [&](HostContext& context, uint32_t k) noexcept { return sum(context, k); }));
    imports.define(
        "host",
        "pause",
        none,
        isoline::api::makeHostFunction([&](HostContext&,
                                           std::span<Value const>,
                                           std::span<Value>) noexcept -> std::expected<void, Abrupt> {
            if (driver.runsTheStore() && !paused)
            {
                paused = true;
                driver.suspend();
            }
            return {};
        }));
    imports.define(
        "host",
        "drive",
        none,
        isoline::api::makeHostFunction([&](HostContext& context,
                                           std::span<Value const>,
                                           std::span<Value>) noexcept -> std::expected<void, Abrupt> {
            if (driver.start([&] { onFiber = down->call(store, 3); })
                != isoline::fiber::FiberState::Suspended)
                failed.emplace_back("the fiber did not suspend");
            onThread = down->call(context, 2);
            auto const resumed =
                isoline::api::testing::contract::onPreparedThread(engine, [&] { return driver.resume(); });
            if (resumed != std::optional { isoline::fiber::FiberState::Finished })
                failed.emplace_back("the fiber did not finish on the other thread");
            return {};
        }));
    onSettledStack([&] {
        auto const instance = store.instantiate(*module, imports);
        REQUIRE(instance.has_value());
        down.emplace(*instance->typed<uint32_t(uint32_t)>("down"));
        id.emplace(*instance->typed<uint32_t(uint32_t)>("id"));
        auto const drive = instance->typed<uint32_t(uint32_t)>("drive");
        REQUIRE(drive.has_value());
        auto const* const target =
            isoline::api::testing::RuntimeAccess::typedTargetOf(store, *instance->function("down"));
        REQUIRE(target != nullptr);
        // The lane readied by the store's first call back, on the thread's own stack.
        REQUIRE(down->call(store, 1) == std::expected<uint32_t, CallError> { 1U });
        auto const checked = target->reentry->callsBackChecked();
        CHECK(drive->call(store, 7) == std::expected<uint32_t, CallError> { 7U });
        CHECK(paused);
        CHECK(failed.empty());
        REQUIRE(onFiber.has_value());
        CHECK(*onFiber == std::expected<uint32_t, CallError> { 3U });
        REQUIRE(onThread.has_value());
        CHECK(*onThread == std::expected<uint32_t, Abrupt> { 2U });
        if (kind == HostKind::Reentry)
            CHECK(target->reentry->callsBackChecked() == checked);
        CHECK(store.used(Limit::NestedInvocations) == 0);
        CHECK(store.used(Limit::StackValues) == 0);
        CHECK(down->call(store, 4) == std::expected<uint32_t, CallError> { 4U });
    });
}

namespace
{

/// A guest whose outer function holds a struct in a local across h, a re-entry callable that calls back
/// churn, which allocates until collections run; the outer reads the struct after. Each churn allocates 64
/// structs and 64 arrays of 40 KiB, some 2.6 MiB: past the copying collector's trigger
/// (GcTriggerMinimumBytes, 1 MiB) twice, so that it copies inside every call back, and the zeroed arrays fill
/// the space it copied from.
constexpr auto ObjectGuest = std::string_view { R"((module
  (type $box (struct (field i32)))
  (type $bytes (array (mut i8)))
  (import "host" "h" (func $h (param i32) (result i32)))
  (func (export "outer") (param $n i32) (result i32) (local $held (ref null $box))
    (local.set $held (struct.new $box (i32.add (local.get $n) (i32.const 1000))))
    (i32.add (call $h (local.get $n)) (struct.get $box 0 (local.get $held))))
  (func (export "churn") (param $n i32) (result i32) (local $kept (ref null $box)) (local $i i32)
    (local.set $kept (struct.new $box (local.get $n)))
    (block $done (loop $next
      (br_if $done (i32.ge_u (local.get $i) (i32.const 64)))
      (drop (struct.new $box (local.get $i)))
      (drop (array.new_default $bytes (i32.const 40960)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $next)))
    (struct.get $box 0 (local.get $kept))))
)" };

static_assert(uint64_t { 64 } * 40960 > 2 * isoline::garbagecollection::GcTriggerMinimumBytes,
              "a churn allocates past the copying collector's trigger twice");

/// The collectors a call back collects under.
enum class CollectorUnderTest : uint8_t
{
    Null,    ///< Reclaims nothing: the heap's bytes are every allocation's.
    Copying, ///< Every engine's default, copying the live objects when its trigger is due.
    Stress,  ///< Collects at every safepoint, a freed object poisoned.
};

} // namespace

TEST_CASE("NestedTypedCall.aCollectionInsideACallBackWalksTheOuterAndNestedFrames", "[typed-host]")
{
    // Under the stress collector (a collection at every safepoint, a freed object poisoned) and the copying
    // one (which copies the live objects once its trigger is due, inside every call back here): collections
    // inside a call back through the lane walk the nested frames from their own exit and the outer ones from
    // the exit the lane parked, so that the object each holds in a local survives, by content, where the
    // collector moved it. Under the null collector, which reclaims nothing, the heap holds exactly the
    // checked path's bytes once the outermost call is back: what the call back allocated inline was adopted
    // (finding B of tests/fuzz/campaigns/p20b.json). The oracle is a generic host calling back through
    // HostContext::invoke().
    using CollectorFactory = std::unique_ptr<isoline::garbagecollection::ICollector> (*)();
    auto const under =
        GENERATE(CollectorUnderTest::Null, CollectorUnderTest::Copying, CollectorUnderTest::Stress);
    CAPTURE(static_cast<int>(under));
    auto const collector = [under]() -> CollectorFactory {
        using isoline::garbagecollection::CollectorKind;
        using isoline::garbagecollection::CollectorTable;
        switch (under)
        {
            case CollectorUnderTest::Null:
                return CollectorTable[std::to_underlying(CollectorKind::None)].factory;
            case CollectorUnderTest::Copying:
                return CollectorTable[std::to_underlying(CollectorKind::Copying)].factory;
            case CollectorUnderTest::Stress: return isoline::garbagecollection::testing::makeStressCollector;
        }
        return nullptr;
    }();
    auto const row = compiledRow();
    isoline::api::testing::skipUnlessWithin(
        row, isoline::FeatureSet::none().with(isoline::Feature::GarbageCollection));
    auto engine = Engine { isoline::api::testing::contract::configOf(StoreLimits {}, row) };
    auto const bytes = isoline::text::compileText(ObjectGuest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    // The heap a way leaves behind, and its collections.
    struct Left
    {
        std::optional<uint32_t> value;
        uint64_t usedBytes = 0;
        uint64_t collections = 0;
    };
    auto const run = [&](HostKind kind) {
        auto const allocator = engine.defaultMemoryAllocator();
        auto const store =
            isoline::api::testing::RuntimeAccess::storeWithCollector(engine, *allocator, collector);
        auto churn = std::optional<TypedCall<uint32_t(uint32_t)>> {};
        auto churnAddress = isoline::api::FuncAddr { 0 };
        auto imports = Imports {};
        auto const type =
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
        if (kind == HostKind::Reentry)
            imports.define("host",
                           "h",
                           type,
                           isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                               [&](ReentryContext& context, uint32_t n) noexcept {
                                   auto const churned = churn->call(context, n);
                                   return churned ? *churned : 0;
                               }));
        else
            imports.define("host",
                           "h",
                           type,
                           isoline::api::makeHostFunction(
                               [&](HostContext& context,
                                   std::span<Value const> arguments,
                                   std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                   auto churned = std::array { Value { I32 {} } };
                                   if (auto const invoked = context.invoke(churnAddress, arguments, churned);
                                       !invoked)
                                       return std::unexpected { invoked.error() };
                                   results[0] = churned[0];
                                   return {};
                               }));
        auto left = Left {};
        onSettledStack([&] {
            auto const instance = store->instantiate(*module, imports);
            REQUIRE(instance.has_value());
            churn.emplace(*instance->typed<uint32_t(uint32_t)>("churn"));
            churnAddress = instance->function("churn")->address();
            auto const outer = instance->typed<uint32_t(uint32_t)>("outer");
            REQUIRE(outer.has_value());
            for (auto const n: { 1U, 2U, 3U })
            {
                auto const result = outer->call(*store, n);
                if (!result)
                    return;
                left.value = *result;
            }
            auto const& runtime = isoline::api::testing::runtimeOf(*store);
            left.usedBytes = runtime.heap().usedBytes();
            left.collections = runtime.completedCollections();
        });
        return left;
    };
    auto const oracle = run(HostKind::Generic);
    auto const lane = run(HostKind::Reentry);
    CHECK(oracle.value == std::optional { 3U + 1003U });
    CHECK(lane.value == oracle.value);
    switch (under)
    {
        case CollectorUnderTest::Stress:
            // Not vacuous: collections ran, the call backs' among them.
            CHECK(oracle.collections > 0);
            CHECK(lane.collections > 0);
            break;
        case CollectorUnderTest::Copying:
            // Not vacuous: the trigger was due in every call back, at the same allocations either way.
            CHECK(oracle.collections >= 3);
            CHECK(lane.collections == oracle.collections);
            CHECK(lane.usedBytes == oracle.usedBytes);
            break;
        case CollectorUnderTest::Null: CHECK(lane.usedBytes == oracle.usedBytes); break;
    }
}

TEST_CASE("NestedTypedCall.aCallBackRunsUnderTheHostsRoundingMode", "[typed-host]")
{
    // D10, the owner's ruling for every typed call: a call back through the lane finds the floating-point
    // control as the re-entry callable left it, and leaves it so. inverse(3) is f32 1/3, whose rounding each
    // mode decides.
    auto const row = compiledRow();
    auto engine = Engine { isoline::api::testing::contract::configOf(StoreLimits {}, row) };
    auto const bytes = isoline::text::compileText(SignatureGuest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = Store { engine, *allocator };
    auto inverse = std::optional<TypedCall<float(float)>> {};
    auto mode = FE_TONEAREST;
    auto seen = std::vector<std::pair<uint32_t, uint32_t>> {}; // the guest's quotient, the host's
    auto modeAfter = std::vector<int> {};
    auto imports = Imports {};
    imports.define("host",
                   "h",
                   FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
                   isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                       [&](ReentryContext& context, uint32_t value) noexcept {
                           std::fesetround(mode);
                           auto const guest = inverse->call(context, 3.0F);
                           // Stored before the mode changes back: a volatile keeps the host's quotient here.
                           auto volatile one = 1.0F;
                           auto volatile three = 3.0F;
                           auto volatile quotient = one / three;
                           modeAfter.push_back(std::fegetround());
                           std::fesetround(FE_TONEAREST);
                           seen.emplace_back(guest ? std::bit_cast<uint32_t>(*guest) : 0,
                                             std::bit_cast<uint32_t>(static_cast<float>(quotient)));
                           return value;
                       }));
    onSettledStack([&] {
        auto const instance = store.instantiate(*module, imports);
        REQUIRE(instance.has_value());
        inverse.emplace(*instance->typed<float(float)>("inverse"));
        auto const go = instance->typed<uint32_t(uint32_t)>("go");
        REQUIRE(go.has_value());
        auto const* const target =
            isoline::api::testing::RuntimeAccess::typedTargetOf(store, *instance->function("inverse"));
        REQUIRE(target != nullptr);
        REQUIRE(go->call(store, 1).has_value()); // readies the lane
        auto const checked = target->reentry->callsBackChecked();
        for (auto const each: { FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO, FE_TONEAREST })
        {
            CAPTURE(each);
            mode = each;
            seen.clear();
            modeAfter.clear();
            CHECK(go->call(store, 2) == std::expected<uint32_t, CallError> { 2U });
            REQUIRE(seen.size() == 1);
            CHECK(seen[0].first == seen[0].second);
            CHECK(modeAfter == std::vector { each });
        }
        CHECK(target->reentry->callsBackChecked() == checked);
    });
}

TEST_CASE("NestedTypedCall.anUnwindingStackRefusesACallBack", "[typed-host]")
{
    // P12 D13, a row of the lane's admission: inside drive's host call, a fiber runs down(3), its calls back
    // three deep, until down(0) suspends it. Its stack is then marked unwinding, as that of a component
    // thread's fiber resumed to end its frames is (Store::resumeFiber()), and resumed on the same thread,
    // within the same guest call: pause returns a trap, which every host passes on, but only after calling
    // id(1) back on the unwinding stack. The lane refuses each of those calls back, and the checked path
    // takes them: the fiber ends as with a context callable calling back through its HostContext, the oracle.
    isoline::fiber::testing::requireFiberBackends();
    auto const row = compiledRow();
    struct Ended
    {
        std::optional<std::expected<uint32_t, CallError>> onFiber; ///< How the fiber's down(3) ended.
        std::vector<uint32_t> notes;          ///< Each host's call back of id(1), as noteOf() records it.
        uint64_t checked = 0;                 ///< The calls back the lane refused while the fiber ran.
        uint64_t nestedInvocations = 0;       ///< Store::used(Limit::NestedInvocations) after the call.
        uint64_t stackValues = 0;             ///< Store::used(Limit::StackValues) after the call.
        std::vector<std::string_view> failed; ///< What went wrong in the hosts.
    };
    auto const run = [&](HostKind kind) {
        auto engine = Engine { isoline::api::testing::contract::configOf(StoreLimits {}, row) };
        auto const bytes = isoline::text::compileText(FiberGuest, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = engine.load(*bytes);
        REQUIRE(module.has_value());
        auto const allocator = engine.defaultMemoryAllocator();
        auto store = Store { engine, *allocator };
        auto stacks = isoline::fiber::testing::SystemFiberStacks {};
        auto driver =
            isoline::runtime::testing::FiberDriver { isoline::api::testing::runtimeOf(store), stacks };
        auto down = std::optional<TypedCall<uint32_t(uint32_t)>> {};
        auto id = std::optional<TypedCall<uint32_t(uint32_t)>> {};
        auto paused = false;
        auto ended = Ended {};
        auto const sum = [&](auto& context, uint32_t k) -> std::expected<uint32_t, Abrupt> {
            auto const nested = down->call(context, k - 1);
            auto const one = id->call(context, 1);
            if (driver.runsTheStore() && driver.context().isUnwinding())
                ended.notes.push_back(noteOf(one));
            if (!nested)
                return std::unexpected { nested.error() };
            return *nested + (one ? *one : 0);
        };
        auto imports = Imports {};
        auto const hType =
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
        if (kind == HostKind::Reentry)
            imports.define(
                "host",
                "h",
                hType,
                isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                    [&](ReentryContext& context, uint32_t k) noexcept { return sum(context, k); }));
        else
            imports.define("host",
                           "h",
                           hType,
                           isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                               [&](HostContext& context, uint32_t k) noexcept { return sum(context, k); }));
        imports.define(
            "host",
            "pause",
            FuncType {},
            isoline::api::makeHostFunction([&](HostContext&,
                                               std::span<Value const>,
                                               std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                if (!driver.runsTheStore())
                    return {};
                if (!paused)
                {
                    paused = true;
                    driver.suspend();
                }
                // An unwound fiber's host functions end its frames.
                if (driver.context().isUnwinding())
                    return std::unexpected { Abrupt { Trap { TrapCode::HostTrap, 1 } } };
                return {};
            }));
        auto const* target = static_cast<isoline::execution::TypedTarget const*>(nullptr);
        imports.define(
            "host",
            "drive",
            FuncType {},
            isoline::api::makeHostFunction([&](HostContext&,
                                               std::span<Value const>,
                                               std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                if (driver.start([&] { ended.onFiber = down->call(store, 3); })
                    != isoline::fiber::FiberState::Suspended)
                    ended.failed.emplace_back("the fiber did not suspend");
                auto const before = target->reentry->callsBackChecked();
                driver.context().markUnwinding();
                if (driver.resume() != isoline::fiber::FiberState::Finished)
                    ended.failed.emplace_back("the fiber did not finish");
                ended.checked = target->reentry->callsBackChecked() - before;
                return {};
            }));
        onSettledStack([&] {
            auto const instance = store.instantiate(*module, imports);
            REQUIRE(instance.has_value());
            down.emplace(*instance->typed<uint32_t(uint32_t)>("down"));
            id.emplace(*instance->typed<uint32_t(uint32_t)>("id"));
            auto const drive = instance->typed<uint32_t(uint32_t)>("drive");
            REQUIRE(drive.has_value());
            target = isoline::api::testing::RuntimeAccess::typedTargetOf(store, *instance->function("down"));
            REQUIRE(target != nullptr);
            // The lane readied by the store's first call back, on the thread's own stack.
            REQUIRE(down->call(store, 1) == std::expected<uint32_t, CallError> { 1U });
            CHECK(drive->call(store, 7) == std::expected<uint32_t, CallError> { 7U });
            CHECK(paused);
            ended.nestedInvocations = store.used(Limit::NestedInvocations);
            ended.stackValues = store.used(Limit::StackValues);
            // The store goes on, on the thread's own stack, through the lane.
            auto const checked = target->reentry->callsBackChecked();
            CHECK(down->call(store, 4) == std::expected<uint32_t, CallError> { 4U });
            if (kind == HostKind::Reentry)
                CHECK(target->reentry->callsBackChecked() == checked);
        });
        return ended;
    };
    auto const oracle = run(HostKind::Typed);
    auto const lane = run(HostKind::Reentry);
    CHECK(oracle.failed.empty());
    CHECK(lane.failed.empty());
    REQUIRE(oracle.onFiber.has_value());
    REQUIRE(lane.onFiber.has_value());
    CHECK(*oracle.onFiber
          == std::expected<uint32_t, CallError> { std::unexpected {
              CallError { .detail = Trap { TrapCode::HostTrap, 1 }, .refusedGrowth = {} } } });
    CHECK(*lane.onFiber == *oracle.onFiber);
    CHECK(oracle.notes == std::vector<uint32_t> { 1, 1, 1 });
    CHECK(lane.notes == oracle.notes);
    // Every call back on the unwinding stack, refused by the lane.
    CHECK(lane.checked == 3);
    CHECK(lane.nestedInvocations == 0);
    CHECK(lane.stackValues == 0);
    CHECK(oracle.nestedInvocations == 0);
    CHECK(oracle.stackValues == 0);
}

namespace
{

/// The table slots of PausingGuest: enough for a collection to poll twice in their walk, and to finish after
/// that.
constexpr auto PausingSlots = (2 * isoline::garbagecollection::CollectionPollItems) + 64;

/// A guest whose roots hold a table of PausingSlots slots, each naming one box (fill), and whose import h is
/// called by outer; collect calls pause, which interrupts the store and collects, and id returns its
/// argument.
[[nodiscard]] std::string pausingGuest()
{
    return std::format(R"((module
  (type $box (struct (field i32)))
  (import "host" "h" (func $h (param i32) (result i32)))
  (import "host" "pause" (func $pause))
  (table $roots {} anyref)
  (func (export "fill") (param i32) (result i32)
    (table.fill $roots (i32.const 0) (struct.new $box (local.get 0)) (i32.const {}))
    (local.get 0))
  (func (export "outer") (param i32) (result i32) (call $h (local.get 0)))
  (func (export "collect") (param i32) (result i32) (call $pause) (local.get 0))
  (func (export "id") (param i32) (result i32) (local.get 0)))
)",
                       PausingSlots,
                       PausingSlots);
}

} // namespace

TEST_CASE("NestedTypedCall.aCollectionPausedInACallBackCompletesThroughTheCheckedPath", "[typed-host]")
{
    // D11, D4's paused-collection row: h calls collect back, whose nested host function raises the interrupt
    // and collects. The collection pauses within the table's walk, the nested host's return polls it on and
    // pauses it again, and the call back traps Interrupted. h then calls id back: with the collection paused,
    // the lane refuses that call back, and the checked path completes the collection before any guest code
    // runs, polling (the interrupt, sticky, then ends the call back before id runs). Everything ends as with
    // a context callable calling back through its HostContext, the oracle.
    auto const row = compiledRow();
    isoline::api::testing::skipUnlessWithin(
        row, isoline::FeatureSet::none().with(isoline::Feature::GarbageCollection));
    auto engine = Engine { isoline::api::testing::contract::configOf(StoreLimits {}, row) };
    auto const bytes = isoline::text::compileText(pausingGuest(), isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    struct Ended
    {
        std::optional<CallError> error; ///< How outer(7) ended, if it failed.
        std::vector<uint32_t> notes;    ///< Each call back of outer(7), as noteOf() records it.
        std::vector<bool> paused;       ///< Whether a collection was paused after each.
        uint64_t checked = 0;           ///< The calls back of outer(7) the lane refused.
        uint64_t collections = 0;       ///< The collections the store completed by its end.
    };
    auto const run = [&](HostKind kind) {
        auto const allocator = engine.defaultMemoryAllocator();
        auto store = Store { engine, *allocator };
        auto& runtime = isoline::api::testing::runtimeOf(store);
        auto collect = std::optional<TypedCall<uint32_t(uint32_t)>> {};
        auto id = std::optional<TypedCall<uint32_t(uint32_t)>> {};
        auto ended = Ended {};
        // h(0) calls id back alone; h(k) collects in a call back, then calls id back.
        auto const script = [&](auto& context, uint32_t k) -> uint32_t {
            if (k == 0)
                return id->call(context, 0).value_or(1);
            auto const collected = collect->call(context, k);
            ended.notes.push_back(noteOf(collected));
            ended.paused.push_back(runtime.isCollectionPaused());
            auto const identity = id->call(context, k);
            ended.notes.push_back(noteOf(identity));
            ended.paused.push_back(runtime.isCollectionPaused());
            return k;
        };
        auto imports = Imports {};
        auto const type =
            FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
        if (kind == HostKind::Reentry)
            imports.define(
                "host",
                "h",
                type,
                isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                    [&](ReentryContext& context, uint32_t k) noexcept { return script(context, k); }));
        else
            imports.define(
                "host",
                "h",
                type,
                isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                    [&](HostContext& context, uint32_t k) noexcept { return script(context, k); }));
        imports.define(
            "host",
            "pause",
            FuncType {},
            isoline::api::makeHostFunction([&](HostContext&,
                                               std::span<Value const>,
                                               std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                store.interrupter()->interrupt();
                std::ignore = store.collect();
                return {};
            }));
        onSettledStack([&] {
            auto const instance = store.instantiate(*module, imports);
            REQUIRE(instance.has_value());
            collect.emplace(*instance->typed<uint32_t(uint32_t)>("collect"));
            id.emplace(*instance->typed<uint32_t(uint32_t)>("id"));
            auto const outer = instance->typed<uint32_t(uint32_t)>("outer");
            REQUIRE(outer.has_value());
            auto const fill = instance->typed<uint32_t(uint32_t)>("fill");
            REQUIRE(fill.has_value());
            REQUIRE(fill->call(store, 3) == std::expected<uint32_t, CallError> { 3U });
            // The lane readied by the store's first call back.
            REQUIRE(outer->call(store, 0) == std::expected<uint32_t, CallError> { 0U });
            auto const* const target =
                isoline::api::testing::RuntimeAccess::typedTargetOf(store, *instance->function("id"));
            REQUIRE(target != nullptr);
            auto const before = target->reentry->callsBackChecked();
            auto const result = outer->call(store, 7);
            if (!result)
                ended.error = result.error();
            ended.checked = target->reentry->callsBackChecked() - before;
            ended.collections = runtime.completedCollections();
        });
        return ended;
    };
    auto const oracle = run(HostKind::Typed);
    auto const lane = run(HostKind::Reentry);
    auto const interrupted = 1000 + static_cast<uint32_t>(TrapCode::Interrupted);
    // Not vacuous: the first call back left the collection paused, and the second completed it.
    CHECK(oracle.notes == std::vector { interrupted, interrupted });
    CHECK(oracle.paused == std::vector { true, false });
    REQUIRE(oracle.error.has_value());
    CHECK(trapOf(oracle.error) == TrapCode::Interrupted);
    CHECK(lane.notes == oracle.notes);
    CHECK(lane.paused == oracle.paused);
    CHECK(lane.error == oracle.error);
    CHECK(lane.collections == oracle.collections);
    // The call back made with the collection paused, refused by the lane.
    CHECK(lane.checked == 1);
}

namespace
{

/// A guest with object types whose import f a host calls back through: make returns a new struct, raise
/// throws, so that the host takes a handle of the struct, or holds the exception pinned, for its call.
constexpr auto RootScopeGuest = std::string_view { R"((module
  (type $s (struct (field i32)))
  (import "host" "f" (func $f (param i32) (result i32)))
  (tag $e)
  (func (export "make") (param i32) (result (ref null $s)) (struct.new $s (local.get 0)))
  (func (export "raise") (param i32) (result i32) (throw $e))
  (func (export "once") (param i32) (result i32) (call $f (local.get 0))))
)" };

/// What a calling-back host call of RootScopeGuest left behind.
struct HandlesLeft
{
    std::optional<uint32_t> value; ///< What once returned.
    uint64_t heldHostRoots = 0;    ///< The host's root slots still held after it (HostRootTable::used()).
    uint64_t collections = 0;      ///< The collections the store completed.
};

/// Calls RootScopeGuest's once(5) on the compiled engine under @p collector, its import made @p kind's way (a
/// context callable or a re-entry one), which calls the guest's @p target (make or raise) back through its
/// context and swallows how that ended.
HandlesLeft callBackObjectGuest(EngineRow const& row,
                                HostKind kind,
                                std::string_view target,
                                std::unique_ptr<isoline::garbagecollection::ICollector> (*collector)())
{
    auto const engine = Engine { isoline::api::testing::contract::configOf(StoreLimits {}, row) };
    auto const allocator = engine.defaultMemoryAllocator();
    auto const store =
        isoline::api::testing::RuntimeAccess::storeWithCollector(engine, *allocator, collector);
    auto make = std::optional<TypedCall<isoline::api::Ref(uint32_t)>> {};
    auto raise = std::optional<TypedCall<uint32_t(uint32_t)>> {};
    auto const body = [&](auto& context, uint32_t value) {
        if (target == "make")
            std::ignore = make->call(context, value);
        else
            std::ignore = raise->call(context, value);
        return value;
    };
    auto imports = Imports {};
    auto const type = FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };
    if (kind == HostKind::Reentry)
        imports.define(
            "host",
            "f",
            type,
            isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                [&](ReentryContext& context, uint32_t value) noexcept { return body(context, value); }));
    else
        imports.define(
            "host",
            "f",
            type,
            isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                [&](HostContext& context, uint32_t value) noexcept { return body(context, value); }));
    auto called = HandlesLeft {};
    onSettledStack([&] {
        auto const bytes = isoline::text::compileText(RootScopeGuest, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto const module = engine.load(*bytes);
        REQUIRE(module.has_value());
        auto const instance = store->instantiate(*module, imports);
        REQUIRE(instance.has_value());
        make.emplace(*instance->typed<isoline::api::Ref(uint32_t)>("make"));
        raise.emplace(*instance->typed<uint32_t(uint32_t)>("raise"));
        auto const once = instance->typed<uint32_t(uint32_t)>("once");
        REQUIRE(once.has_value());
        // Twice: the second call back of raise takes the lane, readied by the first.
        for ([[maybe_unused]] auto const round: { 1, 2 })
        {
            auto const result = once->call(*store, 5);
            called.value = result ? std::optional { *result } : std::nullopt;
        }
        auto const& runtime = isoline::api::testing::runtimeOf(*store);
        called.heldHostRoots = runtime.hostRoots().used();
        called.collections = runtime.completedCollections();
    });
    return called;
}

} // namespace

TEST_CASE("NestedTypedCall.aCallBacksHandlesEndWithTheCall", "[typed-host]")
{
    // Findings D and E of tests/fuzz/campaigns/p20b.json, repeated through a re-entry callable's call back:
    // the handle of the struct make returns (a reference result, so the checked path's call back), and the
    // exception raise throws (pinned for the callable's call), are released when the call returns, not kept
    // for the store's life, under the copying collector and the stress one, as a context callable's
    // (TypedHostContext.reentryHandlesEndWithTheCall).
    using CollectorFactory = std::unique_ptr<isoline::garbagecollection::ICollector> (*)();
    auto const row = compiledRow();
    isoline::api::testing::skipUnlessWithin(
        row, isoline::FeatureSet::none().with(isoline::Feature::GarbageCollection));
    auto const target = GENERATE(std::string_view { "make" }, std::string_view { "raise" });
    auto const stress = GENERATE(true, false);
    CAPTURE(target, stress);
    auto const collector = stress
                               ? CollectorFactory { isoline::garbagecollection::testing::makeStressCollector }
                               : isoline::garbagecollection::CollectorTable
                                     [std::to_underlying(isoline::garbagecollection::CollectorKind::Copying)]
                                         .factory;
    auto const oracle = callBackObjectGuest(row, HostKind::Typed, target, collector);
    auto const lane = callBackObjectGuest(row, HostKind::Reentry, target, collector);
    CHECK(oracle.value == 5U);
    CHECK(oracle.heldHostRoots == 0);
    CHECK(lane.value == 5U);
    CHECK(lane.heldHostRoots == 0);
    if (stress)
    {
        CHECK(oracle.collections != 0);
        CHECK(lane.collections != 0);
    }
}
