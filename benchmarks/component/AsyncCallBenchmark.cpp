// SPDX-License-Identifier: Apache-2.0
//
// The async call benchmark's runs (P12 D20). One store per run, one guest of three exports; each scenario
// calls its export as AsyncScenarios says, the host import resolving in its start, so that a call never
// waits and what differs between the scenarios is the shape of the call alone. AsyncRunConfig makes the
// "at once" probe refuse, for the tests that pin it.

#include "AsyncCallBenchmark.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <new>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "GuestRun.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/binary/Encoder.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/testing/StagedFeatures.hpp>
#include <isoline/component/text/ComponentReader.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/SExpression.hpp>
#include <isoline/text/TextError.hpp>

namespace isoline::benchmarks::component
{

namespace
{
    namespace componentApi = ::isoline::component::api;
    namespace values = ::isoline::component::canonical;

    using componentApi::ComponentFunction;
    using componentApi::ComponentInstance;
    using componentApi::ComponentStore;

    /// The features the guest is loaded with: WASI 0.3's, whose `async` P12 still stages, admitted to
    /// validation as the tests admit it. Task 10 marks the async half Implemented, and the admission goes.
    [[nodiscard]] isoline::component::ComponentFeatureSet guestFeatures() noexcept
    {
        return isoline::component::testing::admittingStaged(
            isoline::component::ComponentFeatureSet::wasi03());
    }

    /// What @p engine is built with: for the compiled engine, this host's CPU features and the proposals its
    /// compiler compiles (configuredForEngine()); the interpreters' defaults otherwise.
    [[nodiscard]] isoline::api::EngineConfig engineConfigOf(isoline::api::ExecutionEngine engine)
    {
        return configuredForEngine(isoline::api::EngineConfig { .engine = engine },
                                   isoline::api::HostCpuFeatureProbe {}.features());
    }

    /// The failure a host body reports when it has no memory to settle its call with.
    [[nodiscard]] isoline::api::HostFailure embedderFailure() noexcept
    {
        return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                           .code = 1,
                                           .mismatch = std::nullopt };
    }

    /// The async export's body, and its callback's, per AsyncGuestShape.
    struct GuestShapeRow
    {
        AsyncGuestShape shape; ///< The shape.
        std::string_view body; ///< The export: what it does after adding, and its code (0 exits, 1 yields).
        std::string_view callback; ///< The callback: what it does when the loop resumes the export.
    };

    /// Every AsyncGuestShape, in enumerator order.
    constexpr auto GuestShapes = std::to_array<GuestShapeRow>({
        { .shape = AsyncGuestShape::ReturnsAtOnce,
          .body =
              "(call $return (call $add (i32.add (local.get 0) (i32.const {added}))))\n      (i32.const 0)",
          .callback = "(unreachable)" },
        { .shape = AsyncGuestShape::YieldsOnce,
          .body = "(drop (call $add (i32.add (local.get 0) (i32.const {added}))))\n      (i32.const 1)",
          .callback = "(call $return (global.get $total))\n      (i32.const 0)" },
    });

    /// The guest every scenario calls, as component text, with the constant it adds and the async export's
    /// shape taken from the data: a running total in a core global; `sync` (sync-typed) adds its argument
    /// plus AsyncCallAdded to it and returns it; `async` (async-typed, lifted with a callback) does the same
    /// and returns it through `task.return`; `relay` (sync-typed) passes its argument to the async host
    /// import `host`, lowered synchronously, which resolves with it plus AsyncCallAdded, and adds that to the
    /// total.
    /// @param shape What `async` does.
    /// @return The text.
    [[nodiscard]] std::string guestText(AsyncGuestShape shape)
    {
        auto const& row = GuestShapes.at(static_cast<std::size_t>(shape));
        auto const fill = [](std::string text) {
            constexpr auto Token = std::string_view { "{added}" };
            for (auto at = text.find(Token); at != std::string::npos; at = text.find(Token, at))
                text.replace(at, Token.size(), std::to_string(AsyncCallAdded));
            return text;
        };
        return std::format(R"((component
  (import "host" (func $host async (param "x" u32) (result u32)))
  (core func $host (canon lower (func $host)))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "host" (func $host (param i32) (result i32)))
    (import "" "return" (func $return (param i32)))
    (global $total (mut i32) (i32.const 0))
    (func $add (param i32) (result i32)
      (global.set $total (i32.add (global.get $total) (local.get 0)))
      (global.get $total))
    (func (export "sync") (param i32) (result i32) (call $add (i32.add (local.get 0) (i32.const {0}))))
    (func (export "async") (param i32) (result i32)
      {1})
    (func (export "async-cb") (param i32 i32 i32) (result i32)
      {2})
    (func (export "relay") (param i32) (result i32) (call $add (call $host (local.get 0)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "host" (func $host))
    (export "return" (func $return))))))
  (func (export "sync") (param "x" u32) (result u32) (canon lift (core func $i "sync")))
  (func (export "async") async (param "x" u32) (result u32)
    (canon lift (core func $i "async") async (callback (core func $i "async-cb"))))
  (func (export "relay") (param "x" u32) (result u32) (canon lift (core func $i "relay"))))
)",
                           AsyncCallAdded,
                           fill(std::string { row.body }),
                           fill(std::string { row.callback }));
    }

    /// The guest of @p shape as a component binary.
    /// @param shape What its async export does.
    /// @return Its bytes; or where the text is unreadable.
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> guestBytes(AsyncGuestShape shape)
    {
        auto const text = guestText(shape);
        auto const tree = isoline::text::parseSExpressions(text, {});
        if (!tree)
            return std::unexpected { std::format("the guest's text is unreadable: {}",
                                                 isoline::text::specMessage(tree.error())) };
        auto const reader = isoline::component::text::ComponentReader {
            {}, isoline::component::ComponentLimits {}, guestFeatures()
        };
        auto const pool = reader.read(*tree, tree->firstTopLevel());
        if (!pool)
            return std::unexpected { std::format("the guest is not a component: {}",
                                                 isoline::text::specMessage(pool.error())) };
        return isoline::component::binary::encodeComponent(*pool);
    }

    /// Why a load failed, as text: a validation error's message, or the kind of refusal.
    [[nodiscard]] std::string loadFailureOf(componentApi::ComponentLoadError const& error)
    {
        if (auto const* invalid = std::get_if<isoline::component::validate::ValidationError>(&error))
            return std::format("the guest did not validate: {}",
                               isoline::component::validate::specMessage(*invalid));
        return std::format("the guest did not load (refusal {})", error.index());
    }

    /// Settles @p completion with @p x plus AsyncCallAdded, in the host function's start.
    /// @return Nothing; or the host's failure when it had no memory to settle with.
    [[nodiscard]] std::expected<void, isoline::api::HostFailure> settleAtOnce(
        uint32_t x, componentApi::typed::TypedCompletion<uint32_t> const& completion) noexcept
    {
        try
        {
            completion.resolve(x + AsyncCallAdded);
            return {};
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { embedderFailure() };
        }
    }

    /// The turns of the store's loop that ran work a probing host function deferred.
    using TurnsRun = std::atomic<uint32_t>;

    /// Defines the guest's import `host`, an async u32(u32) that resolves with its argument plus
    /// AsyncCallAdded: in its start (HostSettles::AtOnce), or in work deferred to the store's loop
    /// (HostSettles::AtNextTurn). With @p turns, it also defers a piece of work that counts into it when the
    /// store's loop runs it. A call whose guest never waited for the host leaves that work for a later turn,
    /// one whose guest waited has run it by the time it returns: the probe's observable of "no turn was
    /// needed". The measured runs' host (AtOnce, no @p turns) is settleAtOnce() alone; the probing one
    /// differs by the deferred marker only.
    /// @param linker The linker.
    /// @param settles When the host settles.
    /// @param turns What the deferred work counts into; or null for a host that counts none.
    /// @return Nothing; or why the linker refused it.
    [[nodiscard]] std::expected<void, std::string> defineHost(componentApi::Linker& linker,
                                                              HostSettles settles,
                                                              TurnsRun* turns)
    {
        constexpr auto Names = std::to_array<std::string_view>({ "x" });
        auto const type = componentApi::typed::asyncFunctionType<uint32_t(uint32_t)>(linker, {}, Names);
        if (!type)
            return std::unexpected { std::string { "the host import's type was refused" } };
        auto body =
            turns == nullptr && settles == HostSettles::AtOnce
                ? componentApi::typed::makeTypedAsyncHostFunction<uint32_t(uint32_t)>(&settleAtOnce)
                : componentApi::typed::makeTypedAsyncHostFunction<uint32_t(uint32_t)>(
                      [turns,
                       settles](componentApi::HostComponentContext& context,
                                uint32_t x,
                                componentApi::typed::TypedCompletion<uint32_t> const& completion) noexcept
                          -> std::expected<void, isoline::api::HostFailure> {
                          try
                          {
                              auto const later = settles == HostSettles::AtNextTurn;
                              if (!context.deferToNextTurn(
                                      [turns, later, x, completion](
                                          componentApi::HostComponentContext&) noexcept
                                          -> std::expected<void, isoline::api::HostFailure> {
                                          if (turns != nullptr)
                                              turns->fetch_add(1);
                                          return later ? settleAtOnce(x, completion)
                                                       : std::expected<void, isoline::api::HostFailure> {};
                                      }))
                                  return std::unexpected { embedderFailure() };
                          }
                          catch (std::bad_alloc const&)
                          {
                              return std::unexpected { embedderFailure() };
                          }
                          if (settles == HostSettles::AtNextTurn)
                              return {};
                          return settleAtOnce(x, completion);
                      });
        if (auto defined = linker.defineAsyncFunction("host", *type, std::move(body)); !defined)
            return std::unexpected { std::string { "the host import was refused" } };
        return {};
    }

    /// The one u32 a call's results hold.
    /// @param results The results.
    /// @return It; or that the results are not one u32.
    [[nodiscard]] std::expected<uint32_t, std::string> resultOf(values::Values const& results)
    {
        if (results.rootCount() != 1)
            return std::unexpected { std::format("a call returned {} results, not one",
                                                 results.rootCount()) };
        return results.root(0).scalar<uint32_t>();
    }

    /// One call of @p function with @p args, made in one style; its result, or why it failed.
    using CallOnce = std::expected<uint32_t, std::string> (*)(ComponentStore& store,
                                                              ComponentInstance& instance,
                                                              ComponentFunction const& function,
                                                              values::Values const& args);

    /// AsyncCallStyle::Call: the call returns the results.
    [[nodiscard]] std::expected<uint32_t, std::string> callDirectly(ComponentStore& /*store*/,
                                                                    ComponentInstance& instance,
                                                                    ComponentFunction const& function,
                                                                    values::Values const& args)
    {
        auto const results = instance.call(function, args);
        if (!results)
            return std::unexpected { std::format("a call failed: {}", results.error().message()) };
        return resultOf(*results);
    }

    /// AsyncCallStyle::CallAsync: the call is started, its store's loop run until it resolved, and its
    /// results taken.
    [[nodiscard]] std::expected<uint32_t, std::string> callAsynchronously(ComponentStore& store,
                                                                          ComponentInstance& /*instance*/,
                                                                          ComponentFunction const& function,
                                                                          values::Values const& args)
    {
        auto pending = store.callAsync(function, args);
        if (!pending)
            return std::unexpected { std::format("a call was not started: {}", pending.error().message()) };
        if (pending->state() != componentApi::PendingState::Returned)
            return std::unexpected { std::string {
                "a call did not return at once: callAsync() left it running" } };
        auto const outcome = store.runUntil(*pending);
        if (!outcome)
            return std::unexpected { std::format("a call's loop failed: {}", outcome.error().message()) };
        if (*outcome != componentApi::RunOutcome::Done)
            return std::unexpected { std::string { "a call did not resolve" } };
        auto const results = pending->takeResults();
        if (!results)
            return std::unexpected { std::format("a call's results were not taken: {}",
                                                 results.error().message()) };
        return resultOf(*results);
    }

    /// The check that "at once" is true, on a call nothing counts: @p function started with callAsync() must
    /// have returned when callAsync() did, with no turn of the store's loop run on the way (@p turns, the
    /// work its probing host function deferred, has not run yet), and the loop must have nothing left but
    /// that work. A call that suspends, even to resume on the next turn, fails it: its cost would be a
    /// suspension's, not the call's.
    ///
    /// It starts every scenario's export with callAsync(), though three scenarios are measured through
    /// call(). That is enough: both go through the same lifted entry and the same sync lower of the import,
    /// and a suspension in either shows in callAsync() as a call left Running or a turn run, which is what
    /// the probe watches for. What it does not prove is the measured call()'s own bookkeeping, which has no
    /// suspension to hide.
    /// @return Nothing; or what the call did instead.
    [[nodiscard]] std::expected<void, std::string> requireAtOnce(ComponentStore& store,
                                                                 ComponentFunction const& function,
                                                                 values::Values const& args,
                                                                 TurnsRun const& turns)
    {
        auto pending = store.callAsync(function, args);
        if (!pending)
            return std::unexpected { std::format("the probe call was not started: {}",
                                                 pending.error().message()) };
        if (pending->state() != componentApi::PendingState::Returned)
            return std::unexpected { std::string {
                "the probe call did not return at once: callAsync() left it running" } };
        if (turns.load() != 0)
            return std::unexpected { std::string {
                "the probe call needed a turn of the store's loop: its host function's work ran before it "
                "returned" } };
        auto const results = pending->takeResults();
        if (!results)
            return std::unexpected { std::format("the probe call's results were not taken: {}",
                                                 results.error().message()) };
        // The work the host function deferred runs now; then nothing is left.
        if (auto const drained = store.tick(); !drained)
            return std::unexpected { std::format("the probe call's turn failed: {}",
                                                 drained.error().message()) };
        auto const last = store.tick();
        if (!last || *last != componentApi::TickResult::Idle)
            return std::unexpected { std::string { "the probe call left work for the store's loop" } };
        return {};
    }

    /// One row of CallStyles: a style and how a call is made in it.
    struct CallStyleRow
    {
        AsyncCallStyle style; ///< The style.
        CallOnce call;        ///< One call in it.
    };

    /// Every AsyncCallStyle, in enumerator order.
    constexpr auto CallStyles = std::to_array<CallStyleRow>({
        { .style = AsyncCallStyle::Call, .call = &callDirectly },
        { .style = AsyncCallStyle::CallAsync, .call = &callAsynchronously },
    });

    /// The row of @p scenario.
    [[nodiscard]] constexpr AsyncScenarioRow const& rowOf(AsyncScenario scenario) noexcept
    {
        return AsyncScenarios.at(static_cast<std::size_t>(scenario));
    }

    /// Instantiates @p component in @p store and calls @p body with the scenario's export of the instance and
    /// the arguments to call it with: a fresh instance has a running total of nothing.
    /// @return What @p body returned; or the step that failed, described.
    template <typename Body>
    [[nodiscard]] auto withCallee(ComponentStore& store,
                                  componentApi::Component const& component,
                                  componentApi::Linker const& linker,
                                  AsyncScenarioRow const& row,
                                  Body&& body)
        -> std::invoke_result_t<Body, ComponentInstance&, ComponentFunction const&, values::Values const&>
    {
        auto instance = store.instantiate(component, linker);
        if (!instance)
            return std::unexpected { std::string { "the guest did not instantiate" } };
        auto const found = instance->function(row.exportName);
        if (!found || !found->has_value())
            return std::unexpected { std::format("the guest exports no function {}", row.exportName) };
        auto const& function = **found;
        auto builder = instance->argumentsFor(function);
        if (!builder)
            return std::unexpected { std::format(
                "no arguments for {}: {}", row.exportName, builder.error().message()) };
        builder->scalar(AsyncCallArgument);
        auto const args = builder->finish();
        if (!args)
            return std::unexpected { std::format("the arguments of {} were refused", row.exportName) };
        return std::forward<Body>(body)(*instance, function, *args);
    }

    /// @p iterations calls of @p function, each made with @p call.
    /// @return The sum of what they returned; or the first failure.
    [[nodiscard]] std::expected<uint64_t, std::string> callAll(ComponentStore& store,
                                                               ComponentInstance& instance,
                                                               ComponentFunction const& function,
                                                               values::Values const& args,
                                                               CallOnce call,
                                                               uint32_t iterations)
    {
        auto checksum = uint64_t { 0 };
        for ([[maybe_unused]] auto const _: std::views::iota(uint32_t { 0 }, iterations))
        {
            auto const returned = call(store, instance, function, args);
            if (!returned)
                return std::unexpected { returned.error() };
            checksum += *returned;
        }
        return checksum;
    }

    // Each table is indexed by its enumerator: its rows are in enumerator order.
    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, AsyncScenarios.size()),
                                      [](std::size_t index) {
                                          return static_cast<std::size_t>(AsyncScenarios.at(index).scenario)
                                                 == index;
                                      }));
    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, CallStyles.size()),
                                      [](std::size_t index) {
                                          return static_cast<std::size_t>(CallStyles.at(index).style)
                                                 == index;
                                      }));
} // namespace

std::expected<uint64_t, std::string> runAsyncScenario(AsyncScenario scenario,
                                                      isoline::api::ExecutionEngine engine,
                                                      uint32_t iterations,
                                                      AsyncRunConfig runConfig)
{
    auto const& row = rowOf(scenario);
    auto const bytes = guestBytes(runConfig.guestShape);
    if (!bytes)
        return std::unexpected { bytes.error() };
    auto const runtimeEngine = isoline::api::Engine { engineConfigOf(engine) };
    auto const config = componentApi::ComponentConfig { .features = guestFeatures() };
    auto loader = componentApi::EngineCoreModuleLoader { runtimeEngine };
    auto validator = componentApi::EngineCoreModuleValidator { runtimeEngine };
    auto const component = componentApi::Component::load(runtimeEngine, *bytes, config, loader, validator);
    if (!component)
        return std::unexpected { loadFailureOf(component.error()) };
    auto linker = componentApi::Linker { componentApi::ComponentConfig {} };
    if (auto defined = defineHost(linker, runConfig.hostSettles, nullptr); !defined)
        return std::unexpected { defined.error() };
    auto turns = TurnsRun { 0 };
    auto probingLinker = componentApi::Linker { componentApi::ComponentConfig {} };
    if (auto defined = defineHost(probingLinker, runConfig.hostSettles, &turns); !defined)
        return std::unexpected { defined.error() };
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = ComponentStore { runtimeEngine, allocator, componentApi::ComponentConfig {} };
    // One instance for the probe and one for the calls: each has its own running total.
    auto const probed =
        withCallee(store, *component, probingLinker, row, [&](auto&, auto const& function, auto const& args) {
            return requireAtOnce(store, function, args, turns);
        });
    if (!probed)
        return std::unexpected { probed.error() };
    auto const call = CallStyles.at(static_cast<std::size_t>(row.style)).call;
    return withCallee(
        store, *component, linker, row, [&](auto& instance, auto const& function, auto const& args) {
            return callAll(store, instance, function, args, call, iterations);
        });
}

} // namespace isoline::benchmarks::component
