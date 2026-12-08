// SPDX-License-Identifier: Apache-2.0
//
// Shared memories in guard mode (the threads proposal in compiled code, D4 and D9): a shared memory reserves
// the memory32 index range and the guard, so its accesses, atomic ones among them, leave the bounds check to
// their fault; the fault handler turns every fault in its reservation into the guest's trap, a racing grow's
// committed bytes included; and an atomic access checks its alignment first, so an unaligned access past the
// length traps UnalignedAtomic, as the AtomicTrapOrderTable orders it.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/Contract.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/ModuleAccess.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/testing/RequireGuardPages.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::api::Engine;
using isoline::api::EngineConfig;
using isoline::api::ExecutionEngine;
using isoline::api::HeapMemoryAllocator;
using isoline::api::Imports;
using isoline::api::Instance;
using isoline::api::MemoryType;
using isoline::api::Module;
using isoline::api::SharedMemory;
using isoline::api::Sharing;
using isoline::api::Store;
using isoline::api::TrapCode;
using isoline::api::testing::contract::callI32;

namespace
{

constexpr auto PageBytes = uint32_t { 65'536 };

/// The compiled engine with threads in guard mode under @p row's published layout, on the process's fault
/// handler, for this CPU.
[[nodiscard]] Engine sharedGuardEngine(isoline::runtime::LayoutRow row)
{
    auto config =
        EngineConfig { .features = isoline::api::compiledPart(FeatureSet::wasm3().with(Feature::Threads)),
                       .engine = ExecutionEngine::Compiled };
    config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
    config.guardPages = isoline::api::GuardPageMode {
        .layout = isoline::runtime::layoutOf(
            row, uint64_t { 1 } << 20, isoline::platform::SystemVirtualMemory {}.pageSize()),
        .faultHandler = isoline::api::testing::sharedFaultHandler(),
    };
    return Engine { std::move(config) };
}

/// The module @p text in the text format, loaded by @p engine.
[[nodiscard]] Module loadText(Engine const& engine, std::string_view text)
{
    auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto loaded = engine.load(*bytes);
    REQUIRE(loaded.has_value());
    return *loaded;
}

/// A guest of env.mem, a shared memory of 1 to 64 pages: a plain load and every kind of atomic access, each
/// of the address it is given.
constexpr auto Accessor = std::string_view { R"((module (import "env" "mem" (memory 1 64 shared))
  (func (export "load") (param i32) (result i32) (i32.load (local.get 0)))
  (func (export "store") (param i32) (result i32) (i32.store (local.get 0) (i32.const 7)) (i32.const 0))
  (func (export "atomicLoad") (param i32) (result i32) (i32.atomic.load (local.get 0)))
  (func (export "atomicStore") (param i32) (result i32) (i32.atomic.store (local.get 0) (i32.const 7)) (i32.const 0))
  (func (export "add") (param i32) (result i32) (i32.atomic.rmw.add (local.get 0) (i32.const 1)))
  (func (export "or") (param i32) (result i32) (i32.atomic.rmw.or (local.get 0) (i32.const 1)))
  (func (export "cmpxchg") (param i32) (result i32)
    (i32.atomic.rmw.cmpxchg (local.get 0) (i32.const 0) (i32.const 1))))
)" };

/// Every function of Accessor.
constexpr auto AccessorFunctions =
    std::to_array<std::string_view>({ "load", "store", "atomicLoad", "atomicStore", "add", "or", "cmpxchg" });

/// One store on this thread holding an instance of Accessor over a shared memory of its own.
struct SharedGuest
{
    Engine engine;
    std::expected<isoline::api::ThreadPreparation, isoline::api::PrepareError> preparation =
        engine.prepareThread();
    SharedMemory memory = sharedMemoryOf(engine);
    Module module = loadText(engine, Accessor);
    HeapMemoryAllocator allocator {};
    Store store { engine, allocator };
    Instance instance = instantiated(store, module, memory);

    explicit SharedGuest(isoline::runtime::LayoutRow row): engine { sharedGuardEngine(row) } {}

    /// The trap of @p name at @p address; none where it returns.
    [[nodiscard]] std::optional<TrapCode> trapOf(std::string_view name, uint32_t address) const
    {
        auto const called = callI32(instance, name, std::array { address });
        if (called)
            return std::nullopt;
        auto const* const trap = std::get_if<isoline::api::Trap>(&called.error().detail);
        REQUIRE(trap != nullptr);
        return trap->code;
    }

  private:
    [[nodiscard]] static SharedMemory sharedMemoryOf(Engine const& engine)
    {
        auto created = SharedMemory::create(
            engine, MemoryType { .limits = { .min = 1, .max = 64 }, .sharing = Sharing::Shared });
        REQUIRE(created.has_value());
        return std::move(*created);
    }

    [[nodiscard]] static Instance instantiated(Store& store, Module const& module, SharedMemory const& memory)
    {
        auto imports = Imports {};
        imports.define("env", "mem", memory);
        auto instance = store.instantiate(module, imports);
        REQUIRE(instance.has_value());
        return std::move(*instance);
    }
};

} // namespace

TEST_CASE("GuardMode.sharedPastLengthFaultsToTrap", "[guardpages][atomics]")
{
    // Under a layout that caps the reservation (an unshared memory's index is compared there) and under
    // Wasmtime's, a shared memory's accesses are fault sites: one past the length faults on an uncommitted
    // page of its reservation and traps OutOfBoundsMemoryAccess, plain and atomic alike; the last word in
    // bounds is read and written; and a grow moves the line.
    isoline::execution::testing::requireGuardPageCode();
    auto const row =
        GENERATE(isoline::runtime::LayoutRow::Capped, isoline::runtime::LayoutRow::WasmtimeParity);
    auto guest = SharedGuest { row };
    REQUIRE(guest.preparation.has_value());
    auto const* const code = dynamic_cast<isoline::execution::CompiledModuleCode const*>(
        isoline::api::testing::ModuleAccess::codeOf(guest.module).get());
    REQUIRE(code != nullptr);
    // A plain store is a fault site only where a store faults before it writes (x86-64); where it may tear
    // (arm64), a store wider than a byte keeps its explicit check (runtime::StoreFaultAtomicity), and an
    // atomic one, being aligned, cannot straddle into the guard.
    auto const storesFault =
        isoline::runtime::storeFaultAtomicityOf(
            isoline::compiler::machine::platformArchitectureOf(code->compiled().config.target.architecture))
        == isoline::runtime::StoreFaultAtomicity::AllOrNothing;
    CHECK(code->compiled().faultSites.size() >= AccessorFunctions.size() - (storesFault ? 0 : 1));
    for (auto const name: AccessorFunctions)
    {
        INFO(name);
        CHECK(guest.trapOf(name, PageBytes) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(guest.trapOf(name, PageBytes - 4) == std::nullopt);
        // Far past it, at the end of the memory32 index range: still in the reservation, still a trap.
        CHECK(guest.trapOf(name, 0xFFFF'FFFCU) == TrapCode::OutOfBoundsMemoryAccess);
    }
    REQUIRE(guest.memory.grow(1).has_value());
    for (auto const name: AccessorFunctions)
    {
        INFO(name);
        CHECK(guest.trapOf(name, PageBytes) == std::nullopt);
        CHECK(guest.trapOf(name, 2 * PageBytes) == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("GuardMode.unalignedOutOfBoundsAtomicTrapsInTableOrder", "[guardpages][atomics]")
{
    // D9: an atomic access that is both unaligned and past the length traps UnalignedAtomic, the
    // AtomicTrapOrderTable's first check, made inline before the access whose fault would be its bounds
    // trap; aligned, the same address traps OutOfBoundsMemoryAccess.
    isoline::execution::testing::requireGuardPageCode();
    auto guest = SharedGuest { isoline::runtime::LayoutRow::Capped };
    REQUIRE(guest.preparation.has_value());
    // The trap of an access both unaligned and past the length, as the table orders its checks.
    constexpr auto UnalignedOutOfBounds = isoline::runtime::firstFailedAtomicCheck(
        isoline::runtime::AtomicAddressUse::Access, [](isoline::runtime::AtomicCheck check) {
            return check == isoline::runtime::AtomicCheck::Alignment
                   || check == isoline::runtime::AtomicCheck::Bounds;
        });
    static_assert(UnalignedOutOfBounds.has_value());
    for (auto const name: { "atomicLoad", "atomicStore", "add", "or", "cmpxchg" })
    {
        INFO(name);
        CHECK(guest.trapOf(name, PageBytes + 2) == *UnalignedOutOfBounds);
        CHECK(guest.trapOf(name, 0xFFFF'FFFEU) == *UnalignedOutOfBounds);
        CHECK(guest.trapOf(name, PageBytes + 4) == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("GuardMode.sharedGrowRacingAFaultIsTheGuestsTrap", "[guardpages][atomics][threading]")
{
    // Another thread grows the shared memory page by page while this one accesses the first byte past the
    // length it last saw: each access either lands in the bytes the grow committed or faults before them, and
    // the fault is the guest's trap even where the grow committed the page between the fault and the
    // handler's look (FaultClassification.aSharedMemorysFaultTrapsAnywhereInItsReservation). Never a crash,
    // never another trap.
    isoline::execution::testing::requireGuardPageCode();
    auto guest = SharedGuest { isoline::runtime::LayoutRow::Capped };
    REQUIRE(guest.preparation.has_value());
    auto done = std::atomic<bool> { false };
    auto grower = std::thread { [&] {
        while (guest.memory.grow(1).has_value())
            std::this_thread::sleep_for(std::chrono::microseconds { 200 });
        done.store(true, std::memory_order_release);
    } };
    auto traps = 0;
    auto reads = 0;
    auto others = 0;
    // Bounded, so that a grower that stops early cannot hang the case: 63 grows of 200 µs take far fewer.
    constexpr auto MaximumAttempts = 2'000'000;
    for (auto const attempt: std::views::iota(0, MaximumAttempts))
    {
        if (done.load(std::memory_order_acquire))
            break;
        auto const address = static_cast<uint32_t>(guest.memory.sizeBytes());
        auto const name = AccessorFunctions[static_cast<std::size_t>(attempt) % AccessorFunctions.size()];
        auto const trap = guest.trapOf(name, address);
        if (!trap)
            ++reads;
        else if (*trap == TrapCode::OutOfBoundsMemoryAccess)
            ++traps;
        else
            ++others;
    }
    grower.join();
    INFO("reads " << reads << ", traps " << traps);
    CHECK(others == 0);
    // Both sides of the race: accesses that landed in bytes a grow committed, and ones that faulted first.
    CHECK(reads > 0);
    CHECK(traps > 0);
    CHECK(guest.memory.sizeBytes() == uint64_t { 64 } * PageBytes);
}
