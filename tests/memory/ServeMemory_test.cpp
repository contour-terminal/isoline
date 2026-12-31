// SPDX-License-Identifier: Apache-2.0
//
// What a request of `isoline serve` really holds against what its admission counts
// (cli::worstCaseStoreBytes()), on every engine and in both modes: a component whose threads all stand deep
// in their calls at once, under serve's own limits. The heap is measured by the replaced global operator new
// (AllocationCounter.cpp), the threads' stacks where the store takes them from.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory_resource>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include "AllocationCounter.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/cli/ServeBounds.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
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
                    limits, engineConfigOf(engineKind, store, mode), isoline::wasi::WasiLimits {});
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
