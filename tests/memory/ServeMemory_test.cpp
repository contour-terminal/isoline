// SPDX-License-Identifier: Apache-2.0
//
// What a request of `isoline serve` really holds against what its admission counts
// (cli::worstCaseStoreBytes()), on every engine and in both modes: a component whose threads all stand deep
// in their calls at once, and one that fills each other part of the count, under serve's own limits. The heap
// is measured by the replaced global operator new (AllocationCounter.cpp), the threads' stacks where the
// store takes them from.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/cli/ServeBounds.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/fiber/FiberStackAllocator.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/wasi/WasiLimits.hpp>

using isoline::api::ExecutionEngine;
using isoline::api::ExecutionMode;
using isoline::component::ComponentFeature;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::ComponentStoreConfig;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::engineConfigOf;
using isoline::component::runtime::testing::enginesWithCompiled;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::hostFunction;
using isoline::component::runtime::testing::importsOf;
using isoline::component::runtime::testing::u32Result;
using isoline::testing::AllocationScope;

namespace
{

/// The locals of the guest's recursive function, and the bytes of each: vectors, two slots of the
/// interpreter; numbers for compiled code, which the deterministic mode grants no stack for vectors.
constexpr auto Locals = uint64_t { 1'000 };
constexpr auto VectorBytes = uint64_t { 16 };

/// The threads the guest starts beside its first: with it, as many as serve's limits allow.
constexpr auto StartedThreads = uint64_t { 15 };

/// Counts the stacks a store holds, whole, and passes every request on to the system's.
class CountingFiberStacks final: public isoline::fiber::IFiberStackAllocator
{
  public:
    [[nodiscard]] std::expected<isoline::fiber::FiberStack, isoline::fiber::FiberError> allocate(
        isoline::fiber::FiberStackConfig config) override
    {
        auto stack = _system.allocator().allocate(config);
        if (stack)
        {
            _live += stack->usableBytes();
            _peak = std::max(_peak, _live);
            ++_made;
        }
        return stack;
    }

    void release(isoline::fiber::FiberStack stack) noexcept override
    {
        _live -= stack.usableBytes();
        _system.allocator().release(std::move(stack));
    }

    /// The most bytes the stacks held at once.
    [[nodiscard]] uint64_t peakBytes() const noexcept { return _peak; }

    /// How many stacks it made.
    [[nodiscard]] uint64_t made() const noexcept { return _made; }

  private:
    isoline::fiber::testing::SystemFiberStacks _system {};
    uint64_t _live = 0;
    uint64_t _peak = 0;
    uint64_t _made = 0;
};

/// A component that holds the most serve lets it, but for what its frames cost: 64 MiB of memory, a million
/// table elements, and 16 threads that each stand @p depth calls deep, in frames of Locals locals of
/// @p localType. Its export `f` returns how many of the started threads got there.
/// @param depth The calls each thread makes.
/// @param localType The locals' type.
/// @return Its text.
[[nodiscard]] std::string deepThreads(uint64_t depth, std::string_view localType)
{
    auto locals = std::string { "(local" };
    for ([[maybe_unused]] auto const local: std::views::iota(uint64_t { 0 }, Locals))
        locals.append(" ").append(localType);
    locals += ")";
    return std::format(R"((component
  (core type $start (func (param i32)))
  (core module $libc (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "t" (core table $t))
  (core func $index (canon thread.index))
  (core func $new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core func $suspend (canon thread.suspend))
  (core func $switch-to (canon thread.suspend-then-resume))
  (core module $m
    (import "" "t" (table 1 funcref))
    (import "" "index" (func $index (result i32)))
    (import "" "new" (func $new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "suspend" (func $suspend (result i32)))
    (import "" "switch-to" (func $switch-to (param i32) (result i32)))
    (memory 1024)
    (table 999999 funcref)
    (global $arrived (mut i32) (i32.const 0))
    (elem (i32.const 0) func $start)
    ;; $left calls deeper, then: the first thread ($first 0) starts the others, each of which goes as deep,
    ;; lets the first go on, and stays there.
    (func $deep (param $left i32) (param $first i32) {}
      (if (local.get $left)
        (then (call $deep (i32.sub (local.get $left) (i32.const 1)) (local.get $first)))
        (else (if (local.get $first)
          (then
            (global.set $arrived (i32.add (global.get $arrived) (i32.const 1)))
            (call $resume-later (local.get $first))
            (drop (call $suspend)))
          (else (call $others))))))
    (func $others (local $count i32)
      (loop $next
        (drop (call $switch-to (call $new (i32.const 0) (call $index))))
        (local.set $count (i32.add (local.get $count) (i32.const 1)))
        (br_if $next (i32.lt_u (local.get $count) (i32.const {})))))
    (func $start (param $first i32) (call $deep (i32.const {}) (local.get $first)))
    (func (export "f") (result i32)
      (call $deep (i32.const {}) (i32.const 0))
      (global.get $arrived)))
  (core instance $i (instantiate $m (with "" (instance
    (export "t" (table $t))
    (export "index" (func $index))
    (export "new" (func $new))
    (export "resume-later" (func $resume-later))
    (export "suspend" (func $suspend))
    (export "switch-to" (func $switch-to))))))
  (func (export "f") (result u32) (canon lift (core func $i "f"))))
)",
                       locals,
                       StartedThreads,
                       depth - 1,
                       depth - 1);
}

/// Whether the allocation counts hold what the interpreter's slot chunks take: on Windows
/// std::pmr::new_delete_resource() calls the C++ runtime library's operator new, which they do not.
[[nodiscard]] bool countsSlotChunks()
{
    auto const scope = AllocationScope {};
    auto* const memory = std::pmr::new_delete_resource();
    memory->deallocate(memory->allocate(1), 1);
    return scope.peakBytes() != 0;
}

} // namespace

TEST_CASE("ServeMemory.countHoldsWhatARequestHolds")
{
    // The limits as serve sets them, and with four times its stack values, for which the count must hold just
    // as well. The guest leaves the fields, requests and responses unused, whose 4 MiB in the count are the
    // margin for what the store itself takes, a few hundred KiB.
    isoline::fiber::testing::requireFiberBackends();
    constexpr auto Threads = StartedThreads + 1;
    for (auto const engineKind: enginesWithCompiled())
        for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
            for (auto const factor: { uint64_t { 1 }, uint64_t { 4 } })
            {
                auto limits = isoline::component::ComponentLimits {};
                auto store = isoline::api::StoreLimits {};
                isoline::cli::applyServeLimits(limits, store);
                store.maxStackValues *= factor;
                auto const isCompiled = engineKind == ExecutionEngine::Compiled;
                // As deep as the stack values allow; compiled code, whose stacks are counted whole however
                // deep it goes, two calls.
                auto const depth =
                    isCompiled ? uint64_t { 2 } : (store.maxStackValues - 1'000) / Threads / (Locals + 20);
                auto options = asyncOptions(engineKind);
                options.features = options.features.with(ComponentFeature::Threading)
                                       .with(ComponentFeature::MoreAsyncBuiltins);
                options.storeLimits = store;
                options.mode = mode;
                auto harness =
                    Harness { componentOfText(deepThreads(depth, isCompiled ? "i64" : "v128")), options };
                auto stacks = CountingFiberStacks {};
                auto const scope = AllocationScope {};
                auto heapBytes = uint64_t { 0 };
                {
                    auto componentStore =
                        ComponentStore { harness.engine,
                                         harness.allocator,
                                         ComponentStoreConfig { .limits = limits, .fiberStacks = &stacks } };
                    auto const instance = componentStore.instantiate(harness.component->code(), {});
                    REQUIRE(instance.has_value());
                    CHECK(u32Result(call(componentStore, *instance, "f")) == StartedThreads);
                    heapBytes = scope.peakBytes();
                }
                if (engineKind == ExecutionEngine::Interpreter && !countsSlotChunks())
                    heapBytes += Threads * depth * Locals * VectorBytes;
                CHECK(stacks.made() == Threads);
                auto const held = heapBytes + stacks.peakBytes();
                auto const counted = isoline::cli::worstCaseStoreBytes(
                    limits, engineConfigOf(engineKind, store, mode), isoline::wasi::WasiLimits {}, {});
                INFO(std::format(
                    "engine {}, mode {}, {} stack values: {} bytes held, {} of them stacks; {} counted",
                    std::to_underlying(engineKind),
                    std::to_underlying(mode),
                    store.maxStackValues,
                    held,
                    stacks.peakBytes(),
                    counted));
                CHECK(held <= counted);
            }
}

namespace
{

/// A component that fills one part of what serve counts for a request, and no other.
struct Hoard
{
    std::string_view part; ///< The part.
    /// The component: its export `f` holds as many as it is told of what the part is made of.
    std::string_view text;
    uint32_t fill; ///< How many fill the part to its limit, or as good as.
    uint32_t past; ///< How many the limit refuses.
    /// Takes the part out of the limits, for what the count makes of it.
    void (*without)(isoline::component::ComponentLimits& limits, isoline::api::StoreLimits& store);
};

/// The parts of the count, each with the component that fills it. The guests keep what they made to the
/// call's end.
constexpr auto Hoards = std::to_array<Hoard>({
    // As many arrays of 64 KiB as it is told, kept, and as many that are garbage: the collections copy the
    // first from one half of the heap to the other.
    { .part = "GC heap",
      .text = R"((component
  (core module $m
    (type $bytes (array (mut i8)))
    (type $box (struct (field (ref null $box)) (field (ref $bytes))))
    (global $kept (mut (ref null $box)) (ref.null $box))
    (func (export "f") (param $count i32) (result i32)
      (local $done i32)
      (block $kept-all (loop $next
        (br_if $kept-all (i32.eq (local.get $done) (local.get $count)))
        (global.set $kept
          (struct.new $box (global.get $kept) (array.new_default $bytes (i32.const 65536))))
        (local.set $done (i32.add (local.get $done) (i32.const 1)))
        (br $next)))
      (block $dropped-all (loop $next
        (br_if $dropped-all (i32.eqz (local.get $done)))
        (drop (array.new_default $bytes (i32.const 65536)))
        (local.set $done (i32.sub (local.get $done) (i32.const 1)))
        (br $next)))
      (local.get $count)))
  (core instance $i (instantiate $m))
  (func (export "f") (param "count" u32) (result u32) (canon lift (core func $i "f")))))",
      .fill = 480,
      .past = 520,
      .without = [](isoline::component::ComponentLimits&,
                    isoline::api::StoreLimits& store) { store.maxGcHeapBytes = 0; } },
    { .part = "exceptions",
      .text = R"((component
  (core module $m
    (tag $thrown (param i64))
    (table $kept 65537 exnref)
    (func (export "f") (param $count i32) (result i32)
      (local $done i32)
      (block $all (loop $next
        (br_if $all (i32.eq (local.get $done) (local.get $count)))
        (table.set $kept (local.get $done)
          (block $caught (result exnref)
            (try_table (catch_all_ref $caught) (throw $thrown (i64.const 1)))
            (unreachable)))
        (local.set $done (i32.add (local.get $done) (i32.const 1)))
        (br $next)))
      (local.get $count)))
  (core instance $i (instantiate $m))
  (func (export "f") (param "count" u32) (result u32) (canon lift (core func $i "f")))))",
      .fill = 65'536,
      .past = 65'537,
      .without =
          [](isoline::component::ComponentLimits&, isoline::api::StoreLimits& store) {
              store.maxExceptions = 0;
              store.maxExceptionValues = 0;
          } },
    // A list the host holds while it is called.
    { .part = "live values",
      .text = R"((component
  (import "take" (func $take (param "bytes" (list u8))))
  (core module $libc (memory (export "mem") 257))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $take-l (canon lower (func $take) (memory $mem)))
  (core module $m
    (import "" "take" (func $take (param i32 i32)))
    (func (export "f") (param $count i32) (result i32)
      (call $take (i32.const 0) (local.get $count))
      (local.get $count)))
  (core instance $i (instantiate $m (with "" (instance (export "take" (func $take-l))))))
  (func (export "f") (param "count" u32) (result u32) (canon lift (core func $i "f")))))",
      .fill = (16U << 20) - (64U << 10),
      .past = (16U << 20) + 1,
      .without = [](isoline::component::ComponentLimits& limits,
                    isoline::api::StoreLimits&) { limits.maxLiveValueBytes = 0; } },
    // A set each, whose own bytes are live values.
    { .part = "handles",
      .text = R"((component
  (core func $set-new (canon waitable-set.new))
  (core module $m
    (import "" "set-new" (func $set-new (result i32)))
    (func (export "f") (param $count i32) (result i32)
      (local $done i32)
      (block $all (loop $next
        (br_if $all (i32.eq (local.get $done) (local.get $count)))
        (drop (call $set-new))
        (local.set $done (i32.add (local.get $done) (i32.const 1)))
        (br $next)))
      (local.get $count)))
  (core instance $i (instantiate $m (with "" (instance (export "set-new" (func $set-new))))))
  (func (export "f") (param "count" u32) (result u32) (canon lift (core func $i "f")))))",
      .fill = 16'384,
      .past = 16'385,
      .without = [](isoline::component::ComponentLimits& limits,
                    isoline::api::StoreLimits&) { limits.maxHandles = 0; } },
});

/// The most heap bytes a request holds whose `f` is told @p count, in a new store of @p harness's component.
/// @return The bytes; none: the call trapped.
[[nodiscard]] std::optional<uint64_t> heldFor(Harness const& harness,
                                              isoline::component::ComponentLimits const& limits,
                                              uint32_t count)
{
    using isoline::component::canonical::ValueBuilder;
    using isoline::component::canonical::Values;
    auto const take = hostFunction([](ComponentStore&, Values const&, ValueBuilder&) {
        return std::expected<void, isoline::api::HostFailure> {};
    });
    auto const imports = harness.component->imports().empty() ? importsOf({}) : importsOf({ take });
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto const scope = AllocationScope {};
    auto store = ComponentStore { harness.engine, allocator, ComponentStoreConfig { .limits = limits } };
    auto const instance = store.instantiate(harness.component->code(), imports);
    REQUIRE(instance.has_value());
    auto const outcome =
        call(store, *instance, "f", [&](ValueBuilder& arguments) { arguments.scalar(count); });
    if (!outcome.result)
        return std::nullopt;
    CHECK(u32Result(outcome) == count);
    return scope.peakBytes();
}

} // namespace

// Each part of the count beside memories, tables and calls holds what a guest that fills it takes, and the
// limit it is counted at refuses more. The guest is counted for that part, and for no other it cannot use.
TEST_CASE("ServeMemory.everyPartHoldsWhatFillsIt")
{
    for (auto const& hoard: Hoards)
        for (auto const engineKind: enginesWithCompiled())
        {
            auto limits = isoline::component::ComponentLimits {};
            auto store = isoline::api::StoreLimits {};
            isoline::cli::applyServeLimits(limits, store);
            auto options = asyncOptions(engineKind);
            options.storeLimits = store;
            auto const harness = Harness { componentOfText(hoard.text), options };
            auto const use = isoline::cli::guestUseOf(harness.component->coreModules());
            auto const counted = [&] {
                return isoline::cli::worstCaseStoreBytes(
                    limits, engineConfigOf(engineKind, store), isoline::wasi::WasiLimits {}, use);
            };
            auto const whole = counted();
            hoard.without(limits, store);
            auto const part = whole - counted();
            isoline::cli::applyServeLimits(limits = {}, store = {});

            auto const none = heldFor(harness, limits, 0);
            auto const full = heldFor(harness, limits, hoard.fill);
            REQUIRE(none.has_value());
            REQUIRE(full.has_value());
            auto const held = *full - *none;
            INFO(std::format("{}, engine {}: {} bytes held, {} counted",
                             hoard.part,
                             std::to_underlying(engineKind),
                             held,
                             part));
            // A set's own bytes are charged to the live values, and counted there.
            auto const elsewhere =
                hoard.part == "handles" ? hoard.fill * sizeof(isoline::component::runtime::WaitableSet) : 0;
            // The allocator's own header of a large block, which MSVC's library asks for with the block.
            constexpr auto BlockHeaderBytes = uint64_t { 64 };
            CHECK(held <= part + elsewhere + BlockHeaderBytes);
            // It does fill the part: the count is no guess far above what a guest can take.
            CHECK(held >= part / 4);
            CHECK_FALSE(heldFor(harness, limits, hoard.past).has_value());
        }
}

namespace
{

/// A component that instantiates one core module @p times times, of @p items passive element items: a byte
/// each in its binary, and a reference of 16 bytes in each instance.
[[nodiscard]] std::vector<std::byte> repeatedItems(uint32_t items, uint32_t times)
{
    auto text = std::string { "(component (core module $many (func) (elem func" };
    for ([[maybe_unused]] auto const item: std::views::iota(uint32_t { 0 }, items))
        text += " 0";
    text += "))\n";
    for ([[maybe_unused]] auto const instance: std::views::iota(uint32_t { 0 }, times))
        text += "(core instance (instantiate $many))\n";
    return componentOfText(text + ")");
}

} // namespace

// The memory of a component's own instances, which its modules do not show: 20 instances of 1,265,000 items
// take 386 MiB, more than all that was counted for a request with compiled code. Serve's limit refuses them
// before it holds more than that limit, and what it lets through is counted as the first store measured it.
TEST_CASE("ServeMemory.instancesOfOneModuleAreCounted")
{
    constexpr auto Times = uint32_t { 20 };
    auto limits = isoline::component::ComponentLimits {};
    auto storeLimits = isoline::api::StoreLimits {};
    isoline::cli::applyServeLimits(limits, storeLimits);
    for (auto const engineKind: enginesWithCompiled())
    {
        CAPTURE(std::to_underlying(engineKind));
        auto options = asyncOptions(engineKind);
        options.storeLimits = storeLimits;
        options.limits = limits;
        {
            auto harness = Harness { repeatedItems(1'265'000, Times), options };
            auto const scope = AllocationScope {};
            auto const refused = harness.instantiate();
            auto const peak = scope.peakBytes();
            CAPTURE(peak);
            REQUIRE_FALSE(refused.has_value());
            auto const* const error = std::get_if<isoline::api::InstantiateError>(&refused.error().detail);
            REQUIRE(error != nullptr);
            auto const* const exceeded = std::get_if<isoline::api::LimitExceeded>(error);
            REQUIRE(exceeded != nullptr);
            CHECK(exceeded->limit == isoline::api::Limit::InstanceBytes);
            CHECK(peak <= storeLimits.maxInstanceBytes);
        }
        {
            auto harness = Harness { repeatedItems(200'000, Times), options };
            auto const counted = [&](isoline::cli::GuestUse use) {
                return isoline::cli::worstCaseStoreBytes(
                    limits, engineConfigOf(engineKind, storeLimits), isoline::wasi::WasiLimits {}, use);
            };
            auto use = isoline::cli::guestUseOf(harness.component->coreModules());
            auto const withoutInstances = counted(use);
            auto const scope = AllocationScope {};
            REQUIRE(harness.instantiate().has_value());
            auto const held = scope.peakBytes();
            use.instanceBytes = harness.store->coreStore().used(isoline::api::Limit::InstanceBytes);
            auto const part = counted(use) - withoutInstances;
            CAPTURE(held, part);
            CHECK(held >= uint64_t { 200'000 } * Times * 16);
            // A store's count has the part-empty blocks of its lists too, whatever it instantiates.
            CHECK(held <= part + isoline::component::runtime::ComponentStore::listSlackBytesBound());
        }
    }
}

// The handle tables of a store: however the handles are spread over its instances, each table with one holds
// its first chunk whole.
TEST_CASE("ServeMemory.handleTablesHoldWhatTheyAreCountedAt")
{
    using isoline::component::runtime::HandleBudget;
    using isoline::component::runtime::HandleTable;
    constexpr auto Handles = uint32_t { 16'384 };
    for (auto const tables: { uint32_t { 1 }, uint32_t { 7 }, uint32_t { 1'000 } })
    {
        auto budget = HandleBudget { Handles };
        auto instances = std::vector<std::unique_ptr<HandleTable>> {};
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, tables))
            instances.push_back(std::make_unique<HandleTable>(budget));
        auto const scope = AllocationScope {};
        for (auto const index: std::views::iota(uint32_t { 0 }, Handles))
            REQUIRE(
                instances[index % tables]->add(isoline::component::runtime::ResourceHandle {}).has_value());
        // Freed, each is an entry of its table's free list.
        for (auto const index: std::views::iota(uint32_t { 0 }, Handles))
            REQUIRE(instances[index % tables]->remove(1 + (index / tables)).has_value());
        auto const held = scope.peakBytes();
        auto const counted = isoline::component::runtime::handleTableBytesBound(Handles, tables);
        CAPTURE(tables, held, counted);
        CHECK(held <= counted);
        CHECK(held >= counted / 3);
    }
}
