// SPDX-License-Identifier: Apache-2.0
// `serve`'s resource bounds (P14b D9, Task 16): serve's limits, a store's worst case under them, and
// admission by the concurrency cap, the memory budget and a bounded queue.
#include <core/async/Task.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/cli/EngineChoice.hpp>
#include <isoline/cli/ServeBounds.hpp>
#include <isoline/cli/testing/ToolWorld.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/ListBlocks.hpp>
#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/wasi/WasiLimits.hpp>

using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::cli::AdmissionBounds;
using isoline::cli::AdmissionSlot;
using isoline::cli::applyServeLimits;
using isoline::cli::ExceptionUse;
using isoline::cli::GcHeapUse;
using isoline::cli::GuestUse;
using isoline::cli::ServeAdmission;
using isoline::cli::worstCaseStoreBytes;
using namespace std::chrono_literals;

namespace
{

constexpr auto MiB = uint64_t { 1 } << 20;

/// Whether a request was admitted.
enum class Admission : uint8_t
{
    Waiting = 0, ///< Not decided yet.
    Refused,     ///< It got no slot.
    Admitted,    ///< It got one, which it may have given back since.
};

/// A request that asks for a slot.
struct Request
{
    Admission admission = Admission::Waiting;
    std::optional<AdmissionSlot> slot {}; ///< Its slot, while it holds one.
};

/// Admits @p request into @p admission.
[[nodiscard]] core::async::Task<void> admitInto(ServeAdmission* admission, Request* request)
{
    auto slot = co_await admission->admit();
    request->admission = slot ? Admission::Admitted : Admission::Refused;
    if (slot)
        request->slot.emplace(std::move(*slot));
}

/// Turns @p loop for @p duration.
void turn(core::net::EventLoop& loop, std::chrono::milliseconds duration)
{
    auto const pause = [](core::net::EventLoop* on,
                          std::chrono::milliseconds length) -> core::async::Task<void> {
        co_await on->delay(length);
    };
    REQUIRE(core::net::testing::blockOnWithin(loop, pause(&loop, duration), duration + 2s));
}

} // namespace

TEST_CASE("ServeBounds.limitsAreLowered")
{
    // A component may declare 4 GiB of memory; under serve's cap it counts as the cap.
    auto component = isoline::component::ComponentLimits {};
    auto store = isoline::runtime::StoreLimits { .maxMemoryBytes = uint64_t { 4 } << 30 };
    auto wasi = isoline::wasi::WasiLimits {};
    applyServeLimits(component, store, wasi);
    CHECK(store.maxMemoryBytes == 64 * MiB);
    CHECK(store.maxTableElements == 1'000'000);
    CHECK(store.maxStackValues == 262'144);
    CHECK(component.maxThreads == 16);
    CHECK(component.maxFiberStackBytes == 64 * MiB);
    CHECK(store.maxGcHeapBytes == 64 * MiB);
    CHECK(store.maxExceptionValues == 65'536);
    CHECK(component.maxLiveValueBytes == 16 * MiB);
    CHECK(component.maxHandles == 16'384);
    CHECK(component.maxComponentInstances == 1'000);
    CHECK(store.maxInstanceBytes == 64 * MiB);
    CHECK(wasi.maxStreamHostBytes == MiB);
    CHECK(wasi.maxOutputBacklog == 65'536);

    // A limit already lower stays.
    auto small = isoline::component::ComponentLimits { .maxThreads = 4 };
    auto smallStore = isoline::runtime::StoreLimits { .maxStackValues = 1'000, .maxMemoryBytes = 8 * MiB };
    auto smallWasi = isoline::wasi::WasiLimits { .maxStreamHostBytes = 65'536 };
    applyServeLimits(small, smallStore, smallWasi);
    CHECK(small.maxThreads == 4);
    CHECK(smallWasi.maxStreamHostBytes == 65'536);
    CHECK(smallStore.maxMemoryBytes == 8 * MiB);
    CHECK(smallStore.maxStackValues == 1'000);
}

namespace
{

/// The configuration `isoline serve --engine @p engine --mode @p mode` runs a service on, whose stores have
/// @p store's limits.
[[nodiscard]] EngineConfig servedConfig(std::string_view engine,
                                        std::string_view mode,
                                        isoline::runtime::StoreLimits const& store)
{
    auto world = isoline::cli::testing::ToolWorld {};
    auto arguments = isoline::cli::VerbArguments { .input = "service.wat", .options = {}, .trailing = {} };
    arguments.options[static_cast<std::size_t>(isoline::cli::VerbOption::Engine)] = engine;
    arguments.options[static_cast<std::size_t>(isoline::cli::VerbOption::Mode)] = mode;
    auto choice = isoline::cli::engineConfigFrom(
        arguments, isoline::cli::FeatureChoice::All, isoline::text::TextLimits {}, world.environment, store);
    REQUIRE(choice.has_value());
    return std::move(choice->config);
}

} // namespace

// The deterministic mode's native stack covers the stack values the store is held to, not the default's: the
// limit is applied before the stack is sized.
TEST_CASE("ServeBounds.deterministicStackCoversServesLimit")
{
    auto const rule = isoline::api::hostFrameRule();
    if (!rule)
        SKIP("no compiled engine on this host");
    auto component = isoline::component::ComponentLimits {};
    auto store = isoline::runtime::StoreLimits {};
    auto wasi = isoline::wasi::WasiLimits {};
    applyServeLimits(component, store, wasi);
    auto const config = servedConfig("compiled", "deterministic", store);
    CHECK(config.store.maxStackValues == store.maxStackValues);
    CHECK(config.nativeStackBytes
          == isoline::api::requiredNativeStack(*rule, store, isoline::api::WideValues::No));
    CHECK(config.nativeStackBytes
          < isoline::api::requiredNativeStack(*rule, {}, isoline::api::WideValues::No) / 4);
}

namespace
{

/// The native stack each fiber of a compiled store has in ServeBounds.worstCaseByEngineAndMode.
constexpr auto GuestStackBytes = 30 * MiB;

/// What the calls of a store of 16 fibers take on @p engine under serve's limits, @p invocations in progress.
[[nodiscard]] uint64_t frameBytesOf(ExecutionEngine engine, uint64_t invocations)
{
    switch (engine)
    {
        case ExecutionEngine::Compiled: break;
        case ExecutionEngine::Interpreter:
            return isoline::interpreter::heapBytesBound({ .maxStackValues = 262'144,
                                                          .maxCallDepth = 10'000,
                                                          .invocations = invocations,
                                                          .resultsPerInvocation = 1 });
        case ExecutionEngine::Reference:
            return isoline::reference::heapBytesBound(
                { .maxStackValues = 262'144, .maxCallDepth = 10'000, .invocations = invocations });
    }
    return 16 * GuestStackBytes;
}

} // namespace

// Every part of the count, by engine and mode: a compiled store's fibers count their native stacks whole, an
// interpreter's the heap its invocations hold instead.
TEST_CASE("ServeBounds.worstCaseByEngineAndMode")
{
    for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
        for (auto const engine:
             { ExecutionEngine::Reference, ExecutionEngine::Interpreter, ExecutionEngine::Compiled })
        {
            CAPTURE(std::to_underlying(engine), std::to_underlying(mode));
            auto component = isoline::component::ComponentLimits {};
            auto config =
                EngineConfig { .engine = engine, .mode = mode, .nativeStackBytes = GuestStackBytes };
            auto wasi = isoline::wasi::WasiLimits {};
            applyServeLimits(component, config.store, wasi);
            auto const nesting = isoline::runtime::fittedNesting(mode,
                                                                 component.fiberHostReserveBytes,
                                                                 component.maxNestedCalls,
                                                                 config.store.maxNestedInvocations,
                                                                 isoline::runtime::buildHopCost());
            auto const invocations = (16 * uint64_t { nesting.nesting }) + component.maxNestedCalls;
            auto const frames = frameBytesOf(engine, invocations);
            auto const tables = uint64_t { 1'000'000 } * sizeof(isoline::runtime::RefSlot);
            auto const handles = isoline::component::runtime::handleTableBytesBound(16'384, 1'000)
                                 + (16'384 * isoline::component::runtime::UnchargedWaitableBytes);
            // What a store of any component takes, whatever the engine.
            auto const queue = 3 * isoline::runtime::listBlockBytes<std::vector<std::byte>>();
            auto const output = 2 * ((2 * uint64_t { 65'536 + 4'096 }) + queue);
            auto const lists = isoline::component::runtime::ComponentStore::listSlackBytesBound();
            auto const fixed = (64 * MiB) + tables + (16 * MiB) + handles + (4 * MiB) + MiB + output + lists;
            CHECK(worstCaseStoreBytes(component, config, wasi, {})
                  == fixed + (16 * nesting.hostBytes) + frames);

            // The stacks' budget is charged each fiber's host reserve: it holds eight of 8 MiB.
            component.fiberHostReserveBytes = 8 * MiB;
            config.engine = ExecutionEngine::Compiled;
            CHECK(worstCaseStoreBytes(component, config, wasi, {})
                  == fixed + (8 * (GuestStackBytes + (8 * MiB))));
        }
}

namespace
{

/// What the core modules @p texts make a store hold.
[[nodiscard]] GuestUse useOf(std::initializer_list<std::string_view> texts)
{
    auto const engine = isoline::api::Engine { EngineConfig {} };
    auto modules = std::vector<isoline::api::Module> {};
    for (auto const text: texts)
    {
        auto const bytes = isoline::text::compileText(text, {});
        REQUIRE(bytes.has_value());
        auto module = engine.load(*bytes);
        REQUIRE(module.has_value());
        modules.push_back(*module);
    }
    return isoline::cli::guestUseOf(modules);
}

} // namespace

// A component pays for the GC heap and for exceptions only where one of its modules can use them.
TEST_CASE("ServeBounds.aComponentPaysForWhatItsModulesUse")
{
    constexpr auto Plain = std::string_view { "(module (type (func)) (memory 1) (table 1 externref))" };
    struct Row
    {
        std::string_view module;
        GcHeapUse gcHeap;
        ExceptionUse exceptions;
    };
    auto component = isoline::component::ComponentLimits {};
    auto config = EngineConfig {};
    auto wasi = isoline::wasi::WasiLimits {};
    applyServeLimits(component, config.store, wasi);
    auto const counted = [&](GuestUse use) {
        return worstCaseStoreBytes(component, config, wasi, use);
    };
    for (auto const& row:
         { Row { Plain, GcHeapUse::None, ExceptionUse::None },
           Row { "(module (type (struct)))", GcHeapUse::Allocates, ExceptionUse::None },
           Row { "(module (type (array i8)))", GcHeapUse::Allocates, ExceptionUse::None },
           Row { "(module (tag))", GcHeapUse::None, ExceptionUse::Throws },
           Row { R"((module (import "" "t" (tag))))", GcHeapUse::None, ExceptionUse::Throws } })
    {
        CAPTURE(row.module);
        auto const use = useOf({ Plain, row.module });
        CHECK(use.gcHeap == row.gcHeap);
        CHECK(use.exceptions == row.exceptions);
        CHECK(counted(use) - counted({})
              == (row.gcHeap == GcHeapUse::Allocates ? 64 * MiB : 0)
                     + (row.exceptions == ExceptionUse::Throws
                            ? isoline::runtime::Store::exceptionBytesBound(config.store)
                            : 0));
    }
    // Nothing of its instances is known from its modules; what a store measured is counted as it is.
    CHECK(useOf({ Plain }).instanceBytes == 0);
    CHECK(counted(GuestUse { .instanceBytes = 12'345 }) - counted({}) == 12'345);
}

// The requests the default budget of 4 GiB holds at once: a floor, since a build's frames decide how far
// invocations nest on a fiber, and the standard library how large a value of the reference interpreter is.
TEST_CASE("ServeBounds.defaultBudgetAdmits")
{
    struct Row
    {
        std::string_view engine;
        std::string_view mode;
        uint32_t admitted;
    };
    auto loop = core::net::PlatformLoop {};
    for (auto const& row: { Row { "interpreter", "production", 18 },
                            Row { "interpreter", "deterministic", 16 },
                            Row { "reference", "production", 16 },
                            Row { "compiled", "production", 28 },
                            Row { "compiled", "deterministic", 8 } })
    {
        if (row.engine == "compiled" && !isoline::execution::hostRunsCompiledCode())
            continue;
        CAPTURE(row.engine, row.mode);
        auto component = isoline::component::ComponentLimits {};
        auto store = isoline::runtime::StoreLimits {};
        auto wasi = isoline::wasi::WasiLimits {};
        applyServeLimits(component, store, wasi);
        auto const counted =
            worstCaseStoreBytes(component, servedConfig(row.engine, row.mode, store), wasi, {});
        CAPTURE(counted);
        CHECK(ServeAdmission { loop, AdmissionBounds { .perStoreBytes = counted } }.slots() >= row.admitted);
    }
}

TEST_CASE("ServeBounds.queueThen503")
{
    auto loop = core::net::PlatformLoop {};
    auto admission = ServeAdmission { loop,
                                      AdmissionBounds { .maxConcurrent = 1,
                                                        .maxQueued = 1,
                                                        .memoryBudget = 1024 * MiB,
                                                        .perStoreBytes = MiB,
                                                        .maxWait = 1s } };
    auto first = Request {};
    auto second = Request {};
    auto third = Request {};
    loop.spawn(admitInto(&admission, &first));
    loop.spawn(admitInto(&admission, &second));
    loop.spawn(admitInto(&admission, &third));
    turn(loop, 20ms);
    CHECK(first.admission == Admission::Admitted);
    CHECK(second.admission == Admission::Waiting);
    CHECK(third.admission == Admission::Refused);
    CHECK(admission.live() == 1);
    CHECK(admission.queued() == 1);
    first.slot.reset();
    turn(loop, 20ms);
    CHECK(second.admission == Admission::Admitted);
    CHECK(admission.live() == 1);
    CHECK(admission.queued() == 0);
}

TEST_CASE("ServeBounds.queueWaitBounded")
{
    auto loop = core::net::PlatformLoop {};
    auto admission = ServeAdmission {
        loop, AdmissionBounds { .maxConcurrent = 1, .maxQueued = 4, .perStoreBytes = MiB, .maxWait = 50ms }
    };
    auto first = Request {};
    auto waiting = Request {};
    loop.spawn(admitInto(&admission, &first));
    loop.spawn(admitInto(&admission, &waiting));
    turn(loop, 200ms);
    CHECK(first.admission == Admission::Admitted);
    CHECK(waiting.admission == Admission::Refused);
    CHECK(admission.queued() == 0);
}

// Until closeWithin()'s end the admission admits as before.
TEST_CASE("ServeBounds.admitsUntilItCloses")
{
    auto loop = core::net::PlatformLoop {};
    auto admission = ServeAdmission {
        loop, AdmissionBounds { .maxConcurrent = 1, .maxQueued = 4, .perStoreBytes = MiB, .maxWait = 1h }
    };
    auto request = Request {};
    admission.closeWithin(1h);
    loop.spawn(admitInto(&admission, &request));
    turn(loop, 20ms);
    CHECK(request.admission == Admission::Admitted);
    CHECK(admission.live() == 1);
}

// Past closeWithin()'s end nobody is admitted, and nobody refused before close(): closed, the admission
// refuses who waits and who comes, and the slots held are all that is left of it.
TEST_CASE("ServeBounds.closedAdmitsNobody")
{
    auto loop = core::net::PlatformLoop {};
    auto admission = ServeAdmission {
        loop,
        AdmissionBounds {
            .maxConcurrent = 1, .maxQueued = 4, .memoryBudget = MiB, .perStoreBytes = MiB, .maxWait = 1h }
    };
    auto decided = std::vector<Request>(5);
    for (auto& slot: decided | std::views::take(3))
        loop.spawn(admitInto(&admission, &slot));
    turn(loop, 20ms);
    CHECK(admission.queued() == 2);
    admission.closeWithin(0ms);
    admission.closeWithin(1h); // The earlier end stands.
    // A slot that is free by then is nobody's.
    decided[0].slot.reset();
    loop.spawn(admitInto(&admission, &decided[3]));
    turn(loop, 20ms);
    CHECK(admission.live() == 0);
    CHECK(admission.queued() == 3);
    CHECK(std::ranges::count(decided, Admission::Refused, &Request::admission) == 0);
    admission.close();
    loop.spawn(admitInto(&admission, &decided[4]));
    turn(loop, 20ms);
    CHECK(std::ranges::equal(decided,
                             std::array { Admission::Admitted,
                                          Admission::Refused,
                                          Admission::Refused,
                                          Admission::Refused,
                                          Admission::Refused },
                             {},
                             &Request::admission));
    CHECK(admission.live() == 0);
    CHECK(admission.queued() == 0);
}

// What an ended store left behind, a chunk whose reader stands still, holds no slot and hides from live(),
// which the drain waits on; but the store that no longer fits beside it waits until it is gone.
TEST_CASE("ServeBounds.leftoversCountAgainstTheBudget")
{
    auto loop = core::net::PlatformLoop {};
    auto left = uint64_t { 0 };
    auto admission = ServeAdmission { loop,
                                      AdmissionBounds { .maxConcurrent = 256,
                                                        .maxQueued = 16,
                                                        .memoryBudget = 250 * MiB,
                                                        .perStoreBytes = 100 * MiB,
                                                        .maxWait = 1h } };
    auto decided = std::vector<Request>(4);
    loop.spawn(admitInto(&admission, decided.data()));
    turn(loop, 20ms);
    REQUIRE(decided[0].slot.has_value());
    decided[0].slot->leaves([&left] { return left; });
    decided[0].slot->leaves([] { return uint64_t { 0 }; });
    // While its store lives, its bytes are part of the store's worst case.
    left = 51 * MiB;
    loop.spawn(admitInto(&admission, &decided[1]));
    turn(loop, 20ms);
    CHECK(decided[1].admission == Admission::Admitted);
    decided[0].slot.reset();
    CHECK(admission.live() == 1);
    loop.spawn(admitInto(&admission, &decided[2]));
    turn(loop, 20ms);
    CHECK(decided[2].admission == Admission::Waiting);
    // 50 MiB are what two stores leave of the budget.
    left = 50 * MiB;
    turn(loop, 20ms);
    CHECK(decided[2].admission == Admission::Admitted);
    // Gone, it is asked no more.
    left = 0;
    decided[2].slot.reset();
    loop.spawn(admitInto(&admission, &decided[3]));
    turn(loop, 20ms);
    CHECK(decided[3].admission == Admission::Admitted);
    left = 51 * MiB;
    decided[3].slot.reset();
    auto again = Request {};
    loop.spawn(admitInto(&admission, &again));
    turn(loop, 20ms);
    CHECK(again.admission == Admission::Admitted);
}

TEST_CASE("ServeBounds.memoryBudgetAdmits")
{
    // A budget of 2.5 worst cases holds two stores, whatever the concurrency cap.
    auto loop = core::net::PlatformLoop {};
    auto admission = ServeAdmission { loop,
                                      AdmissionBounds { .maxConcurrent = 256,
                                                        .maxQueued = 16,
                                                        .memoryBudget = 250 * MiB,
                                                        .perStoreBytes = 100 * MiB,
                                                        .maxWait = 1s } };
    CHECK(admission.slots() == 2);
    auto decided = std::vector<Request>(3);
    for (auto& slot: decided)
        loop.spawn(admitInto(&admission, &slot));
    turn(loop, 20ms);
    CHECK(admission.live() == 2);
    CHECK(admission.queued() == 1);
    CHECK(decided[2].admission == Admission::Waiting);
    decided[0].slot.reset();
    turn(loop, 20ms);
    CHECK(decided[2].admission == Admission::Admitted);

    CHECK(ServeAdmission { loop, AdmissionBounds { .memoryBudget = 50 * MiB, .perStoreBytes = 100 * MiB } }
              .slots()
          == 0);
    // Stores of no bytes are held to the concurrency cap alone.
    CHECK(
        ServeAdmission { loop, AdmissionBounds { .maxConcurrent = 3, .memoryBudget = 0, .perStoreBytes = 0 } }
            .slots()
        == 3);
}
