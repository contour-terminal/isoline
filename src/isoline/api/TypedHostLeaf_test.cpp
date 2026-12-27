// SPDX-License-Identifier: Apache-2.0
//
// Typed leaf host functions (docs/design/typed-host-functions.md): their native call against the generic
// host-call path, on the compiled engine, at every limit, through traps, interrupts and an observer, and by
// every way of calling.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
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
            ? isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
                  [&](uint32_t value) noexcept -> std::expected<uint32_t, isoline::runtime::Abrupt> {
                      return leaf(value).transform_error([](TrapCode code) {
                          return isoline::runtime::Abrupt { isoline::runtime::Trap { code } };
                      });
                  })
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
        return Outcome {
            .value = std::nullopt, .trap = std::nullopt, .steps = 0, .polls = {}, .instantiated = false
        };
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

TEST_CASE("TypedHostLeaf.agreesWithTheGenericPathAtEveryStepLimit", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    auto const unlimited = callGuest(Path::Typed, Host {}, Setting {}, "run", 5);
    CHECK(unlimited.value == 5U);
    auto const limit = GENERATE(range(uint64_t { 0 }, uint64_t { 40 }));
    CAPTURE(limit);
    checkAgreement(Host {}, Setting { .maxSteps = limit }, "run", 5);
}

TEST_CASE("TypedHostLeaf.agreesWithTheGenericPathAtEveryStackValueLimit", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    auto const limit = GENERATE(range(uint64_t { 0 }, uint64_t { 12 }));
    CAPTURE(limit);
    checkAgreement(Host {}, Setting { .maxStackValues = limit }, "run", 5);
}

TEST_CASE("TypedHostLeaf.aHostTrapLeavesTheStoreUsable", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    auto const typed = callGuest(Path::Typed, Host { .trapAt = 3 }, Setting {}, "run", 5, 2);
    CHECK(typed.value == 2U);
    auto const once = callGuest(Path::Typed, Host { .trapAt = 3 }, Setting {}, "run", 5);
    CHECK(once.trap == TrapCode::HostTrap);
    checkAgreement(Host { .trapAt = 3 }, Setting {}, "run", 5, 2);
}

TEST_CASE("TypedHostLeaf.anInterruptDuringTheHostTrapsAtHostReturn", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    auto const typed = callGuest(Path::Typed, Host { .interruptAt = 2 }, Setting {}, "run", 5);
    CHECK(typed.trap == TrapCode::Interrupted);
    checkAgreement(Host { .interruptAt = 2 }, Setting {}, "run", 5);
}

TEST_CASE("TypedHostLeaf.anObservedStorePollsOutOfLine", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    auto const typed = callGuest(Path::Typed, Host {}, Setting { .observed = true }, "run", 3);
    CHECK(std::ranges::count(typed.polls, isoline::runtime::PollSite::HostReturn) == 3);
    checkAgreement(Host {}, Setting { .observed = true }, "run", 3);
    checkAgreement(Host { .trapAt = 2 }, Setting { .observed = true }, "run", 3);
}

TEST_CASE("TypedHostLeaf.callIndirectAndReturnCallReachIt", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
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

namespace
{

/// The wide signature: i32 i64 f32 f64 v128, four times, to (i64 f64 v128 i32): more words than any
/// convention's registers, several results, and a V128 among each.
using WideSignature = std::tuple<int64_t, double, isoline::api::V128, uint32_t>(uint32_t,
                                                                                int64_t,
                                                                                float,
                                                                                double,
                                                                                isoline::api::V128,
                                                                                uint32_t,
                                                                                int64_t,
                                                                                float,
                                                                                double,
                                                                                isoline::api::V128,
                                                                                uint32_t,
                                                                                int64_t,
                                                                                float,
                                                                                double,
                                                                                isoline::api::V128,
                                                                                uint32_t,
                                                                                int64_t,
                                                                                float,
                                                                                double,
                                                                                isoline::api::V128);

/// What the wide host function returns for its arguments, each weighted by its position.
struct WideMix
{
    int64_t integers = 0;
    double floats = 0;
    isoline::api::V128 vectors {};
    uint32_t count = 0;

    void add(uint32_t value) { integers += int64_t { value } * ++count; }
    void add(int64_t value) { integers += value * ++count; }
    void add(float value) { floats += static_cast<double>(value) * ++count; }
    void add(double value) { floats += value * ++count; }
    void add(isoline::api::V128 const& value)
    {
        ++count;
        vectors.lanes[0] ^= value.lanes[0] + count;
        vectors.lanes[1] ^= value.lanes[1] * count;
    }
    [[nodiscard]] std::tuple<int64_t, double, isoline::api::V128, uint32_t> results() const
    {
        return { integers, floats, vectors, count };
    }
};

/// The wide guest: once, indirect and tail, each calling the import with its own parameters.
std::string wideGuest()
{
    auto const params =
        std::string { "i32 i64 f32 f64 v128 i32 i64 f32 f64 v128 i32 i64 f32 f64 v128 i32 i64 f32 f64 v128" };
    auto locals = std::string {};
    for (auto const index: std::views::iota(0, 20))
        locals += std::format("(local.get {}) ", index);
    return std::format(R"((module
  (type $t (func (param {0}) (result i64 f64 v128 i32)))
  (import "host" "wide" (func $wide (type $t)))
  (table 1 funcref)
  (elem (i32.const 0) $wide)
  (func (export "once") (type $t) (call $wide {1}))
  (func (export "indirect") (type $t) (call_indirect (type $t) {1}(i32.const 0)))
  (func (export "tail") (type $t) (return_call $wide {1})))
)",
                       params,
                       locals);
}

/// Calls @p exportName of the wide guest, its import made @p path's way.
std::tuple<int64_t, double, isoline::api::V128, uint32_t> callWide(Path path, std::string_view exportName)
{
    auto config = isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto function =
        path == Path::Typed
            ? isoline::api::makeTypedHostFunction<WideSignature>([](auto... values) noexcept {
                  auto mix = WideMix {};
                  (mix.add(values), ...);
                  return mix.results();
              })
            : isoline::api::makeHostFunction([](isoline::api::HostContext& /*context*/,
                                                std::span<isoline::api::Value const> arguments,
                                                std::span<isoline::api::Value> results) noexcept
                                                 -> std::expected<void, isoline::runtime::Abrupt> {
                  auto mix = WideMix {};
                  for (auto const& value: arguments)
                      std::visit(
                          [&](auto const& number) {
                              using Number = std::remove_cvref_t<decltype(number)>;
                              if constexpr (std::is_same_v<Number, isoline::api::I32>)
                                  mix.add(uint32_t { number.bits });
                              else if constexpr (std::is_same_v<Number, isoline::api::I64>)
                                  mix.add(static_cast<int64_t>(number.bits));
                              else if constexpr (std::is_same_v<Number, isoline::api::F32>)
                                  mix.add(std::bit_cast<float>(number.bits));
                              else if constexpr (std::is_same_v<Number, isoline::api::F64>)
                                  mix.add(std::bit_cast<double>(number.bits));
                              else if constexpr (std::is_same_v<Number, isoline::api::V128>)
                                  mix.add(number);
                          },
                          value);
                  auto const [integers, floats, vectors, count] = mix.results();
                  results[0] = isoline::api::I64 { static_cast<uint64_t>(integers) };
                  results[1] = isoline::api::F64 { std::bit_cast<uint64_t>(floats) };
                  results[2] = vectors;
                  results[3] = isoline::api::I32 { count };
                  return {};
              });
    using isoline::binary::F32;
    using isoline::binary::F64;
    using isoline::binary::I32;
    using isoline::binary::I64;
    auto params = std::vector<isoline::binary::ValueType> {};
    for ([[maybe_unused]] auto const round: std::views::iota(0, 4))
        params.insert(params.end(), { I32, I64, F32, F64, isoline::binary::V128 });
    auto imports = isoline::api::Imports {};
    imports.define(
        "host",
        "wide",
        isoline::api::FuncType { .params = params, .results = { I64, F64, isoline::binary::V128, I32 } },
        std::move(function));
    auto bytes = isoline::text::compileText(wideGuest(), isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const call = instance->typed<WideSignature>(exportName);
    REQUIRE(call.has_value());
    auto const v = [](uint64_t low, uint64_t high) {
        return isoline::api::V128 { .lanes = { low, high } };
    };
    auto const result = call->call(store,
                                   1U,
                                   int64_t { -2 },
                                   3.5F,
                                   4.25,
                                   v(5, 6),
                                   7U,
                                   int64_t { 8 },
                                   -9.5F,
                                   10.0,
                                   v(11, 12),
                                   0xFFFF'FFFFU,
                                   int64_t { 1 } << 40,
                                   0.125F,
                                   -1e300,
                                   v(~0ULL, 13),
                                   19U,
                                   int64_t { -20 },
                                   21.0F,
                                   22.5,
                                   v(23, 24));
    REQUIRE(result.has_value());
    return *result;
}

} // namespace

TEST_CASE("TypedHostLeaf.aWideSignaturesWordsPassTheRegistersAndItsResultsComeBack", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    auto const exportName =
        GENERATE(std::string_view { "once" }, std::string_view { "indirect" }, std::string_view { "tail" });
    CAPTURE(exportName);
    auto const typed = callWide(Path::Typed, exportName);
    auto const generic = callWide(Path::Generic, exportName);
    CHECK(std::get<0>(typed) == std::get<0>(generic));
    CHECK(std::get<1>(typed) == std::get<1>(generic));
    CHECK(std::get<2>(typed).lanes == std::get<2>(generic).lanes);
    CHECK(std::get<3>(typed) == std::get<3>(generic));
    CHECK(std::get<3>(typed) == 20U);
}

namespace
{

using isoline::api::V128;

/// Ten vectors to one: more than the eight xmm registers System V passes vectors in.
using VectorsSignature = V128(V128, V128, V128, V128, V128, V128, V128, V128, V128, V128);

/// What the ten-vector host function returns for its arguments, each weighted by its position.
struct VectorMix
{
    V128 mixed {};
    uint64_t count = 0;

    void add(V128 const& value)
    {
        ++count;
        mixed.lanes[0] += value.lanes[0] * count;
        mixed.lanes[1] ^= value.lanes[1] + count;
    }
};

/// Calls the ten-vector guest's once, its import made @p path's way.
V128 callVectors(Path path)
{
    auto config = isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto function =
        path == Path::Typed
            ? isoline::api::makeTypedHostFunction<VectorsSignature>([](auto const&... values) noexcept {
                  auto mix = VectorMix {};
                  (mix.add(values), ...);
                  return mix.mixed;
              })
            : isoline::api::makeHostFunction([](isoline::api::HostContext& /*context*/,
                                                std::span<isoline::api::Value const> arguments,
                                                std::span<isoline::api::Value> results) noexcept
                                                 -> std::expected<void, isoline::runtime::Abrupt> {
                  auto mix = VectorMix {};
                  for (auto const& value: arguments)
                      mix.add(std::get<V128>(value));
                  results[0] = mix.mixed;
                  return {};
              });
    auto imports = isoline::api::Imports {};
    imports.define("host",
                   "vectors",
                   isoline::api::FuncType { .params = std::vector(10, isoline::binary::V128),
                                            .results = { isoline::binary::V128 } },
                   std::move(function));
    auto params = std::string {};
    auto locals = std::string {};
    for (auto const index: std::views::iota(0, 10))
    {
        params += " v128";
        locals += std::format(" (local.get {})", index);
    }
    auto const text = std::format(R"((module
  (import "host" "vectors" (func $v (param{0}) (result v128)))
  (func (export "once") (param{0}) (result v128) (call $v{1})))
)",
                                  params,
                                  locals);
    auto bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const call = instance->typed<VectorsSignature>("once");
    REQUIRE(call.has_value());
    auto const v = [](uint64_t index) {
        return V128 { .lanes = { index + 1, ~index } };
    };
    auto const result = call->call(store, v(0), v(1), v(2), v(3), v(4), v(5), v(6), v(7), v(8), v(9));
    REQUIRE(result.has_value());
    return *result;
}

} // namespace

TEST_CASE("TypedHostLeaf.vectorsPastTheHostsRegistersPassOnTheStack", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    // Ten V128 arguments: the internal convention and System V both pass the first eight in xmm0 to xmm7, and
    // the rest on the stack, where the host adapter stores each whole for the thunk, which takes it natively
    // (two words each where the host passes vectors by reference). Each comes back at its own position.
    auto const typed = callVectors(Path::Typed);
    CHECK(typed.lanes == callVectors(Path::Generic).lanes);
    auto expected = VectorMix {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 10 }))
        expected.add(V128 { .lanes = { index + 1, ~index } });
    CHECK(typed.lanes == expected.mixed.lanes);
}

namespace
{

/// A guest whose import takes and returns a V128, called once, and one whose (i32) -> i32 import is called
/// inside a handler of every exception.
constexpr auto VectorGuest = std::string_view { R"((module
  (import "host" "v" (func $v (param v128) (result v128)))
  (func (export "once") (param v128) (result v128) (call $v (local.get 0))))
)" };
constexpr auto CatchingGuest = std::string_view { R"((module
  (import "host" "f" (func $f (param i32) (result i32)))
  (func (export "caught") (param i32) (result i32)
    (block $h
      (try_table (catch_all $h) (return (call $f (local.get 0)))))
    (i32.const -1)))
)" };

/// Whether the vector guest's host function interrupts the store.
enum class Interrupts : uint8_t
{
    No,
    Yes,
};

/// How the vector guest's host function ends.
enum class Ending : uint8_t
{
    Returns, ///< Returns the swapped lanes.
    Traps,   ///< Traps HostTrap.
};

/// How a V128 call ended: its lanes, or its trap.
struct VectorOutcome
{
    std::optional<std::array<uint64_t, 2>> lanes;
    std::optional<TrapCode> trap;
};

/// Calls the vector guest's once with lanes (1, 2), its import made @p path's way: it swaps the lanes,
/// interrupting the store first per @p interrupts, and ending per @p ending.
VectorOutcome callVector(Path path, Interrupts interrupts, Ending ending)
{
    auto config = isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto* const interrupter = store.interrupter().get();
    auto const body = [&](isoline::api::V128 value) noexcept -> std::expected<isoline::api::V128, TrapCode> {
        if (interrupts == Interrupts::Yes)
            interrupter->interrupt();
        if (ending == Ending::Traps)
            return std::unexpected { TrapCode::HostTrap };
        return isoline::api::V128 { .lanes = { value.lanes[1], value.lanes[0] } };
    };
    auto function =
        path == Path::Typed
            ? isoline::api::makeTypedHostFunction<isoline::api::V128(isoline::api::V128)>(
                  [&](isoline::api::V128 value) noexcept
                      -> std::expected<isoline::api::V128, isoline::runtime::Abrupt> {
                      return body(value).transform_error([](TrapCode code) {
                          return isoline::runtime::Abrupt { isoline::runtime::Trap { code } };
                      });
                  })
            : isoline::api::makeHostFunction([&](isoline::api::HostContext& /*context*/,
                                                 std::span<isoline::api::Value const> arguments,
                                                 std::span<isoline::api::Value> results) noexcept
                                                 -> std::expected<void, isoline::runtime::Abrupt> {
                  auto const result = body(std::get<isoline::api::V128>(arguments[0]));
                  if (!result)
                      return std::unexpected { isoline::runtime::Abrupt {
                          isoline::runtime::Trap { result.error() } } };
                  results[0] = *result;
                  return {};
              });
    auto imports = isoline::api::Imports {};
    imports.define(
        "host",
        "v",
        isoline::api::FuncType { .params = { isoline::binary::V128 }, .results = { isoline::binary::V128 } },
        std::move(function));
    auto bytes = isoline::text::compileText(VectorGuest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const call = instance->typed<isoline::api::V128(isoline::api::V128)>("once");
    REQUIRE(call.has_value());
    auto const result = call->call(store, isoline::api::V128 { .lanes = { 1, 2 } });
    auto outcome = VectorOutcome {};
    if (result)
        outcome.lanes = result->lanes;
    else if (auto const* const ended = std::get_if<isoline::api::Trap>(&result.error().detail))
        outcome.trap = ended->code;
    return outcome;
}

} // namespace

TEST_CASE("TypedHostLeaf.aVectorResultTakesTheHostReturnPollsSlowPath", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    // The V128 waits in v0/xmm0 around PollSlow, and the status is read again after it: a returned vector and
    // an abrupt end alike take the interrupt's trap, as through the generic path.
    auto const interrupts = GENERATE(Interrupts::No, Interrupts::Yes);
    auto const ending = GENERATE(Ending::Returns, Ending::Traps);
    CAPTURE(std::to_underlying(interrupts), std::to_underlying(ending));
    auto const typed = callVector(Path::Typed, interrupts, ending);
    auto const generic = callVector(Path::Generic, interrupts, ending);
    CHECK(typed.lanes == generic.lanes);
    CHECK(typed.trap == generic.trap);
    if (interrupts == Interrupts::No && ending == Ending::Returns)
        CHECK(typed.lanes == std::array<uint64_t, 2> { 2, 1 });
}

TEST_CASE("TypedHostLeaf.aThrownExceptionIsAResultMismatch", "[typed-host]")
{
    isoline::api::testing::skipUnlessCompiledCodeRuns();
    // A leaf takes no HostContext, so no exception of the store is its to throw: whatever it names, its
    // Thrown is a HostFailure{ResultMismatch}, which no handler catches.
    auto config = isoline::api::EngineConfig { .engine = isoline::api::ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    auto const engine = isoline::api::Engine { config };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto imports = isoline::api::Imports {};
    imports.define(
        "host",
        "f",
        isoline::api::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        isoline::api::makeTypedHostFunction<uint32_t(uint32_t)>(
            [](uint32_t value) noexcept -> std::expected<uint32_t, isoline::runtime::Abrupt> {
                return std::unexpected { isoline::runtime::Abrupt {
                    isoline::runtime::Thrown { .exception = value } } };
            }));
    auto bytes = isoline::text::compileText(CatchingGuest, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const module = engine.load(*bytes);
    REQUIRE(module.has_value());
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const call = instance->typed<int32_t(uint32_t)>("caught");
    REQUIRE(call.has_value());
    for (auto const address: { 0U, 0xF0F0U })
    {
        auto const result = call->call(store, address);
        REQUIRE_FALSE(result.has_value());
        auto const* const failure = std::get_if<isoline::api::HostFailure>(&result.error().detail);
        REQUIRE(failure != nullptr);
        CHECK(failure->kind == isoline::api::HostFailureKind::ResultMismatch);
    }
}
