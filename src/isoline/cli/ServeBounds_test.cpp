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
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/cli/ServeBounds.hpp>

using isoline::cli::AdmissionBounds;
using isoline::cli::AdmissionSlot;
using isoline::cli::applyServeLimits;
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
