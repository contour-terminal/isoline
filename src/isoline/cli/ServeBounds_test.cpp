// SPDX-License-Identifier: Apache-2.0
// `serve`'s resource bounds (P14b D9, Task 16): serve's limits, a store's worst case under them, and
// admission by the concurrency cap, the memory budget and a bounded queue.
#include <core/async/Task.hpp>
#include <core/net/PlatformLoop.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <vector>

#include <isoline/cli/ServeBounds.hpp>

using isoline::cli::Admission;
using isoline::cli::AdmissionBounds;
using isoline::cli::applyServeLimits;
using isoline::cli::ServeAdmission;
using isoline::cli::worstCaseStoreBytes;
using namespace std::chrono_literals;

namespace
{

constexpr auto MiB = uint64_t { 1 } << 20;

/// Admits into @p admission, setting @p out once it decided.
[[nodiscard]] core::async::Task<void> admitInto(ServeAdmission* admission, std::optional<Admission>* out)
{
    *out = co_await admission->admit();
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

TEST_CASE("ServeBounds.worstCaseFromLimits")
{
    // A component may declare 4 GiB of memory; under serve's cap it counts as the cap, plus its fibers.
    auto component = isoline::component::ComponentLimits {};
    auto engine = isoline::api::EngineConfig {};
    engine.store.maxMemoryBytes = uint64_t { 4 } << 30;
    applyServeLimits(component, engine);
    CHECK(engine.store.maxMemoryBytes == 64 * MiB);
    CHECK(engine.store.maxTableElements == 1'000'000);
    CHECK(component.maxThreads == 16);
    CHECK(component.maxFiberStackBytes == 64 * MiB);
    auto const fibers = std::min<uint64_t>(component.maxFiberStackBytes,
                                           uint64_t { component.maxThreads }
                                               * (engine.nativeStackBytes + component.fiberHostReserveBytes));
    // And the store's wasi:http fields, requests and responses at their cap.
    auto const wasi = isoline::wasi::WasiLimits {};
    CHECK(worstCaseStoreBytes(component, engine, wasi) == (64 * MiB) + fibers + wasi.maxHttpHostBytes);

    // A limit already lower stays.
    auto small = isoline::component::ComponentLimits { .maxThreads = 4 };
    auto smallEngine = isoline::api::EngineConfig {};
    smallEngine.store.maxMemoryBytes = 8 * MiB;
    applyServeLimits(small, smallEngine);
    CHECK(small.maxThreads == 4);
    CHECK(smallEngine.store.maxMemoryBytes == 8 * MiB);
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
    auto first = std::optional<Admission> {};
    auto second = std::optional<Admission> {};
    auto third = std::optional<Admission> {};
    loop.spawn(admitInto(&admission, &first));
    loop.spawn(admitInto(&admission, &second));
    loop.spawn(admitInto(&admission, &third));
    turn(loop, 20ms);
    CHECK(first == Admission::Admitted);
    CHECK_FALSE(second.has_value());
    CHECK(third == Admission::Refused);
    CHECK(admission.live() == 1);
    CHECK(admission.queued() == 1);
    admission.release();
    turn(loop, 20ms);
    CHECK(second == Admission::Admitted);
    CHECK(admission.live() == 1);
    CHECK(admission.queued() == 0);
}

TEST_CASE("ServeBounds.queueWaitBounded")
{
    auto loop = core::net::PlatformLoop {};
    auto admission = ServeAdmission {
        loop, AdmissionBounds { .maxConcurrent = 1, .maxQueued = 4, .perStoreBytes = MiB, .maxWait = 50ms }
    };
    auto first = std::optional<Admission> {};
    auto waiting = std::optional<Admission> {};
    loop.spawn(admitInto(&admission, &first));
    loop.spawn(admitInto(&admission, &waiting));
    turn(loop, 200ms);
    CHECK(first == Admission::Admitted);
    CHECK(waiting == Admission::Refused);
    CHECK(admission.queued() == 0);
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
    auto decided = std::vector<std::optional<Admission>>(3);
    for (auto& slot: decided)
        loop.spawn(admitInto(&admission, &slot));
    turn(loop, 20ms);
    CHECK(admission.live() == 2);
    CHECK(admission.queued() == 1);
    CHECK_FALSE(decided[2].has_value());
    admission.release();
    turn(loop, 20ms);
    CHECK(decided[2] == Admission::Admitted);

    CHECK(ServeAdmission { loop, AdmissionBounds { .memoryBudget = 50 * MiB, .perStoreBytes = 100 * MiB } }
              .slots()
          == 0);
    // Stores of no bytes are held to the concurrency cap alone.
    CHECK(
        ServeAdmission { loop, AdmissionBounds { .maxConcurrent = 3, .memoryBudget = 0, .perStoreBytes = 0 } }
            .slots()
        == 3);
}

TEST_CASE("ServeBounds.liveLeasesPruned")
{
    // serve keeps a weak entry per store's lease, to interrupt the stores alive at the drain's end: entries
    // of stores long gone are pruned as new ones are added, so a long-running serve holds a bounded number.
    auto registry = isoline::cli::LiveLeases<int> {};
    auto const alive = std::vector { std::make_shared<int>(1), std::make_shared<int>(2) };
    for (auto const& lease: alive)
        registry.add(lease);
    for (auto const request: std::views::iota(0, 10'000))
    {
        auto const lease = std::make_shared<int>(request);
        registry.add(lease);
    }
    CHECK(registry.entries() <= isoline::cli::LiveLeases<int>::FirstPrune);
    auto seen = std::vector<int> {};
    CHECK(registry.forEachLive([&seen](int const& lease) { seen.push_back(lease); }) == 2);
    CHECK(seen == std::vector { 1, 2 });
}
