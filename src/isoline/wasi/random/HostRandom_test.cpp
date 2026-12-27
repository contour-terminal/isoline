// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/random/HostRandom.hpp>
#include <isoline/wasi/testing/Wasi029Guest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi;
namespace api = isoline::component::api;
using isoline::wasi::testing::WasiFixture;

namespace
{

/// A guest calling wasi:random's and wasi:clocks' scalar functions.
constexpr auto Guest = std::string_view { R"((component
  (import "wasi:random/random@0.3.2" (instance $random
    (export "get-random-u64" (func (result u64)))))
  (import "wasi:random/insecure@0.3.2" (instance $insecure
    (export "get-insecure-random-u64" (func (result u64)))))
  (import "wasi:clocks/monotonic-clock@0.3.2" (instance $monotonic
    (export "now" (func (result u64)))))
  (alias export $random "get-random-u64" (func $u64))
  (alias export $insecure "get-insecure-random-u64" (func $insecure-u64))
  (alias export $monotonic "now" (func $now))
  (core func $u64-l (canon lower (func $u64)))
  (core func $insecure-u64-l (canon lower (func $insecure-u64)))
  (core func $now-l (canon lower (func $now)))
  (core module $m
    (import "" "u64" (func $u64 (result i64)))
    (import "" "insecure-u64" (func $insecure-u64 (result i64)))
    (import "" "now" (func $now (result i64)))
    (func (export "u64") (result i64) (call $u64))
    (func (export "insecure-u64") (result i64) (call $insecure-u64))
    (func (export "now") (result i64) (call $now)))
  (core instance $i (instantiate $m (with "" (instance
    (export "u64" (func $u64-l)) (export "insecure-u64" (func $insecure-u64-l)) (export "now" (func $now-l))))))
  (func (export "u64") (result u64) (canon lift (core func $i "u64")))
  (func (export "insecure-u64") (result u64) (canon lift (core func $i "insecure-u64")))
  (func (export "now") (result u64) (canon lift (core func $i "now"))))
)" };

} // namespace

TEST_CASE("Random.clampsToLimit")
{
    auto source = isoline::wasi::testing::SequenceRandom { 1 };
    auto limits = WasiLimits {};
    limits.maxRandomBytesPerCall = 4096;
    auto const bytes = random::randomBytes(source, std::numeric_limits<uint64_t>::max(), limits);
    CHECK(bytes.size() == 4096);
    CHECK(source.bytes() == 4096);
    CHECK(random::randomBytes(source, 17, limits).size() == 17);
}

TEST_CASE("Random.zeroIsEmptyNonZeroIsNonEmpty")
{
    auto source = isoline::wasi::testing::SequenceRandom { 7 };
    CHECK(random::randomBytes(source, 0, WasiLimits {}).empty());
    auto const one = random::randomBytes(source, 1, WasiLimits {});
    REQUIRE(one.size() == 1);
    CHECK(one[0] == 7);
}

TEST_CASE("Random.insecureSeedStablePerContext")
{
    auto fixture = WasiFixture {};
    auto const first =
        fixture.run(WasiContext::create(fixture.services(), Grants {}, WasiLimits {}, nullptr));
    auto const second =
        fixture.run(WasiContext::create(fixture.services(), Grants {}, WasiLimits {}, nullptr));
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK((*first)->insecureSeed().first == (*first)->insecureSeed().first);
    CHECK((*first)->insecureSeed().first != (*second)->insecureSeed().first);
    CHECK(fixture.insecureRandom().bytes() == 32);
}

TEST_CASE("Random.guestReachesTheHost")
{
    auto fixture = WasiFixture {};
    auto harness = api::testing::ApiHarness {};
    auto const component = harness.load(isoline::component::runtime::testing::componentOfText(Guest));
    auto const host = WasiHost { fixture.services(), WasiLimits {} };
    auto linker = api::Linker { api::ComponentConfig {} };
    REQUIRE(host.define(linker).has_value());
    auto context = fixture.run(WasiContext::create(fixture.services(), Grants {}, WasiLimits {}, nullptr));
    REQUIRE(context.has_value());
    auto store = api::ComponentStore {
        harness.engine, harness.allocator, api::ComponentConfig {}, std::move(*context)
    };
    auto instance = store.instantiate(component, linker);
    REQUIRE(instance.has_value());
    auto const call = [&](std::string_view name) {
        auto function = api::typed::TypedFunction<uint64_t()>::bind(*instance, name);
        REQUIRE(function.has_value());
        auto const value = (*function)();
        REQUIRE(value.has_value());
        return *value;
    };
    // SequenceRandom 1: bytes 1..8, in the host's byte order; the insecure source starts at 101 (and drew the
    // seed's 16).
    CHECK(call("u64") == std::bit_cast<uint64_t>(std::array<uint8_t, 8> { 1, 2, 3, 4, 5, 6, 7, 8 }));
    CHECK(call("insecure-u64")
          == std::bit_cast<uint64_t>(std::array<uint8_t, 8> { 117, 118, 119, 120, 121, 122, 123, 124 }));
    fixture.clock().advance(std::chrono::milliseconds { 5 });
    CHECK(call("now") == 5'000'000);
}

TEST_CASE("Random.hostDrawsEachSourceAndKeepsTheSeed")
{
    auto fixture = WasiFixture {};
    auto rig = isoline::wasi::testing::GuestRig { fixture, isoline::wasi::testing::Wasi029Guest };
    auto context = api::HostComponentContext { rig.store() };
    auto call = api::typed::HostCall { context };
    auto limits = WasiLimits {};
    limits.maxRandomBytesPerCall = 8;
    auto host = random::HostRandom { fixture.services(), limits };
    auto const secureBefore = fixture.random().bytes();
    auto const secure = host.getRandomBytes(call, 1'000);
    REQUIRE(secure.has_value());
    CHECK(secure->size() == 8);
    CHECK(fixture.random().bytes() == secureBefore + 8);
    auto const insecureBefore = fixture.insecureRandom().bytes();
    auto const insecure = host.getInsecureRandomBytes(call, 3);
    REQUIRE(insecure.has_value());
    CHECK(insecure->size() == 3);
    CHECK(fixture.insecureRandom().bytes() == insecureBefore + 3);
    auto const seed = host.getInsecureSeed(call);
    REQUIRE(seed.has_value());
    auto const kept = call.state<WasiContext>().insecureSeed();
    CHECK(std::get<0>(*seed) == kept.first);
    CHECK(std::get<1>(*seed) == kept.second);
}
