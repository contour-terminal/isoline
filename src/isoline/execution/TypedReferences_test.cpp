// SPDX-License-Identifier: Apache-2.0
//
// Typed function references on compiled code (P5b Decision D8), on the host's backend (x86-64 natively,
// arm64 under arm64-cross): call_ref, ref.as_non_null, br_on_null and br_on_non_null against the reference
// interpreter, in both Spectre modes, and each trap with the instance callable after it.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/RefSlot.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::CompileConfig;
using isoline::compiler::SpectreGuard;
using isoline::compiler::SpeculationBarrier;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I32;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Code indices 0 to 2 are $double, $triple and $pick; the cases follow, from 3.
constexpr auto Wat = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (table $t 2 funcref)
  (elem declare func $double $triple)
  (func $double (type $unary) (i32.mul (local.get 0) (i32.const 2)))
  (func $triple (type $unary) (i32.mul (local.get 0) (i32.const 3)))
  (func $pick (param $which i32) (result (ref null $unary))
    (if (result (ref null $unary)) (i32.eqz (local.get $which))
      (then (ref.null $unary))
      (else (select (result (ref null $unary)) (ref.func $double) (ref.func $triple)
                    (i32.eq (local.get $which) (i32.const 1))))))
  ;; 3: call_ref of $pick's reference.
  (func (param $which i32) (param $x i32) (result i32)
    (call_ref $unary (local.get $x) (call $pick (local.get $which))))
  ;; 4: ref.as_non_null, then call_ref of the non-null reference.
  (func (param $which i32) (param $x i32) (result i32)
    (call_ref $unary (local.get $x) (ref.as_non_null (call $pick (local.get $which)))))
  ;; 5: br_on_null: -1 for a null; else the non-null value it passes on, called.
  (func (param $which i32) (param $x i32) (result i32)
    (block $null
      (return (call_ref $unary (local.get $x) (br_on_null $null (call $pick (local.get $which))))))
    (i32.const -1))
  ;; 6: br_on_non_null: the reference it branches with, called; -2 where it falls through without it.
  (func (param $which i32) (param $x i32) (result i32) (local $f (ref null $unary))
    (local.set $f (block $some (result (ref $unary))
      (br_on_non_null $some (call $pick (local.get $which)))
      (return (i32.const -2))))
    (call_ref $unary (local.get $x) (local.get $f)))
  ;; 7: a non-defaultable local, written before it is read.
  (func (param $x i32) (result i32) (local $f (ref $unary))
    (local.set $f (ref.func $triple))
    (call_ref $unary (local.get $x) (local.get $f)))
))" };

/// The trap @p outcome ended with.
template <typename Outcome>
[[nodiscard]] std::optional<TrapCode> trapOf(Outcome const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&outcome.error());
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// The code of @p wat compiled for the host in Deterministic mode under @p spectre (Require: created).
[[nodiscard]] std::unique_ptr<CompiledInstance> compiledOf(std::string_view wat, SpectreGuard spectre)
{
    auto const host = hostConfig(ExecutionMode::Deterministic, {});
    auto created = CompiledInstance::create(moduleOf(wat),
                                            CompileConfig { host.target, host.mode, spectre, host.limits });
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// Each case's call of @p which and @p x on @p instance computes what the reference interpreter does.
void matchesTheReference(CompiledInstance& instance, uint32_t function, int32_t which, int32_t x)
{
    CAPTURE(function, which, x);
    auto const arguments =
        std::vector<Value> { I32 { static_cast<uint32_t>(which) }, I32 { static_cast<uint32_t>(x) } };
    auto const expected = runReference(moduleOf(Wat), function, arguments);
    auto const actual = instance.call(function, arguments);
    REQUIRE(actual.has_value() == expected.outcome.has_value());
    if (actual.has_value())
        CHECK(*actual == *expected.outcome);
    else
        CHECK(trapOf(actual) == trapOf(expected.outcome));
}

constexpr auto SpectreModes = { SpectreGuard::Enabled, SpectreGuard::Disabled };

} // namespace

TEST_CASE("TypedReferences.callRefTrapsOnNull")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    for (auto const spectre: SpectreModes)
    {
        auto instance = compiledOf(Wat, spectre);
        CHECK(trapOf(instance->call(3, std::vector<Value> { I32 { 0 }, I32 { 7 } }))
              == TrapCode::NullFunctionReference);
        // The instance stays callable after the trap, through the same call_ref.
        CHECK(instance->call(3, std::vector<Value> { I32 { 1 }, I32 { 7 } })
              == std::vector<Value> { I32 { 14 } });
        CHECK(instance->call(3, std::vector<Value> { I32 { 2 }, I32 { 7 } })
              == std::vector<Value> { I32 { 21 } });
        for (auto const which: { 0, 1, 2 })
            matchesTheReference(*instance, 3, which, -5);
    }
}

TEST_CASE("TypedReferences.refAsNonNullTraps")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    for (auto const spectre: SpectreModes)
    {
        auto instance = compiledOf(Wat, spectre);
        CHECK(trapOf(instance->call(4, std::vector<Value> { I32 { 0 }, I32 { 7 } }))
              == TrapCode::NullReference);
        CHECK(instance->call(4, std::vector<Value> { I32 { 2 }, I32 { 7 } })
              == std::vector<Value> { I32 { 21 } });
        for (auto const which: { 0, 1, 2 })
            matchesTheReference(*instance, 4, which, 11);
    }
}

TEST_CASE("TypedReferences.brOnNullPassesTheNonNullValue")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    for (auto const spectre: SpectreModes)
    {
        auto instance = compiledOf(Wat, spectre);
        CHECK(instance->call(5, std::vector<Value> { I32 { 0 }, I32 { 7 } })
              == std::vector<Value> { I32 { static_cast<uint32_t>(-1) } });
        CHECK(instance->call(5, std::vector<Value> { I32 { 1 }, I32 { 7 } })
              == std::vector<Value> { I32 { 14 } });
        CHECK(instance->call(6, std::vector<Value> { I32 { 0 }, I32 { 7 } })
              == std::vector<Value> { I32 { static_cast<uint32_t>(-2) } });
        CHECK(instance->call(6, std::vector<Value> { I32 { 2 }, I32 { 7 } })
              == std::vector<Value> { I32 { 21 } });
        for (auto const function: { 5U, 6U })
            for (auto const which: { 0, 1, 2 })
                matchesTheReference(*instance, function, which, 9);
        CHECK(instance->call(7, std::vector<Value> { I32 { 5 } }) == std::vector<Value> { I32 { 15 } });
    }
}

TEST_CASE("TypedReferences.dispatchedHostCallsReachTheirOwnFunction")
{
    // Every call that goes through a dispatch row reaches a host function by the function address its row
    // holds (FunctionDispatch::address, P5b-a flat dispatch T1): call_indirect, return_call_indirect,
    // call_ref, and call and return_call of an import, each to two host functions that differ in what they
    // compute, so that the other's address, or another row's, shows. Under every Spectre mode: no clamp, the
    // clamps alone, and the clamps each followed by a barrier (arm64's csdb; x86-64 ignores it).
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    // Code indices: 0 call_indirect, 1 return_call_indirect, 2 call_ref of the element's function, 3 call and
    // 4 return_call of $triple, 5 call and 6 return_call of $double. Table element 0 is $triple, 1 $double.
    constexpr auto Hosts = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (import "host" "triple" (func $triple (type $unary)))
  (import "host" "double" (func $double (type $unary)))
  (table $t 2 funcref)
  (elem (table $t) (i32.const 0) func $triple $double)
  (func (param $element i32) (param $x i32) (result i32)
    (call_indirect $t (type $unary) (local.get $x) (local.get $element)))
  (func (param $element i32) (param $x i32) (result i32)
    (return_call_indirect $t (type $unary) (local.get $x) (local.get $element)))
  (func (param $element i32) (param $x i32) (result i32)
    (call_ref $unary (local.get $x)
      (select (result (ref $unary)) (ref.func $triple) (ref.func $double) (i32.eqz (local.get $element)))))
  (func (param $element i32) (param $x i32) (result i32) (call $triple (local.get $x)))
  (func (param $element i32) (param $x i32) (result i32) (return_call $triple (local.get $x)))
  (func (param $element i32) (param $x i32) (result i32) (call $double (local.get $x)))
  (func (param $element i32) (param $x i32) (result i32) (return_call $double (local.get $x)))
))" };
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const hostOf = [&store](uint32_t factor) {
            auto const address = store.addHostFunction(
                isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                            .results = { isoline::binary::I32 } },
                isoline::runtime::makeHostFunction([factor](isoline::runtime::HostContext& /*context*/,
                                                            std::span<Value const> arguments,
                                                            std::span<Value> results) noexcept
                                                       -> std::expected<void, isoline::runtime::Abrupt> {
                    results[0] = I32 { factor * std::get<I32>(arguments[0]).bits };
                    return {};
                }));
            REQUIRE(address.has_value());
            return isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                   .address = *address };
        };
        return std::vector { hostOf(3), hostOf(2) };
    };
    struct Mode
    {
        SpectreGuard spectre;
        SpeculationBarrier barrier;
    };
    for (auto const mode:
         { Mode { .spectre = SpectreGuard::Disabled, .barrier = SpeculationBarrier::None },
           Mode { .spectre = SpectreGuard::Enabled, .barrier = SpeculationBarrier::None },
           Mode { .spectre = SpectreGuard::Enabled, .barrier = SpeculationBarrier::AfterClamp } })
    {
        CAPTURE(static_cast<int>(mode.spectre), static_cast<int>(mode.barrier));
        auto const host = hostConfig(ExecutionMode::Deterministic, {});
        auto const config =
            CompileConfig { host.target, host.mode,          mode.spectre,  host.limits, host.boundsMode,
                            host.layout, host.observerPolls, host.features, mode.barrier };
        auto created = CompiledInstance::create(moduleOf(Hosts), config, options);
        REQUIRE(created.has_value());
        auto& instance = **created;
        auto const called = [&](uint32_t function, uint32_t element) {
            CAPTURE(function, element);
            return instance.call(function, std::vector<Value> { I32 { element }, I32 { 7 } });
        };
        for (auto const function: { 0U, 1U, 2U })
        {
            CHECK(called(function, 0) == std::vector<Value> { I32 { 21 } });
            CHECK(called(function, 1) == std::vector<Value> { I32 { 14 } });
        }
        for (auto const function: { 3U, 4U })
            CHECK(called(function, 0) == std::vector<Value> { I32 { 21 } });
        for (auto const function: { 5U, 6U })
            CHECK(called(function, 0) == std::vector<Value> { I32 { 14 } });
    }
}

namespace
{
/// How many slots of @p store's tables, every table's, hold anything but the slot the store makes of their
/// reference (runtime::Store::slotOf()): a row other than their word's.
[[nodiscard]] std::size_t staleSlotsOf(isoline::runtime::Store const& store)
{
    auto stale = std::size_t { 0 };
    for (auto const address: std::views::iota(isoline::runtime::TableAddr { 0 },
                                              static_cast<isoline::runtime::TableAddr>(store.tableCount())))
        stale += static_cast<std::size_t>(std::ranges::count_if(
            store.table(address).slots(),
            [&store](isoline::runtime::RefSlot const& slot) { return slot != store.slotOf(slot.ref()); }));
    return stale;
}
} // namespace

TEST_CASE("TypedReferences.everyTableWriterLeavesItsRow")
{
    // A table slot holds its reference's word and its function's dispatch row (runtime::RefSlot, P5b-a flat
    // dispatch T3), and call_indirect jumps through the row: every writer leaves each slot's row its word's.
    // Each writer runs, then every table of the store is swept, then a call_indirect through the slot it
    // wrote reaches the function written: an active segment at instantiation, table.set, table.fill,
    // table.copy (both directions of an overlap), table.grow, table.init, the stubs on an imported table (set
    // and copy), the embedder's write of a host function's reference, and table.set of null, which traps
    // UninitializedElement. Under every Spectre mode, since storeRef clamps the row's address.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    // Code indices: 0 calls through $t, 1 through $imported; 2 table.set $t of $add1, 3 table.fill $t of
    // $triple, 4 table.copy $t of one slot, 5 table.grow $t by one $add1, 6 table.init $t from $passive,
    // 7 table.set $imported of $double, 8 table.copy $imported from $t, 9 table.set $t of null, 10 table.copy
    // $t of two overlapping slots; 11 $double, 12 $add1.
    constexpr auto Writers = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (import "host" "triple" (func $triple (type $unary)))
  (import "host" "table" (table $imported 4 funcref))
  (table $t 4 funcref)
  (elem (table $t) (i32.const 0) func $double)
  (elem $passive func $triple $double $add1)
  (func (param $i i32) (param $x i32) (result i32)
    (call_indirect $t (type $unary) (local.get $x) (local.get $i)))
  (func (param $i i32) (param $x i32) (result i32)
    (call_indirect $imported (type $unary) (local.get $x) (local.get $i)))
  (func (param $i i32) (param $j i32) (result i32)
    (table.set $t (local.get $i) (ref.func $add1)) (i32.const 0))
  (func (param $i i32) (param $j i32) (result i32)
    (table.fill $t (local.get $i) (ref.func $triple) (i32.const 1)) (i32.const 0))
  (func (param $i i32) (param $j i32) (result i32)
    (table.copy $t $t (local.get $i) (local.get $j) (i32.const 1)) (i32.const 0))
  (func (param $i i32) (param $j i32) (result i32)
    (table.grow $t (ref.func $add1) (i32.const 1)))
  (func (param $i i32) (param $j i32) (result i32)
    (table.init $t $passive (local.get $i) (local.get $j) (i32.const 1)) (i32.const 0))
  (func (param $i i32) (param $j i32) (result i32)
    (table.set $imported (local.get $i) (ref.func $double)) (i32.const 0))
  (func (param $i i32) (param $j i32) (result i32)
    (table.copy $imported $t (local.get $i) (local.get $j) (i32.const 1)) (i32.const 0))
  (func (param $i i32) (param $j i32) (result i32)
    (table.set $t (local.get $i) (ref.null func)) (i32.const 0))
  (func (param $i i32) (param $j i32) (result i32)
    (table.copy $t $t (local.get $i) (local.get $j) (i32.const 2)) (i32.const 0))
  (func $double (type $unary) (i32.mul (local.get 0) (i32.const 2)))
  (func $add1 (type $unary) (i32.add (local.get 0) (i32.const 1)))
))" };
    auto importedTable = isoline::runtime::TableAddr { 0 };
    auto tripleAddress = isoline::runtime::FuncAddr { 0 };
    auto options = InstanceOptions {};
    options.imports = [&importedTable, &tripleAddress](isoline::runtime::Store& store) {
        auto const triple = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                        .results = { isoline::binary::I32 } },
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> arguments,
                   std::span<Value> results) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
                    results[0] = I32 { 3 * std::get<I32>(arguments[0]).bits };
                    return {};
                }));
        REQUIRE(triple.has_value());
        tripleAddress = *triple;
        auto const table = store.addTable(
            isoline::binary::TableType { .element = isoline::binary::FuncRef,
                                         .limits = { .min = 4,
                                                     .max = std::nullopt,
                                                     .addressType = isoline::binary::AddressType::I32 } },
            isoline::runtime::nullReference(
                isoline::binary::HeapType { .kind = isoline::binary::AbstractHeapType::Func }));
        REQUIRE(table.has_value());
        importedTable = *table;
        return std::vector {
            isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *triple },
            isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Table, .address = *table }
        };
    };
    struct Mode
    {
        SpectreGuard spectre;
        SpeculationBarrier barrier;
    };
    for (auto const mode:
         { Mode { .spectre = SpectreGuard::Disabled, .barrier = SpeculationBarrier::None },
           Mode { .spectre = SpectreGuard::Enabled, .barrier = SpeculationBarrier::None },
           Mode { .spectre = SpectreGuard::Enabled, .barrier = SpeculationBarrier::AfterClamp } })
    {
        CAPTURE(static_cast<int>(mode.spectre), static_cast<int>(mode.barrier));
        auto const host = hostConfig(ExecutionMode::Deterministic, {});
        auto const config =
            CompileConfig { host.target, host.mode,          mode.spectre,  host.limits, host.boundsMode,
                            host.layout, host.observerPolls, host.features, mode.barrier };
        auto created = CompiledInstance::create(moduleOf(Writers), config, options);
        REQUIRE(created.has_value());
        auto& instance = **created;
        auto& store = instance.store();
        REQUIRE(store.dispatchRows() != nullptr);
        auto const run = [&](uint32_t function, uint32_t i, uint32_t j) {
            CAPTURE(function, i, j);
            return instance.call(function, std::vector<Value> { I32 { i }, I32 { j } });
        };
        // Through table $t (code 0) or $imported (code 1), slot @p i, of 7.
        auto const through = [&](uint32_t table, uint32_t i) {
            return run(table, i, 7);
        };
        auto const reaches = [](int32_t value) {
            return std::vector<Value> { I32 { static_cast<uint32_t>(value) } };
        };
        // The active segment, at instantiation: slot 0 is $double; the others null, without a row.
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 0) == reaches(14));
        CHECK(trapOf(through(0, 1)) == TrapCode::UninitializedElement);
        // table.set, table.fill, table.copy, table.grow, table.init: each then a call through the slot.
        REQUIRE(run(2, 1, 0).has_value());
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 1) == reaches(8));
        REQUIRE(run(3, 2, 0).has_value());
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 2) == reaches(21));
        REQUIRE(run(4, 3, 0).has_value());
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 3) == reaches(14));
        CHECK(run(5, 0, 0) == reaches(4));
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 4) == reaches(8));
        REQUIRE(run(6, 0, 2).has_value()); // $passive[2], $add1, into slot 0
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 0) == reaches(8));
        // Overlapping copies, downwards and upwards: slots 0..4 are $add1 $add1 $triple $double $add1.
        REQUIRE(run(10, 1, 2).has_value()); // 1, 2 <- 2, 3: $add1 $triple $double $double $add1
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 1) == reaches(21));
        CHECK(through(0, 2) == reaches(14));
        REQUIRE(run(10, 3, 2).has_value()); // 3, 4 <- 2, 3: $add1 $triple $double $double $double
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(0, 4) == reaches(14));
        // The imported table, written through the stubs.
        REQUIRE(run(7, 0, 0).has_value());
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(1, 0) == reaches(14));
        REQUIRE(run(8, 1, 1).has_value()); // $imported[1] <- $t[1], $triple
        CHECK(staleSlotsOf(store) == 0);
        CHECK(through(1, 1) == reaches(21));
        // The embedder's write of a host function's reference, as api::Store::tableSet() makes it, its heap
        // whatever the host named: a host function reached through its row.
        auto& imported = store.table(importedTable);
        imported.slots()[2] = store.slotOf(isoline::runtime::Ref {
            .kind = isoline::runtime::RefKind::Func,
            .heap = isoline::binary::HeapType { .kind = isoline::binary::AbstractHeapType::Concrete,
                                                .typeIndex = 9 },
            .address = tripleAddress });
        CHECK(staleSlotsOf(store) == 0);
        CHECK(
            imported.element(2).heap
            == isoline::binary::HeapType { .kind = isoline::binary::AbstractHeapType::Func, .typeIndex = 0 });
        CHECK(through(1, 2) == reaches(21));
        // table.set of null: the slot loses its row, and a call through it traps naming the slot.
        REQUIRE(run(9, 2, 0).has_value());
        CHECK(staleSlotsOf(store) == 0);
        auto const trapped = through(0, 2);
        REQUIRE(trapOf(trapped) == TrapCode::UninitializedElement);
        CHECK(std::get<Trap>(trapped.error()).subject == 2);
    }
}
