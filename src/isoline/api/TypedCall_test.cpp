// SPDX-License-Identifier: Apache-2.0
// Typed calls (api::TypedCall) against Store::call() on every engine, and, on the compiled one, each
// condition of the fast lane (execution::TypedLane): a case per condition, which fails where the lane's check
// of it is taken out.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <bit>
#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
    #include <pthread.h>
#endif

/// The compiler's alloca(): room on the caller's own frame, which no function can take for it.
#ifdef _MSC_VER
    #include <malloc.h>
    #define ISOLINE_TEST_ALLOCA _alloca
#else
    #define ISOLINE_TEST_ALLOCA __builtin_alloca
#endif

#include <isoline/Features.hpp>
#include <isoline/Inline.hpp>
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
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/TypedLane.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::api::CallError;
using isoline::api::CallFailure;
using isoline::api::Engine;
using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::api::FuncType;
using isoline::api::HostContext;
using isoline::api::I32;
using isoline::api::I64;
using isoline::api::Imports;
using isoline::api::Instance;
using isoline::api::Limit;
using isoline::api::Store;
using isoline::api::StoreLimits;
using isoline::api::StoreOptions;
using isoline::api::Trap;
using isoline::api::TrapCode;
using isoline::api::TypedCall;
using isoline::api::TypedCallFailure;
using isoline::api::V128;
using isoline::api::Value;
using isoline::api::testing::EngineRow;
using isoline::api::testing::engineRows;
using isoline::api::testing::RuntimeAccess;
using isoline::api::testing::contract::TypeI32;

using isoline::api::testing::onSettledStack;

namespace
{

/// What a host function ends with.
using Outcome = std::expected<void, isoline::api::Abrupt>;
using Result = std::expected<uint32_t, CallError>;

constexpr auto Guest = std::string_view { R"((module
    (import "host" "f" (func $f (param i32) (result i32)))
    (export "f" (func $f))
    (memory 1 1)
    (tag $t (export "t") (param i32))
    (func (export "id") (param i32) (result i32) (local.get 0))
    (func $sum (export "sum") (param i32) (result i32)
        (if (result i32) (i32.eqz (local.get 0)) (then (i32.const 0))
            (else (i32.add (local.get 0) (call $sum (i32.sub (local.get 0) (i32.const 1)))))))
    (func (export "trap-at-7") (param i32) (result i32)
        (if (i32.eq (local.get 0) (i32.const 7)) (then (unreachable))) (local.get 0))
    (func $deep (export "deep") (param i32) (result i32) (local i64 i64 i64 i64 i64 i64 i64 i64)
        (i32.add (i32.const 1) (call $deep (i32.add (local.get 0) (i32.const 1)))))
    (func (export "third") (param i32) (result i32)
        (i32.reinterpret_f32 (f32.div (f32.const 1) (f32.convert_i32_u (local.get 0)))))
    (func (export "grow") (param i32) (result i32) (memory.grow (local.get 0)))
    (func (export "throw") (param i32) (result i32) (throw $t (local.get 0)))
    (func (export "host") (param i32) (result i32) (i32.add (call $f (local.get 0)) (call $f (local.get 0))))
    (func (export "nothing"))
    (func (export "trap") (unreachable))
    (func (export "hold") (param i32) (result i32) (local $held exnref)
        (local.set $held (block $caught (result exnref)
            (try_table (catch_all_ref $caught) (throw $t (local.get 0))) (unreachable)))
        (drop (block $other (result i32) (try_table (catch $t $other) (throw $t (i32.const 1000))) (unreachable)))
        (block $payload (result i32) (try_table (catch $t $payload) (throw_ref (local.get $held))) (unreachable)))
    (func (export "mixed") (param i32 i64 f32 f64 v128 i32 i64 f64 i32 i64 i32) (result i64 v128 f32 i32)
        (i64.add (local.get 1) (i64.add (local.get 6) (local.get 9)))
        (local.get 4)
        (f32.add (local.get 2) (f32.demote_f64 (f64.add (local.get 3) (local.get 7))))
        (i32.add (local.get 0) (i32.add (local.get 5) (i32.add (local.get 8) (local.get 10)))))
    (func (export "lanes") (param v128) (result v128) (i32x4.add (local.get 0) (local.get 0)))
    (func (export "reference") (param externref) (result externref) (local.get 0)))
)" };

/// What a case changes of the engine's configuration past its row, limits and mode: its stack bounds, its
/// native stack grant.
using EngineAdjustment = std::function<void(isoline::api::EngineConfig&)>;

/// A store of @p row's engine with Guest in it, whose host function runs what the case sets.
class Subject
{
  public:
    explicit Subject(EngineRow const& row,
                     StoreLimits limits = {},
                     ExecutionMode mode = ExecutionMode::Production,
                     isoline::api::IPollObserver* observer = nullptr,
                     EngineAdjustment const& adjust = {}):
        _engine { [&] {
            auto config = isoline::api::testing::contract::configOf(limits, row);
            config.mode = mode;
            if (auto const rule = isoline::api::hostFrameRule();
                rule && mode == ExecutionMode::Deterministic && row.engine == ExecutionEngine::Compiled)
                config.nativeStackBytes =
                    isoline::api::requiredNativeStack(*rule, config.store, isoline::api::WideValues::Yes);
            if (adjust)
                adjust(config);
            return config;
        }() },
        _allocator { _engine.defaultMemoryAllocator() },
        _store { _engine, *_allocator, StoreOptions { .limits = {}, .observer = observer } }
    {
        auto imports = Imports {};
        imports.define("host",
                       "f",
                       FuncType { .params = { TypeI32 }, .results = { TypeI32 } },
                       isoline::api::makeHostFunction([this](HostContext& context,
                                                             std::span<Value const> args,
                                                             std::span<Value> results) noexcept -> Outcome {
                           auto const argument = std::get<I32>(args[0]).bits;
                           results[0] = I32 { argument };
                           return host ? host(context, argument, results) : Outcome {};
                       }));
        auto made = _store.instantiate(load(Guest), imports);
        if (!made)
            FAIL("instantiation failed with alternative " << made.error().index());
        _instance.emplace(*std::move(made));
    }

    [[nodiscard]] isoline::api::Module load(std::string_view text) const
    {
        auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto module = _engine.load(*bytes);
        REQUIRE(module.has_value());
        return *std::move(module);
    }

    /// The export @p name as an i32 function of an i32.
    [[nodiscard]] TypedCall<uint32_t(uint32_t)> typed(std::string_view name)
    {
        auto made = _instance->typed<uint32_t(uint32_t)>(name);
        REQUIRE(made.has_value());
        return *std::move(made);
    }

    /// Store::call() of the export @p name.
    [[nodiscard]] Result checked(std::string_view name, uint32_t argument)
    {
        auto const args = std::array { Value { I32 { argument } } };
        auto results = std::array { Value { I32 {} } };
        if (auto const called = _store.call(*_instance->function(name), args, results); !called)
            return std::unexpected { called.error() };
        return std::get<I32>(results[0]).bits;
    }

    /// Whether the next call from here takes the fast lane: never on an engine without one.
    [[nodiscard]] bool isLaneOpen()
    {
        auto const* target = RuntimeAccess::typedTargetOf(_store, *_instance->function("id"));
        return target != nullptr && target->lane->admits(isoline::execution::stackPointerNow());
    }

    [[nodiscard]] Store& store() noexcept { return _store; }
    [[nodiscard]] Instance& instance() noexcept { return *_instance; }

    /// What the host function does, its result its argument unless this writes another.
    std::function<Outcome(HostContext&, uint32_t, std::span<Value>)> host;

  private:
    Engine _engine;
    std::unique_ptr<isoline::api::IMemoryAllocator> _allocator;
    Store _store;
    std::optional<Instance> _instance;
};

/// The trap @p result ended with; nullopt for a result or another failure.
[[nodiscard]] std::optional<TrapCode> trapOf(Result const& result)
{
    if (result)
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&result.error().detail);
    return trap == nullptr ? std::nullopt : std::optional { trap->code };
}

/// The compiled row; none where the host runs no compiled code.
[[nodiscard]] std::optional<EngineRow> compiledRow()
{
    for (auto const& row: engineRows())
        if (row.engine == ExecutionEngine::Compiled && !row.guardPages)
            return row;
    return std::nullopt;
}

/// A case of the fast lane: @p body on a settled stack, with the compiled engine's row; skipped without one.
void inTheLane(std::function<void(EngineRow const&)> const& body)
{
    auto const row = compiledRow();
    if (!row)
        SKIP("the compiled engine runs no code on this host");
    onSettledStack([&] { body(*row); });
}

/// What a case's stack bounds tell of the thread's own (execution::ThreadStackBounds): the rest is
/// IStackBounds' defaults, as an embedder's bounds that override less give them.
enum class Told : uint8_t
{
    LowestOnly,   ///< The lowest usable address alone: no answer is kept, so none settles.
    AllButTheTop, ///< All but the stack's highest address and the thread key's slot.
};

/// The calling thread's stack bounds, of which only what @p Told says is told.
class PartialStackBounds final: public isoline::api::IStackBounds
{
  public:
    explicit PartialStackBounds(Told told) noexcept: _told { told } {}

    [[nodiscard]] std::expected<std::uintptr_t, isoline::execution::StackBoundsError> lowestUsableAddress()
        const noexcept override
    {
        return _thread.lowestUsableAddress();
    }

    [[nodiscard]] std::optional<uint64_t> threadKey() const noexcept override
    {
        return _told == Told::AllButTheTop ? _thread.threadKey() : std::nullopt;
    }

    [[nodiscard]] std::optional<uint64_t> answerKey() const noexcept override
    {
        return _told == Told::AllButTheTop ? _thread.answerKey() : std::nullopt;
    }

    [[nodiscard]] std::optional<std::uintptr_t> settle(std::uintptr_t address,
                                                       std::uintptr_t lowest) const noexcept override
    {
        return _told == Told::AllButTheTop ? _thread.settle(address, lowest) : std::nullopt;
    }

  private:
    isoline::execution::ThreadStackBounds _thread;
    Told _told;
};

/// The adjustment that gives the engine PartialStackBounds of @p told.
[[nodiscard]] EngineAdjustment boundsTelling(Told told)
{
    return [told](isoline::api::EngineConfig& config) {
        config.stackBounds = std::make_shared<PartialStackBounds const>(told);
    };
}

/// Calls @p typed once, which readies the lane, and requires it open. Inlined, as TypedCall::call() is, so
/// that the lane is readied for its caller's frame, not for a deeper one.
ISOLINE_ALWAYS_INLINE inline void openLane(Subject& subject, TypedCall<uint32_t(uint32_t)> const& typed)
{
    std::ignore = typed.call(subject.store(), 0);
    REQUIRE(subject.isLaneOpen());
}

} // namespace

TEST_CASE("TypedCall.agreesWithTheCheckedCallUnderEveryLimit")
{
    auto const row = GENERATE(from_range(engineRows()));
    CAPTURE(row.name);
    auto const mode = GENERATE(ExecutionMode::Production, ExecutionMode::Deterministic);
    onSettledStack([&] {
        for (auto const steps: std::views::iota(uint64_t { 1 }, uint64_t { 24 }))
            for (auto const depth: std::to_array<uint32_t>({ 1, 4, 7, 10, 13 }))
            {
                auto subject = Subject { row,
                                         StoreLimits { .maxCallDepth = depth,
                                                       .maxStackValues = (4 * depth) + 2,
                                                       .maxSteps = steps },
                                         mode };
                auto& store = subject.store();
                for (auto const name:
                     std::to_array<std::string_view>({ "sum", "host", "throw", "trap-at-7" }))
                {
                    auto const typed = subject.typed(name);
                    for (auto const argument: std::views::iota(uint32_t { 0 }, uint32_t { 10 }))
                    {
                        auto const expected = subject.checked(name, argument);
                        auto const used = store.used(Limit::Steps);
                        std::ignore =
                            subject.checked("id", 0); // leaves other counts behind than the call below
                        auto const actual = typed.call(store, argument);
                        REQUIRE(actual == expected);
                        REQUIRE(store.used(Limit::Steps) == used);
                        REQUIRE(store.used(Limit::StackValues) == 0);
                    }
                }
            }
    });
}

TEST_CASE("TypedCall.passesAndReturnsEveryType")
{
    auto const row = GENERATE(from_range(engineRows()));
    CAPTURE(row.name);
    onSettledStack([&] {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const nothing = subject.instance().typed<void()>("nothing");
        REQUIRE(nothing.has_value());
        using Mixed = std::tuple<int64_t, V128, float, int32_t>(
            int32_t, int64_t, float, double, V128, uint32_t, uint64_t, double, int32_t, int64_t, uint32_t);
        auto const mixed = subject.instance().typed<Mixed>("mixed");
        REQUIRE(mixed.has_value());
        auto const lanes = subject.instance().typed<V128(V128)>("lanes");
        REQUIRE(lanes.has_value());
        auto const vector = V128 { .lanes = { 0x0000'0002'0000'0001ULL, 0x0000'0004'0000'0003ULL } };
        // The first call is checked, the later ones take the lane where there is one.
        for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
        {
            CHECK(nothing->call(store).has_value());
            auto const result = mixed->call(store,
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
                                            7U);
            REQUIRE(result.has_value());
            CHECK(std::get<0>(*result) == -2 - 16 + 1000);
            CHECK(std::get<1>(*result) == vector);
            CHECK(std::get<2>(*result) == 8.25F);
            CHECK(std::get<3>(*result) == -1 - 16 + 100 + 7);
            CHECK(lanes->call(store, vector)
                  == V128 { .lanes = { 0x0000'0004'0000'0002ULL, 0x0000'0008'0000'0006ULL } });
        }
        CHECK(subject.isLaneOpen() == (row.engine == ExecutionEngine::Compiled));
    });
}

TEST_CASE("TypedCall.aReferenceIsCheckedAgainstItsStore")
{
    auto const row = GENERATE(from_range(engineRows()));
    CAPTURE(row.name);
    auto subject = Subject { row };
    auto const typed = subject.instance().typed<isoline::api::Ref(isoline::api::Ref)>("reference");
    REQUIRE(typed.has_value());
    auto const external = isoline::api::Ref { .kind = isoline::runtime::RefKind::Extern,
                                              .heap = { .kind = isoline::binary::AbstractHeapType::Extern },
                                              .address = 42 };
    CHECK(typed->call(subject.store(), external) == external);
    // A funcref to a function the store does not hold is no externref either.
    auto const forged = typed->call(
        subject.store(), isoline::api::Ref { .kind = isoline::runtime::RefKind::Func, .address = 0xffff });
    REQUIRE_FALSE(forged.has_value());
    CHECK(forged.error().failure() == CallFailure::ArgumentMismatch);
}

TEST_CASE("TypedCall.isMadeOnlyForTheFunctionsOwnSignature")
{
    auto const row = GENERATE(from_range(engineRows()));
    CAPTURE(row.name);
    auto subject = Subject { row };
    auto other = Subject { row };
    auto& instance = subject.instance();
    CHECK(instance.typed<int32_t(int32_t)>("id").has_value());
    CHECK(instance.typed<uint32_t(int32_t)>("id").has_value());
    auto const refusal = [](auto const& made) {
        REQUIRE_FALSE(made.has_value());
        return made.error().failure;
    };
    auto const wide = instance.typed<int64_t(int32_t)>("id");
    CHECK(refusal(wide) == TypedCallFailure::SignatureMismatch);
    CHECK(wide.error().found == FuncType { .params = { TypeI32 }, .results = { TypeI32 } });
    CHECK(refusal(instance.typed<int32_t(float)>("id")) == TypedCallFailure::SignatureMismatch);
    CHECK(refusal(instance.typed<int32_t()>("id")) == TypedCallFailure::SignatureMismatch);
    CHECK(refusal(instance.typed<void(int32_t)>("id")) == TypedCallFailure::SignatureMismatch);
    CHECK(refusal(instance.typed<std::tuple<int32_t, int32_t>(int32_t)>("id"))
          == TypedCallFailure::SignatureMismatch);
    CHECK(refusal(instance.typed<int32_t(int32_t)>("absent")) == TypedCallFailure::NotExported);
    CHECK(refusal(subject.store().typed<int32_t(int32_t)>(*other.instance().function("id")))
          == TypedCallFailure::ForeignHandle);
    // Called with another store it enters neither.
    auto const typed = subject.typed("id");
    auto const foreign = typed.call(other.store(), 1);
    REQUIRE_FALSE(foreign.has_value());
    CHECK(foreign.error().failure() == CallFailure::ForeignHandle);
}

TEST_CASE("TypedCall.anotherStoreIsRefusedWithTheLaneOpen")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto other = Subject { row };
        auto const typed = subject.typed("id");
        openLane(subject, typed);
        openLane(other, other.typed("id"));
        auto const foreign = typed.call(other.store(), 1);
        REQUIRE_FALSE(foreign.has_value());
        CHECK(foreign.error().failure() == CallFailure::ForeignHandle);
    });
}

TEST_CASE("TypedCall.aTrapLeavesTheStoreUsable")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const typed = subject.typed("trap-at-7");
        auto const deep = subject.typed("deep");
        openLane(subject, typed);
        for (auto const argument: std::views::iota(uint32_t { 0 }, uint32_t { 20 }))
        {
            REQUIRE(subject.isLaneOpen());
            auto const result = typed.call(store, argument);
            if (argument == 7)
                CHECK(trapOf(result) == TrapCode::Unreachable);
            else
                CHECK(result == argument);
        }
        for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
        {
            REQUIRE(subject.isLaneOpen());
            CHECK(trapOf(deep.call(store, 0)) == TrapCode::CallStackExhausted);
        }
        CHECK(typed.call(store, 3) == 3U);
    });
}

TEST_CASE("TypedCall.aHostFailureAndAnUncaughtExceptionAreTheCheckedCalls")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const host = subject.typed("host");
        auto const thrower = subject.typed("throw");
        openLane(subject, subject.typed("id"));
        subject.host = [](HostContext&, uint32_t, std::span<Value> results) -> Outcome {
            results[0] = I64 {}; // not of its result's type
            return Outcome {};
        };
        auto const expected = subject.checked("host", 5);
        REQUIRE_FALSE(expected.has_value());
        REQUIRE(expected.error().failure() == CallFailure::HostFailure);
        REQUIRE(subject.isLaneOpen());
        CHECK(host.call(store, 5) == expected);
        auto const thrown = subject.checked("throw", 42);
        REQUIRE_FALSE(thrown.has_value());
        REQUIRE(thrown.error().failure() == CallFailure::UncaughtException);
        REQUIRE(subject.isLaneOpen());
        CHECK(thrower.call(store, 42) == thrown);
        CHECK(subject.isLaneOpen());
    });
}

TEST_CASE("TypedCall.aRefusedGrowIsItsOwnCalls")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const grow = subject.typed("grow");
        auto const trap = subject.typed("trap-at-7");
        openLane(subject, grow);
        // The refused grow of a call that returned is not the next one's.
        CHECK(grow.call(store, 1) == 0xffff'ffffU);
        REQUIRE(subject.isLaneOpen());
        auto const trapped = trap.call(store, 7);
        REQUIRE(trapOf(trapped) == TrapCode::Unreachable);
        CHECK(trapped.error().refusedGrowth == isoline::api::GrowthRecord {});
    });
}

TEST_CASE("TypedCall.anInterruptBetweenCallsTraps")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto const typed = subject.typed("id");
        openLane(subject, typed);
        subject.store().interrupter()->interrupt();
        REQUIRE(subject.isLaneOpen());
        CHECK(trapOf(typed.call(subject.store(), 5)) == TrapCode::Interrupted);
    });
}

TEST_CASE("TypedCall.theGuestRunsUnderTheHostsRoundingMode")
{
    // The owner's decision on #385 (2026-12-18): a typed call in the lane finds the thread's floating-point
    // control as the host left it, as Wasmtime's calls do, and leaves it so; Store::call() still runs the
    // guest under the IEEE defaults. third() is f32 1/3, whose rounding each mode decides: upward differs
    // from the nearest.
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto const typed = subject.typed("third");
        openLane(subject, typed);
        auto const nearest = typed.call(subject.store(), 3);
        REQUIRE(nearest.has_value());
        for (auto const mode: { FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO })
        {
            CAPTURE(mode);
            REQUIRE(std::fesetround(mode) == 0);
            auto const open = subject.isLaneOpen();
            auto const actual = typed.call(subject.store(), 3);
            auto const checked = subject.checked("third", 3);
            // The host's quotient under the mode, stored before the mode changes back: without access to the
            // floating-point environment a compiler may move a division across fesetround() (clang on aarch64
            // put this one after the FE_TONEAREST below, so the nightly's arm64 lanes compared the guest's
            // correct quotient with the nearest one). A volatile store keeps it here.
            auto volatile one = 1.0F;
            auto volatile three = 3.0F;
            auto volatile quotient = one / three;
            auto const host = std::bit_cast<uint32_t>(static_cast<float>(quotient));
            auto const after = std::fegetround();
            std::fesetround(FE_TONEAREST);
            CHECK(open);
            CHECK(actual == decltype(actual) { host });
            CHECK(checked == decltype(checked) { *nearest });
            CHECK(after == mode);
        }
        CHECK(subject.isLaneOpen());
    });
}

TEST_CASE("TypedCall.aStoreWithAnObserverPollsThroughIt")
{
    inTheLane([](EngineRow const& row) {
        auto counter = isoline::runtime::testing::PollCounter {};
        auto subject = Subject { row, {}, ExecutionMode::Production, &counter };
        auto const typed = subject.typed("sum");
        REQUIRE(subject.checked("sum", 5).has_value());
        auto const once = counter.count(isoline::runtime::PollSite::FunctionEntry);
        for (auto const calls: std::views::iota(uint64_t { 2 }, uint64_t { 5 }))
        {
            CHECK(typed.call(subject.store(), 5) == 15U);
            CHECK_FALSE(subject.isLaneOpen());
            CHECK(counter.count(isoline::runtime::PollSite::FunctionEntry) == calls * once);
        }
    });
}

TEST_CASE("TypedCall.aNestedCallIsCheckedAndSharesTheBudget")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const inner = subject.typed("sum");
        auto const outer = subject.typed("host");
        openLane(subject, inner);
        auto openInside = std::optional<bool> {};
        subject.host = [&](HostContext&, uint32_t argument, std::span<Value> results) -> Outcome {
            openInside = subject.isLaneOpen();
            results[0] = I32 { inner.call(store, argument).value_or(0) };
            return Outcome {};
        };
        auto const expected = subject.checked("host", 10);
        auto const steps = store.used(Limit::Steps);
        REQUIRE(subject.isLaneOpen());
        CHECK(outer.call(store, 10) == expected);
        CHECK(expected == 110U);
        CHECK(openInside == false);
        CHECK(store.used(Limit::Steps) == steps);
        CHECK(subject.isLaneOpen());
    });
}

namespace
{
/// Readies the lane from a frame 64 KiB further down than its caller's, as a first call made deep in a host.
void openLaneDeeper(Subject& subject)
{
    auto volatile* const room = static_cast<std::byte*>(ISOLINE_TEST_ALLOCA(std::size_t { 64 } << 10U));
    *room = std::byte { 1 };
    openLane(subject, subject.typed("id"));
}
} // namespace

TEST_CASE("TypedCall.aCallFromFurtherUpTakesTheLane")
{
    // The lane admits a call from anywhere up to the stack's top, not only from as high as the call that
    // readied it: a host's first call may be deep in its own frames, its later ones near main().
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        // Through a pointer no compiler sees through, so that its frame is its own.
        auto const volatile deeper = &openLaneDeeper;
        deeper(subject);
        CHECK(subject.isLaneOpen());
        CHECK(subject.typed("sum").call(subject.store(), 10) == 55U);
        CHECK(subject.isLaneOpen());
    });
}

TEST_CASE("TypedCall.aNestedCallRunsUnderTheTypedCallsStackLimit")
{
    // A host function that took 256 KiB calls back into the guest, which recurses until the native stack
    // ends: under the limit the outermost call set, whichever way that call was made, and not under one of
    // its own, counted from the host function, nor under the last checked call's, 256 KiB further up.
    inTheLane([](EngineRow const& row) {
        constexpr auto Far = std::size_t { 256 } << 10U;
        auto subject =
            Subject { row, StoreLimits { .maxCallDepth = 1'000'000, .maxStackValues = 1'000'000'000 } };
        auto& store = subject.store();
        auto const deep = subject.typed("deep");
        auto const outer = subject.typed("host");
        subject.host = [&](HostContext&, uint32_t, std::span<Value> results) -> Outcome {
            auto volatile* const room = static_cast<std::byte*>(ISOLINE_TEST_ALLOCA(Far));
            *room = std::byte { 1 };
            auto const isExhausted = trapOf(deep.call(store, 0)) == TrapCode::CallStackExhausted;
            results[0] = I32 { isExhausted ? 1U : 0U };
            return Outcome {};
        };
        for (auto const below: { std::size_t { 16 }, Far })
        {
            CAPTURE(below);
            // The lane readied here, by a call from further up than the one that takes it.
            openLane(subject, subject.typed("id"));
            auto const [typedSteps, checkedSteps] = [&] {
                auto volatile* const room = static_cast<std::byte*>(ISOLINE_TEST_ALLOCA(below));
                *room = std::byte { 1 };
                REQUIRE(subject.isLaneOpen());
                REQUIRE(outer.call(store, 0) == 2U);
                auto const typed = store.used(Limit::Steps);
                REQUIRE(subject.checked("host", 0) == 2U);
                return std::pair { typed, store.used(Limit::Steps) };
            }();
            CHECK(checkedSteps > 1'000);
            // The two entries' own frames differ by less than 1 % of the grant.
            CHECK(typedSteps > checkedSteps / 100 * 99);
            CHECK(typedSteps < checkedSteps / 100 * 101);
        }
    });
}

TEST_CASE("TypedCall.aSweepDuringATypedCallSeesItsFrames")
{
    // The guest holds an exception in a local and throws another in a store of room for one. That sweeps,
    // and finds no room: the held one is live through the typed call's frames, as through the checked
    // call's. A sweep that missed them would free it, and its rethrow would read a freed slot.
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row, StoreLimits { .maxExceptions = 1 } };
        auto& store = subject.store();
        auto const hold = subject.typed("hold");
        openLane(subject, subject.typed("id"));
        for (auto const argument: { 7U, 8U, 9U })
        {
            REQUIRE(subject.isLaneOpen());
            CHECK(trapOf(hold.call(store, argument)) == TrapCode::ExceptionLimitExceeded);
            CHECK(trapOf(subject.checked("hold", argument)) == TrapCode::ExceptionLimitExceeded);
        }
    });
}

TEST_CASE("TypedCall.aHeldInvocationSharesItsBudget")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const typed = subject.typed("sum");
        openLane(subject, typed);
        std::ignore = typed.call(store, 5);
        auto const once = store.used(Limit::Steps);
        {
            auto const held = store.openInvocation();
            CHECK_FALSE(subject.isLaneOpen());
            for (auto const calls: std::views::iota(uint64_t { 1 }, uint64_t { 4 }))
            {
                CHECK(typed.call(store, 5) == 15U);
                CHECK(store.used(Limit::Steps) == calls * once);
            }
        }
        CHECK(subject.isLaneOpen());
        CHECK(typed.call(store, 5) == 15U);
        CHECK(store.used(Limit::Steps) == once);
    });
}

TEST_CASE("TypedCall.codeAndHostFunctionsAddedSinceCloseTheLaneOnce")
{
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const typed = subject.typed("id");
        openLane(subject, typed);
        auto const module =
            subject.load(R"((module (func (export "f") (param i32) (result i32) (local.get 0))))");
        // Another thread's instance: this one has not synchronized with its code.
        onSettledStack([&] { REQUIRE(store.instantiate(module, Imports {}).has_value()); });
        CHECK_FALSE(subject.isLaneOpen());
        openLane(subject, typed);
        // A host function may need a wider scratch.
        auto const wide = FuncType { .params = std::vector(40, TypeI32), .results = {} };
        auto const none = [](HostContext&, std::span<Value const>, std::span<Value>) noexcept {
            return Outcome {};
        };
        REQUIRE(store.define(wide, isoline::api::makeHostFunction(none)).has_value());
        CHECK_FALSE(subject.isLaneOpen());
        openLane(subject, typed);
    });
}

TEST_CASE("TypedCall.theGrantIsCountedFromTheCaller")
{
    // A caller 256 KiB deeper gets the same room, not what a shallower call left of it; and where the entry
    // itself would not fit above the stack's end, the checked path refuses.
    inTheLane([](EngineRow const& row) {
        auto subject =
            Subject { row, StoreLimits { .maxCallDepth = 1'000'000, .maxStackValues = 1'000'000'000 } };
        auto& store = subject.store();
        auto const deep = subject.typed("deep");
        openLane(subject, subject.typed("id"));
        auto const stepsFrom = [&](std::size_t below) {
            auto volatile* const room = static_cast<std::byte*>(ISOLINE_TEST_ALLOCA(below));
            *room = std::byte { 1 };
            REQUIRE(subject.isLaneOpen());
            REQUIRE(trapOf(deep.call(store, 0)) == TrapCode::CallStackExhausted);
            return store.used(Limit::Steps);
        };
        auto const shallow = stepsFrom(16);
        auto const deeper = stepsFrom(std::size_t { 256 } << 10U);
        CHECK(shallow > 1'000);
        CHECK(shallow < 900'000);
        CHECK(deeper <= shallow + 2);
        CHECK(shallow <= deeper + 2);

        auto const lowest = isoline::execution::ThreadStackBounds {}.lowestUsableAddress();
        REQUIRE(lowest.has_value());
        auto const left = std::size_t { (2 * isoline::execution::StubReserve) + 256 };
        auto const atTheEnd = [&] {
            auto volatile* const room = static_cast<std::byte*>(
                ISOLINE_TEST_ALLOCA(isoline::execution::stackPointerNow() - *lowest - left));
            *room = std::byte { 1 };
            return std::tuple { subject.isLaneOpen(),
                                trapOf(subject.typed("id").call(store, 2)),
                                trapOf(subject.checked("id", 2)) };
        }();
        auto const& [laneWasOpen, typedTrap, checkedTrap] = atTheEnd;
        CHECK_FALSE(laneWasOpen);
        CHECK(typedTrap == TrapCode::CallStackExhausted);
        CHECK(checkedTrap == TrapCode::CallStackExhausted);
        CHECK(subject.isLaneOpen());
    });
}

#if defined(__unix__) || defined(__APPLE__)
TEST_CASE("TypedCall.aReusedStackIsNotTheFinishedThreads")
{
    // #390's crash: two threads one after the other, whose stacks end (at their high end) at the same
    // address, the second's a fraction of the first's. The second's first call has to learn its own stack's
    // end.
    auto const row = compiledRow();
    if (!row)
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Large = std::size_t { 8 } << 20U;
    constexpr auto Small = std::size_t { 512 } << 10U;
    auto const memory = std::unique_ptr<std::byte, decltype(&std::free)> {
        static_cast<std::byte*>(std::aligned_alloc(std::size_t { 64 } * 1024, Large)), &std::free
    };
    REQUIRE(memory != nullptr);
    auto subject = Subject { *row };
    struct Run
    {
        Subject* subject;
        TypedCall<uint32_t(uint32_t)> deep;
        std::vector<std::optional<TrapCode>> traps;
        std::vector<bool> open;
    };
    for (auto const bytes: { Large, Small, Large, Small })
    {
        auto run = Run { .subject = &subject, .deep = subject.typed("deep"), .traps = {}, .open = {} };
        auto attributes = pthread_attr_t {};
        REQUIRE(::pthread_attr_init(&attributes) == 0);
        REQUIRE(::pthread_attr_setstack(&attributes, memory.get() + (Large - bytes), bytes) == 0);
        auto const main = [](void* argument) -> void* {
            auto& told = *static_cast<Run*>(argument);
            for ([[maybe_unused]] auto const call: std::views::iota(0, 2))
            {
                told.open.push_back(told.subject->isLaneOpen());
                told.traps.push_back(trapOf(told.deep.call(told.subject->store(), 0)));
            }
            return nullptr;
        };
        auto thread = pthread_t {};
        REQUIRE(::pthread_create(&thread, &attributes, main, &run) == 0);
        REQUIRE(::pthread_join(thread, nullptr) == 0);
        ::pthread_attr_destroy(&attributes);
        CHECK(run.open == std::vector { false, true });
        CHECK(run.traps == std::vector<std::optional<TrapCode>>(2, TrapCode::CallStackExhausted));
    }
}
#endif

TEST_CASE("TypedCall.theHeapHoldsWhatTheCallAllocatedInline")
{
    // A typed call that allocates inline (runtime::GcHeapView) and returns: the store's heap holds its
    // objects once the call is back, as after the checked call. The lane's end() left them to the next call
    // that settled through the store, so that the heap's bytes, and the collection trigger, lagged behind the
    // reference's (finding B of tests/fuzz/campaigns/p20b.json).
    constexpr auto Allocating = std::string_view { R"((module
        (type $pair (struct (field i32) (field (mut i32))))
        (func (export "allocate") (param i32) (result i32)
            (drop (struct.new $pair (local.get 0) (local.get 0)))
            (drop (array.new_default $pairs (i32.const 6)))
            (local.get 0))
        (type $pairs (array (mut (ref null $pair)))))
    )" };
    inTheLane([&](EngineRow const& row) {
        isoline::api::testing::skipUnlessWithin(
            row, isoline::FeatureSet::none().with(isoline::Feature::GarbageCollection));
        auto engine = Engine { isoline::api::testing::contract::configOf(StoreLimits {}, row) };
        auto allocator = engine.defaultMemoryAllocator();
        auto store = Store { engine, *allocator, StoreOptions {} };
        auto const bytes = isoline::text::compileText(Allocating, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto module = engine.load(*bytes);
        REQUIRE(module.has_value());
        auto instance = store.instantiate(*module, Imports {});
        REQUIRE(instance.has_value());
        auto const function = instance->function("allocate");
        REQUIRE(function.has_value());
        auto made = instance->typed<uint32_t(uint32_t)>("allocate");
        REQUIRE(made.has_value());
        auto const& typed = *made;
        auto const& runtime = RuntimeAccess::runtimeOf(store);

        // The checked call's objects, which the first typed call allocates too, readying the lane.
        auto const args = std::array { Value { I32 { 1 } } };
        auto results = std::array { Value { I32 {} } };
        auto const empty = runtime.heap().usedBytes();
        REQUIRE(store.call(*function, args, results).has_value());
        auto const perCall = runtime.heap().usedBytes() - empty;
        REQUIRE(perCall > 0);
        CHECK(typed.call(store, 2) == 2U);
        for (auto const argument: { 3U, 4U, 5U })
        {
            auto const* target = RuntimeAccess::typedTargetOf(store, *function);
            REQUIRE(target != nullptr);
            REQUIRE(target->lane->admits(isoline::execution::stackPointerNow()));
            auto const before = runtime.heap().usedBytes();
            auto const inlined = runtime.inlineAllocatedBytes();
            CHECK(typed.call(store, argument) == argument);
            CHECK(runtime.heap().usedBytes() - before == perCall);
            // Not vacuous: the call allocated inline, past the AllocateObject stub.
            CHECK(runtime.inlineAllocatedBytes() - inlined == perCall);
        }
    });
}

TEST_CASE("TypedCall.aVoidCallThatTrapsLeavesTheStoreUsable")
{
    // A function of no result ends in the lane as one of a result does: a trap is abandoned, its trap the
    // call's, and the lane stays open for the next call.
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const nothing = subject.instance().typed<void()>("nothing");
        auto const trap = subject.instance().typed<void()>("trap");
        REQUIRE(nothing.has_value());
        REQUIRE(trap.has_value());
        REQUIRE(nothing->call(store).has_value());
        for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
        {
            REQUIRE(subject.isLaneOpen());
            auto const trapped = trap->call(store);
            REQUIRE_FALSE(trapped.has_value());
            auto const* const ended = std::get_if<Trap>(&trapped.error().detail);
            REQUIRE(ended != nullptr);
            CHECK(ended->code == TrapCode::Unreachable);
        }
        CHECK(nothing->call(store).has_value());
        CHECK(subject.isLaneOpen());
    });
}

TEST_CASE("TypedCall.aHostFunctionTakesTheCheckedPath")
{
    // The import, exported again: a host function has no typed entry, so its typed call is Store::call()'s
    // every time, on every engine.
    auto const row = GENERATE(from_range(engineRows()));
    CAPTURE(row.name);
    onSettledStack([&] {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const typed = subject.typed("f");
        CHECK(RuntimeAccess::typedTargetOf(store, *subject.instance().function("f")) == nullptr);
        for (auto const argument: std::views::iota(uint32_t { 0 }, uint32_t { 3 }))
            CHECK(typed.call(store, argument) == argument);
    });
}

TEST_CASE("TypedCall.boundsThatKeepNoAnswerOpenNoLane")
{
    // Bounds that tell the stack's end but no key keep no answer, so the thread's stack never settles: every
    // call is checked, and each gives what the checked call does.
    inTheLane([](EngineRow const& row) {
        auto subject =
            Subject { row, {}, ExecutionMode::Production, nullptr, boundsTelling(Told::LowestOnly) };
        auto const typed = subject.typed("sum");
        for (auto const argument: std::views::iota(uint32_t { 0 }, uint32_t { 3 }))
        {
            CHECK(typed.call(subject.store(), argument) == subject.checked("sum", argument));
            CHECK_FALSE(subject.isLaneOpen());
        }
    });
}

TEST_CASE("TypedCall.boundsWithoutAKeySlotAreAskedForTheKey")
{
    // Bounds that keep their answers but neither tell the stack's top nor keep the thread's key in a slot:
    // the lane reaches up to the highest frame it saw, and asks the bounds for the key at each call. The
    // POSIX bounds' shape: Windows' keep the key in the thread's own block, and under wine a lane over these
    // bounds does not stay open across its calls.
#ifdef _WIN32
    SKIP("the POSIX stack bounds' shape");
#else
    inTheLane([](EngineRow const& row) {
        auto subject =
            Subject { row, {}, ExecutionMode::Production, nullptr, boundsTelling(Told::AllButTheTop) };
        auto const typed = subject.typed("sum");
        // The checked results first: a checked call between two through the lane may shut it (under wine it
        // does), and what this shows is the lane's own calls, each asking the bounds for the key.
        auto expected = std::vector<Result> {};
        for (auto const argument: std::views::iota(uint32_t { 1 }, uint32_t { 4 }))
            expected.push_back(subject.checked("sum", argument));
        openLane(subject, typed);
        for (auto const argument: std::views::iota(uint32_t { 1 }, uint32_t { 4 }))
        {
            REQUIRE(subject.isLaneOpen());
            CHECK(typed.call(subject.store(), argument) == expected[argument - 1]);
        }
    });
#endif
}

TEST_CASE("TypedCall.aFunctionDefinedDuringTheReadyingCallKeepsTheLaneShut")
{
    // The checked call that would ready the lane defines a host function in a host call that then traps: a
    // host call that returns sizes the host scratch again, one that ends abruptly does not, so the store has
    // outgrown what the call's entry sized, and the lane stays shut until the next checked call sizes it.
    inTheLane([](EngineRow const& row) {
        auto subject = Subject { row };
        auto& store = subject.store();
        auto const typed = subject.typed("host");
        subject.host = [&](HostContext&, uint32_t, std::span<Value>) -> Outcome {
            auto const wide = FuncType { .params = std::vector(40, TypeI32), .results = {} };
            auto const none = [](HostContext&, std::span<Value const>, std::span<Value>) noexcept {
                return Outcome {};
            };
            // CHECK, not REQUIRE: the host function is noexcept, and a REQUIRE throws.
            CHECK(store.define(wide, isoline::api::makeHostFunction(none)).has_value());
            return std::unexpected { isoline::api::Abrupt { Trap { TrapCode::HostTrap } } };
        };
        CHECK(trapOf(typed.call(store, 3)) == TrapCode::HostTrap);
        CHECK_FALSE(subject.isLaneOpen());
        subject.host = nullptr;
        CHECK(typed.call(store, 4) == 8U);
        CHECK(subject.isLaneOpen());
        CHECK(typed.call(store, 5) == 10U);
    });
}

TEST_CASE("TypedCall.aGrantTheEntryDoesNotFitInOpensNoLane")
{
    // A native stack grant below what the typed entry itself takes (its stub reserve, entry overhead and
    // argument area): the lane has no window, and every call is checked.
    inTheLane([](EngineRow const& row) {
        auto const grant = isoline::execution::StubReserve + isoline::execution::EntryOverheadBytes;
        auto subject =
            Subject { row, {}, ExecutionMode::Production, nullptr, [&](isoline::api::EngineConfig& config) {
                         config.nativeStackBytes = grant;
                     } };
        auto const typed = subject.typed("id");
        for (auto const argument: std::views::iota(uint32_t { 0 }, uint32_t { 3 }))
        {
            CHECK(typed.call(subject.store(), argument) == argument);
            CHECK_FALSE(subject.isLaneOpen());
        }
    });
}

TEST_CASE("TypedCall.holdsTheEntryInARegisterUnchanged")
{
    // inRegister() only keeps the entry's pointer in a register for the call through it (`call reg`, never
    // `call [mem]`, which Zen 5 microcodes): the pointer, and so the call, are the same.
    auto const pointer = &isoline::execution::stackPointerNow;
    CHECK(isoline::execution::inRegister(pointer) == pointer);
    CHECK(isoline::execution::inRegister(pointer)() != 0);
}
