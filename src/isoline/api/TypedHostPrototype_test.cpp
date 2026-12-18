// SPDX-License-Identifier: Apache-2.0
//
// Spike (#416, docs/design/typed-host-functions.md): the typed leaf host function's native path against
// today's, on the compiled engine. Throwaway: never merged.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/TypedHostFunction.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

using isoline::api::TrapCode;

/// The guest: run(n) as benchmarks/CallGuest.hpp's, call_indirect and return_call of the import, and the
/// import called once.
constexpr auto Guest = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (import "host" "f" (func $f (type $t)))
  (table 1 funcref)
  (elem (i32.const 0) $f)
  (func (export "run") (param $n i32) (result i32) (local $value i32)
    (block (loop
      (br_if 1 (i32.eqz (local.get $n)))
      (local.set $value (call $f (i32.add (local.get $value) (i32.const 1))))
      (local.set $n (i32.sub (local.get $n) (i32.const 1)))
      (br 0)))
    (local.get $value))
  (func (export "once") (param i32) (result i32) (call $f (local.get 0)))
  (func (export "indirect") (param i32) (result i32) (call_indirect (type $t) (local.get 0) (i32.const 0)))
  (func (export "tail") (param i32) (result i32) (return_call $f (local.get 0))))
)" };

/// How a host function is made: natively typed, or today's generic one.
enum class Path : uint8_t
{
    Generic,
    Typed,
};

/// What one call ended with: its value or its trap, and the steps the store counted.
struct Outcome
{
    std::optional<uint32_t> value;
    std::optional<TrapCode> trap;
    uint64_t steps = 0;
    std::vector<isoline::runtime::PollSite> polls;
    bool instantiated = true;

    bool operator==(Outcome const&) const = default;
};

/// Records every poll.
class Polls final: public isoline::runtime::IPollObserver
{
  public:
    void onPoll(isoline::runtime::PollSite site) noexcept override { sites.push_back(site); }
    std::vector<isoline::runtime::PollSite> sites;
};

/// The limits and the observer a call runs under.
struct Setting
{
    uint64_t maxSteps = UINT64_MAX;
    uint64_t maxStackValues = uint64_t { 1 } << 22;
    bool observed = false;
};

/// The host's behaviour, both ways: returns its argument, traps HostTrap at @p trapAt, interrupts at
/// @p interruptAt (call numbers from 1).
struct Host
{
    uint32_t trapAt = 0;
    uint32_t interruptAt = 0;
};

/// Calls @p exportName(@p argument) of the guest, its import made @p path's way, under @p setting.
Outcome callGuest(Path path,
                  Host host,
                  Setting setting,
                  std::string_view exportName,
                  uint32_t argument,
                  std::optional<uint32_t> secondArgument = std::nullopt)
{
    auto config = isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    config.store.maxSteps = setting.maxSteps;
    config.store.maxStackValues = setting.maxStackValues;
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto polls = Polls {};
    auto options = isoline::api::StoreOptions {};
    if (setting.observed)
        options.observer = &polls;
    auto store = isoline::api::Store { engine, *allocator, options };
    auto* const interrupter = store.interrupter().get();
    auto calls = uint32_t { 0 };
    auto const leaf = [&](uint32_t value) noexcept -> std::expected<uint32_t, TrapCode> {
        ++calls;
        if (calls == host.interruptAt)
            interrupter->interrupt();
        if (calls == host.trapAt)
            return std::unexpected { TrapCode::HostTrap };
        return value;
    };
    auto function =
        path == Path::Typed
            ? isoline::runtime::makeTypedLeafPrototype(leaf)
            : isoline::api::makeHostFunction([&](isoline::api::HostContext& /*context*/,
                                                 std::span<isoline::api::Value const> arguments,
                                                 std::span<isoline::api::Value> results) noexcept
                                                 -> std::expected<void, isoline::runtime::Abrupt> {
                  auto const result = leaf(std::get<isoline::api::I32>(arguments[0]).bits);
                  if (!result)
                      return std::unexpected { isoline::runtime::Abrupt {
                          isoline::runtime::Trap { result.error() } } };
                  results[0] = isoline::api::Value { isoline::api::I32 { *result } };
                  return {};
              });
    auto imports = isoline::api::Imports {};
    imports.define(
        "host",
        "f",
        isoline::api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        std::move(function));
    auto bytes = isoline::text::compileText(Guest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    if (!instance)
        return Outcome { .instantiated = false };
    auto const call = instance->typed<uint32_t(uint32_t)>(exportName);
    REQUIRE(call.has_value());
    auto outcome = Outcome {};
    auto record = [&](auto const& result) {
        outcome.value.reset();
        outcome.trap.reset();
        if (result)
            outcome.value = *result;
        else if (auto const* const trap = std::get_if<isoline::api::Trap>(&result.error().detail))
            outcome.trap = trap->code;
    };
    record(call->call(store, argument));
    if (secondArgument)
        record(call->call(store, *secondArgument));
    outcome.steps = store.used(isoline::api::Limit::Steps);
    outcome.polls = polls.sites;
    return outcome;
}

/// The same call, both ways.
void checkAgreement(Host host,
                    Setting setting,
                    std::string_view exportName,
                    uint32_t argument,
                    std::optional<uint32_t> secondArgument = std::nullopt)
{
    CAPTURE(host.trapAt, host.interruptAt, setting.maxSteps, setting.maxStackValues, setting.observed);
    auto const generic = callGuest(Path::Generic, host, setting, exportName, argument, secondArgument);
    auto const typed = callGuest(Path::Typed, host, setting, exportName, argument, secondArgument);
    CHECK(typed.value == generic.value);
    CHECK(typed.trap == generic.trap);
    CHECK(typed.steps == generic.steps);
    CHECK(typed.polls == generic.polls);
    CHECK(typed.instantiated == generic.instantiated);
}

} // namespace

TEST_CASE("TypedHostPrototype.agreesWithTheGenericPathAtEveryStepLimit", "[spike]")
{
    auto const unlimited = callGuest(Path::Typed, Host {}, Setting {}, "run", 5);
    CHECK(unlimited.value == 5U);
    auto const limit = GENERATE(range(uint64_t { 0 }, uint64_t { 40 }));
    CAPTURE(limit);
    checkAgreement(Host {}, Setting { .maxSteps = limit }, "run", 5);
}

TEST_CASE("TypedHostPrototype.agreesWithTheGenericPathAtEveryStackValueLimit", "[spike]")
{
    auto const limit = GENERATE(range(uint64_t { 0 }, uint64_t { 12 }));
    CAPTURE(limit);
    checkAgreement(Host {}, Setting { .maxStackValues = limit }, "run", 5);
}

TEST_CASE("TypedHostPrototype.aHostTrapLeavesTheStoreUsable", "[spike]")
{
    auto const typed = callGuest(Path::Typed, Host { .trapAt = 3 }, Setting {}, "run", 5, 2);
    CHECK(typed.value == 2U);
    auto const once = callGuest(Path::Typed, Host { .trapAt = 3 }, Setting {}, "run", 5);
    CHECK(once.trap == TrapCode::HostTrap);
    checkAgreement(Host { .trapAt = 3 }, Setting {}, "run", 5, 2);
}

TEST_CASE("TypedHostPrototype.anInterruptDuringTheHostTrapsAtHostReturn", "[spike]")
{
    auto const typed = callGuest(Path::Typed, Host { .interruptAt = 2 }, Setting {}, "run", 5);
    CHECK(typed.trap == TrapCode::Interrupted);
    checkAgreement(Host { .interruptAt = 2 }, Setting {}, "run", 5);
}

TEST_CASE("TypedHostPrototype.anObservedStorePollsOutOfLine", "[spike]")
{
    auto const typed = callGuest(Path::Typed, Host {}, Setting { .observed = true }, "run", 3);
    CHECK(std::ranges::count(typed.polls, isoline::runtime::PollSite::HostReturn) == 3);
    checkAgreement(Host {}, Setting { .observed = true }, "run", 3);
    checkAgreement(Host { .trapAt = 2 }, Setting { .observed = true }, "run", 3);
}

TEST_CASE("TypedHostPrototype.callIndirectAndReturnCallReachIt", "[spike]")
{
    auto const exportName =
        GENERATE(std::string_view { "once" }, std::string_view { "indirect" }, std::string_view { "tail" });
    CAPTURE(exportName);
    CHECK(callGuest(Path::Typed, Host {}, Setting {}, exportName, 41).value == 41U);
    checkAgreement(Host {}, Setting {}, exportName, 41);
    checkAgreement(Host { .trapAt = 1 }, Setting {}, exportName, 41);
    checkAgreement(Host { .interruptAt = 1 }, Setting { .observed = true }, exportName, 41);
    auto const limit = GENERATE(range(uint64_t { 0 }, uint64_t { 6 }));
    checkAgreement(Host {}, Setting { .maxSteps = limit }, exportName, 41);
}
