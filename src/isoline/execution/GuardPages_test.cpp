// SPDX-License-Identifier: Apache-2.0
// Guard-page mode end to end in the compiled executor (spec §7): guard-page code compiled for a published
// layout, its memories reserved with it, the process's fault handler installed, and every out-of-bounds
// access trapping exactly as the reference's explicit check does. Every case faults on purpose, so every case
// is [guardpages]: it runs apart (isoline_test_guardpages), never under ThreadSanitizer.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ReservedMemoryAllocator.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/ProvidedMemory.hpp>

using isoline::execution::FaultHandler;
using isoline::execution::FaultHandlerConfig;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::guardConfig;
using isoline::execution::testing::HarnessLimits;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::ExternValue;
using isoline::runtime::HostContext;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Limit;
using isoline::runtime::MemoryLayout;
using isoline::runtime::Store;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

constexpr auto Deterministic = ExecutionMode::Deterministic;

/// How a host function ends.
using HostOutcome = std::expected<void, Abrupt>;

/// A memory cap the Capped layout reserves (16 pages), small enough for any test machine.
constexpr auto MemoryCap = uint64_t { 16 } << 16;

/// The harness's limits under the memory cap.
[[nodiscard]] isoline::runtime::StoreLimits cappedLimits() noexcept
{
    auto limits = HarnessLimits;
    limits.maxMemoryBytes = MemoryCap;
    return limits;
}

/// A published layout (MemoryLayoutTable) for the memory cap and the system's page size.
struct PublishedLayout
{
    std::string_view name; ///< The row's name.
    MemoryLayout layout;   ///< The layout.
};

/// Both published layouts: Wasmtime parity (4 GiB, guard 32 MiB: checks elided) and the cap (index checked,
/// offsets folded).
[[nodiscard]] std::vector<PublishedLayout> publishedLayouts()
{
    auto const pageSize = isoline::platform::SystemVirtualMemory {}.pageSize();
    auto layouts = std::vector<PublishedLayout> {};
    for (auto const& row: isoline::runtime::MemoryLayoutTable)
        layouts.push_back(
            { .name = row.name, .layout = isoline::runtime::layoutOf(row.row, MemoryCap, pageSize) });
    return layouts;
}

/// The process's fault handler on the system's interception, with the host target's pinned registers.
[[nodiscard]] std::shared_ptr<FaultHandler> installHandler()
{
    auto handler = FaultHandler::install(FaultHandlerConfig {}, isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    return std::move(*handler);
}

/// An i32 argument.
[[nodiscard]] Value i32(uint32_t bits) noexcept
{
    return I32 { .bits = bits };
}

/// An i64 argument.
[[nodiscard]] Value i64(uint64_t bits) noexcept
{
    return I64 { .bits = bits };
}

/// The trap @p outcome ended with.
template <typename Outcome>
[[nodiscard]] std::optional<TrapCode> trapOf(Outcome const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&outcome.error());
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// Options of a store under the memory cap.
[[nodiscard]] InstanceOptions cappedOptions()
{
    return InstanceOptions { .limits = cappedLimits() };
}

/// @p wat compiled as guard-page code relying on @p layout, in a store whose memories are reserved with it
/// (Require: created).
[[nodiscard]] std::unique_ptr<CompiledInstance> guarded(std::string_view wat,
                                                        MemoryLayout layout,
                                                        std::shared_ptr<FaultHandler> handler,
                                                        InstanceOptions options = cappedOptions())
{
    options.faultHandler = std::move(handler);
    auto created =
        CompiledInstance::create(moduleOf(wat), guardConfig(Deterministic, layout), std::move(options));
    if (!created)
        FAIL(isoline::compiler::describe(created.error()));
    return std::move(*created);
}

/// The reference's run of @p wat's function @p codeIndex.
[[nodiscard]] isoline::execution::testing::ReferenceRun referenceOf(
    std::string_view wat,
    uint32_t codeIndex,
    std::vector<Value> const& arguments,
    InstanceOptions const& options = cappedOptions())
{
    return runReference(moduleOf(wat), codeIndex, arguments, options);
}

/// The successful results @p values.
[[nodiscard]] std::expected<std::vector<Value>, Abrupt> returned(std::vector<Value> values)
{
    return values;
}

/// Imports of one host function "host" "f" of @p type running @p body.
[[nodiscard]] std::function<std::vector<ExternValue>(Store&)> hostImport(
    isoline::binary::FuncType type,
    std::function<HostOutcome(HostContext&, std::span<Value const>, std::span<Value>)> body)
{
    return [type = std::move(type), body = std::move(body)](Store& store) {
        auto const address = store.addHostFunction(
            type,
            isoline::runtime::makeHostFunction([body](HostContext& context,
                                                      std::span<Value const> arguments,
                                                      std::span<Value> results) noexcept -> HostOutcome {
                return body(context, arguments, results);
            }));
        REQUIRE(address.has_value());
        return std::vector { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address } };
    };
}

/// Accesses at the edge of a one-page memory, each after a loop of its own frame, so that the step countdown
/// at the fault differs from the one the function was entered with: the handler must give the trap the
/// countdown of the faulting access, never an earlier one. Today every site's countdown is in the execution
/// state (FaultSiteLocationKind::ExecutionState: translation stores the live countdown before every access
/// that may fault), so the handler writes back what the state holds; the register and frame-slot locations
/// arrive with P5's register-resident countdown (Task 19), and these rows then hold a handler that never
/// reads the site's location. The functions take the index.
constexpr auto EdgeAccesses = std::string_view { R"((module
  (memory 1)
  (func (param i32) (result i32) (local $i i32)
    (loop $l (local.set $i (i32.add (local.get $i) (i32.const 1)))
             (br_if $l (i32.lt_u (local.get $i) (i32.const 5))))
    (i32.load (local.get 0)))
  (func (param i32) (local $i i32)
    (loop $l (local.set $i (i32.add (local.get $i) (i32.const 1)))
             (br_if $l (i32.lt_u (local.get $i) (i32.const 5))))
    (i32.store (local.get 0) (i32.const 7)))
  (func (param i32) (result i32) (local $i i32)
    (loop $l (local.set $i (i32.add (local.get $i) (i32.const 1)))
             (br_if $l (i32.lt_u (local.get $i) (i32.const 5))))
    (i32.load offset=33554428 (local.get 0)))
  (func (param i32) (local $i i32)
    (loop $l (local.set $i (i32.add (local.get $i) (i32.const 1)))
             (br_if $l (i32.lt_u (local.get $i) (i32.const 5))))
    (i32.store offset=33554428 (local.get 0) (i32.const 7)))
  (func (result i32) (i32.const 42)))
)" };

} // namespace

TEST_CASE("GuardPages.guardTrapMatchesTheReferenceExactly", "[guardpages]")
{
    // Loads and stores one past the end, straddling it at end − 1 and end − 2 with size 4, and at offset
    // guard − 4: the fault becomes the reference's Trap{OutOfBoundsMemoryAccess}, with its steps, every
    // frame's stack given back, and the instance callable after. One past the end faults under Wasmtime
    // parity only: Capped checks the index (IndexOnly), so only the straddling and folded-offset rows fault
    // under both.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Access
    {
        char const* name = "";
        uint32_t codeIndex = 0;
        uint32_t index = 0;
    };
    constexpr auto Bytes = uint32_t { 65'536 };
    auto const accesses = std::to_array<Access>({
        { "load one past the end", 0, Bytes },
        { "load at end − 1", 0, Bytes - 1 },
        { "load at end − 2", 0, Bytes - 2 },
        { "store one past the end", 1, Bytes },
        { "store at end − 1", 1, Bytes - 1 },
        { "store at end − 2", 1, Bytes - 2 },
        { "load at offset guard − 4", 2, 0 },
        { "store at offset guard − 4", 3, 0 },
    });
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
        for (auto const& access: accesses)
        {
            INFO(published.name << ": " << access.name);
            REQUIRE(published.layout.guardBytes == uint64_t { 32 } << 20);
            auto const arguments = std::vector { i32(access.index) };
            auto const reference = referenceOf(EdgeAccesses, access.codeIndex, arguments);
            REQUIRE(trapOf(reference.outcome) == TrapCode::OutOfBoundsMemoryAccess);
            auto instance = guarded(EdgeAccesses, published.layout, handler);
            auto const called = instance->call(access.codeIndex, arguments);
            CHECK(called == reference.outcome);
            CHECK(instance->store().used(Limit::Steps) == reference.steps);
            CHECK(instance->store().chargedStackValues() == 0);
            CHECK(instance->call(4, {}) == returned({ i32(42) }));
        }
}

TEST_CASE("GuardPages.straddlingStoreWritesNothing", "[guardpages]")
{
    // An i64.store at bytes − 4 straddles the end: it traps before writing any byte (x86-64's stores are all
    // or nothing), so the last 4 bytes keep what was there.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Straddling = std::string_view { R"((module
  (memory 1)
  (func (i64.store (i32.const 65528) (i64.const 0x1111111122222222)))
  (func (i64.store (i32.const 65532) (i64.const -1)))
  (func (result i32) (i32.load (i32.const 65532))))
)" };
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
    {
        INFO(published.name);
        auto instance = guarded(Straddling, published.layout, handler);
        REQUIRE(instance->call(0, {}).has_value());
        CHECK(trapOf(instance->call(1, {})) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(instance->call(2, {}) == returned({ i32(0x1111'1111) }));
    }
}

TEST_CASE("GuardPages.wrappedIndexUsesTheLowWord", "[guardpages]")
{
    // Wasmtime parity elides the check: the address is base + zext(index). An i32.wrap_i64 of 0x1_0000_0010
    // leaves its upper half in the register, and the access reads the byte at 16, never 4 GiB + 16.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Wrapped = std::string_view { R"((module
  (memory 1)
  (data (i32.const 16) "\5a")
  (func (param i64) (result i32) (i32.load8_u (i32.wrap_i64 (local.get 0)))))
)" };
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
    {
        INFO(published.name);
        auto instance = guarded(Wrapped, published.layout, handler);
        CHECK(instance->call(0, std::vector { i64(0x1'0000'0010) }) == returned({ i32(0x5A) }));
        CHECK(instance->call(0, std::vector { i64(0xFFFF'FFFF'0000'0010) }) == returned({ i32(0x5A) }));
    }
}

TEST_CASE("GuardPages.largestFoldedOffsetStaysPositive", "[guardpages]")
{
    // The largest guard (2 GiB) folds an offset of 2^31 − 8 into the displacement: still positive, so the
    // access lands in the reservation and traps, never below the memory's base.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Folded = std::string_view { R"((module
  (memory 1)
  (func (param i32) (result i32) (i32.load offset=2147483640 (local.get 0))))
)" };
    auto const handler = installHandler();
    auto const layout = MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                       .guardBytes = isoline::runtime::MaximumGuardBytes };
    auto instance = guarded(Folded, layout, handler);
    CHECK(trapOf(instance->call(0, std::vector { i32(0) })) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(trapOf(instance->call(0, std::vector { i32(7) })) == TrapCode::OutOfBoundsMemoryAccess);
}

TEST_CASE("GuardPages.nestedFaultTrapRestoresTheOuterInvocation", "[guardpages]")
{
    // A → host → B faults (a load straddling the end, which faults under both layouts): B's trap reaches the
    // host, which absorbs it; A then continues on its own frame and returns normally, its steps the
    // reference's.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Nesting = std::string_view { R"((module
  (import "host" "f" (func $nested))
  (memory 1)
  (func $a (result i32) (call $nested) (i32.add (i32.load (i32.const 8)) (i32.const 7)))
  (func $b (drop (call $deep (i32.const 4))))
  (func $deep (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (i32.sub (local.get 0) (i32.const 1))))
      (else (i32.load (i32.const 65534))))))
)" };
    auto nestedTraps = std::make_shared<std::vector<std::optional<TrapCode>>>();
    auto const nested =
        [nestedTraps](HostContext& context, std::span<Value const>, std::span<Value>) -> HostOutcome {
        auto const& caller = context.store().moduleInstance(*context.callerInstance());
        nestedTraps->push_back(trapOf(context.invoke(caller.functions[2], {}, {})));
        return {};
    };
    auto const options = InstanceOptions { .limits = cappedLimits(),
                                           .imports = hostImport(isoline::binary::FuncType {}, nested) };
    auto const reference = referenceOf(Nesting, 0, {}, options);
    REQUIRE(reference.outcome == returned({ i32(7) }));
    nestedTraps->clear();
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
    {
        INFO(published.name);
        nestedTraps->clear();
        auto instance = guarded(Nesting, published.layout, handler, options);
        CHECK(instance->call(0, {}) == returned({ i32(7) }));
        CHECK(*nestedTraps == std::vector<std::optional<TrapCode>> { TrapCode::OutOfBoundsMemoryAccess });
        CHECK(instance->store().used(Limit::Steps) == reference.steps);
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("GuardPages.growthMovesTheFaultLine", "[guardpages]")
{
    // A grow by one page between calls: the old fault address now reads 0, and a load straddling the new end
    // faults (under both layouts: Capped checks the index, which is in bounds, so the fault is the guard's).
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Growing = std::string_view { R"((module
  (memory 1 3)
  (func (param i32) (result i32) (i32.load (local.get 0)))
  (func (result i32) (memory.grow (i32.const 1))))
)" };
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
    {
        INFO(published.name);
        auto instance = guarded(Growing, published.layout, handler);
        CHECK(trapOf(instance->call(0, std::vector { i32(65'534) })) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(instance->call(1, {}) == returned({ i32(1) }));
        CHECK(instance->call(0, std::vector { i32(65'534) }) == returned({ i32(0) }));
        CHECK(trapOf(instance->call(0, std::vector { i32(131'070) })) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(trapOf(instance->call(0, std::vector { i32(131'072) })) == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("GuardPages.providedMemoryWithAShortGuardIsRefused", "[guardpages]")
{
    // An embedder's memory declaring a 16 MiB guard where the layout's code relies on 32 MiB: instantiation
    // refuses it (Refusal::Guard) rather than run code that would read past the guard.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto OneMemory =
        std::string_view { R"((module (memory 1) (func (result i32) (i32.load (i32.const 0)))))" };
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
    {
        INFO(published.name);
        auto const code = isoline::execution::testing::compileModule(
            *moduleOf(OneMemory), guardConfig(Deterministic, published.layout), handler);
        REQUIRE(code.has_value());
        auto allocator = isoline::runtime::testing::ProvidedMemoryAllocator {
            uint64_t { 1 } << 16,
            uint64_t { 16 } << 20,
            [](uint64_t) { return isoline::runtime::testing::GrowDecision::Grant; }
        };
        auto store = Store { cappedLimits(),
                             isoline::runtime::StoreServices { .allocator = allocator,
                                                               .guardPageLayout = published.layout,
                                                               .dispatchRows =
                                                                   isoline::runtime::DispatchRows::Kept } };
        auto const bounds = isoline::execution::ThreadStackBounds {};
        auto executor = isoline::execution::CompiledExecutor::create(
            isoline::execution::CompiledExecutorConfig {
                Deterministic, uint64_t { 1 } << 20, published.layout },
            store.limits(),
            bounds);
        REQUIRE(executor.has_value());
        auto const instantiated =
            isoline::runtime::instantiate(store, **executor, moduleOf(OneMemory), *code, {});
        REQUIRE_FALSE(instantiated.has_value());
        CHECK(
            instantiated.error()
            == isoline::runtime::InstantiationError { isoline::runtime::AllocationFailure {
                .kind = isoline::binary::ExternKind::Memory, .reason = isoline::runtime::Refusal::Guard } });
    }
}

TEST_CASE("GuardPages.bulkOperationsTrapBeforeWriting", "[guardpages]")
{
    // memory.fill, memory.copy and memory.init stay checked explicitly in guard mode (the runtime's bulk
    // routines, at no fault site): one running past the end traps as the reference's does, with its steps,
    // before it writes a byte, and the memory's last word keeps what it held.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Bulk = std::string_view { R"((module
  (memory 1)
  (data (i32.const 0) "\11\11\11\11")
  (data (i32.const 65532) "\22\22\22\22")
  (data $d "\01\02\03\04\05\06\07\08")
  (func (memory.fill (i32.const 65532) (i32.const 0xAB) (i32.const 8)))
  (func (memory.copy (i32.const 65532) (i32.const 0) (i32.const 8)))
  (func (memory.init $d (i32.const 65532) (i32.const 0) (i32.const 8)))
  (func (result i32) (i32.load (i32.const 65532))))
)" };
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
        for (auto const codeIndex: { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 2 } })
        {
            INFO(published.name << ": function " << codeIndex);
            auto const reference = referenceOf(Bulk, codeIndex, {});
            REQUIRE(trapOf(reference.outcome) == TrapCode::OutOfBoundsMemoryAccess);
            auto instance = guarded(Bulk, published.layout, handler);
            CHECK(instance->call(codeIndex, {}) == reference.outcome);
            CHECK(instance->store().used(Limit::Steps) == reference.steps);
            CHECK(instance->call(3, {}) == returned({ i32(0x2222'2222) }));
        }
}

TEST_CASE("GuardPages.interruptStillStopsLoops", "[guardpages]")
{
    // P5's interruptStopsCompiledLoops in guard mode, with a guarded access in each loop: an endless loop, a
    // br_table loop and a recursion in a loop each stop within one poll of an interrupt from another thread.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    struct Row
    {
        std::string_view name;
        std::string_view wat;
    };
    auto const rows = std::to_array<Row>({
        { "(loop br 0)", "(module (memory 1) (func (loop $l (drop (i32.load (i32.const 4))) (br $l))))" },
        { "br_table loop",
          "(module (memory 1) (func (local i32) (loop $l (local.set 0 (i32.load (i32.const 0))) "
          "(br_table $l $l (local.get 0)))))" },
        { "self-recursion",
          R"((module (memory 1) (func $rec (param i32)
  (if (local.get 0) (then (call $rec (i32.sub (local.get 0) (i32.add (i32.load (i32.const 0)) (i32.const 1)))))))
  (func (loop $l (call $rec (i32.const 40)) (br $l)))))" },
    });
    auto const handler = installHandler();
    for (auto const& published: publishedLayouts())
        for (auto const& row: rows)
        {
            INFO(published.name << ": " << row.name);
            auto limits = cappedLimits();
            // A bound past which a missing poll ends the guest with another trap rather than a hang.
            limits.maxSteps = uint64_t { 4'000'000'000 };
            auto instance = guarded(row.wat, published.layout, handler, InstanceOptions { .limits = limits });
            auto const codeIndex = static_cast<uint32_t>(moduleOf(row.wat)->module().code.size() - 1);
            auto const interrupter = instance->store().interrupter();
            auto thread = std::thread { [interrupter] {
                std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
                interrupter->interrupt();
            } };
            auto const started = std::chrono::steady_clock::now();
            auto const called = instance->call(codeIndex, {});
            auto const elapsed = std::chrono::steady_clock::now() - started;
            thread.join();
            CHECK(trapOf(called) == TrapCode::Interrupted);
            CHECK(elapsed < std::chrono::seconds { 1 });
        }
}

namespace
{

/// Instantiates guard-page code of @p codeLayout in a store of @p storeLayout, run by an executor configured
/// with @p executorLayout: what each layout contract case breaks one of. Nothing runs, so it works on any
/// host: the handler is on a fake interception with x86-64's pinned registers, and a host without a compiled
/// backend gets an executor of x86-64's frame rule.
void instantiateUnder(MemoryLayout codeLayout,
                      std::optional<MemoryLayout> storeLayout,
                      std::optional<MemoryLayout> executorLayout)
{
    constexpr auto OneMemory =
        std::string_view { "(module (memory 1) (func (result i32) (i32.load (i32.const 0))))" };
    auto interception = isoline::platform::testing::FakeFaultInterception {};
    auto const* const row =
        isoline::compiler::machine::targetRowOf(isoline::compiler::machine::Architecture::X64);
    REQUIRE(row != nullptr);
    auto handler = FaultHandler::install(
        FaultHandlerConfig { .maxCodeRegions = 4, .roles = row->registerRoles }, interception);
    REQUIRE(handler.has_value());
    auto const code = isoline::execution::testing::compileModule(
        *moduleOf(OneMemory), guardConfig(Deterministic, codeLayout), *handler);
    REQUIRE(code.has_value());
    auto virtualMemory = isoline::platform::SystemVirtualMemory {};
    auto allocator = isoline::runtime::ReservedMemoryAllocator { virtualMemory, codeLayout };
    auto store =
        Store { cappedLimits(),
                isoline::runtime::StoreServices { .allocator = allocator,
                                                  .guardPageLayout = storeLayout,
                                                  .dispatchRows = isoline::runtime::DispatchRows::Kept } };
    auto const bounds = isoline::execution::ThreadStackBounds {};
    auto const config =
        isoline::execution::CompiledExecutorConfig { Deterministic, uint64_t { 1 } << 20, executorLayout };
    auto executor =
        isoline::execution::hostFrameRule()
            ? std::move(*isoline::execution::CompiledExecutor::create(config, store.limits(), bounds))
            : isoline::execution::testing::ExecutorInternals::createOnAnyHost(config, bounds);
    REQUIRE(executor != nullptr);
    std::ignore = isoline::runtime::instantiate(store, *executor, moduleOf(OneMemory), *code, {});
}

/// A layout every system's pages divide, and another.
constexpr auto SmallLayout =
    MemoryLayout { .reservationBytes = uint64_t { 1 } << 20, .guardBytes = uint64_t { 1 } << 16 };
constexpr auto OtherLayout =
    MemoryLayout { .reservationBytes = uint64_t { 2 } << 20, .guardBytes = uint64_t { 1 } << 16 };

} // namespace

TEST_CASE("Contract.CompiledExecutor.storeHasTheExecutorsLayout", "[.contract]")
{
    // An executor serving a store whose memories were laid out otherwise than it was told.
    isoline::runtime::testing::endAtContractViolation();
    instantiateUnder(SmallLayout, SmallLayout, std::nullopt);
    FAIL("SURVIVED");
}

TEST_CASE("Contract.CompiledExecutor.guardCodeReliesOnTheStoresLayout", "[.contract]")
{
    // Guard-page code compiled for another layout than the store's: its elided or folded checks would rely on
    // a reach or guard the memories do not have.
    isoline::runtime::testing::endAtContractViolation();
    instantiateUnder(SmallLayout, OtherLayout, OtherLayout);
    FAIL("SURVIVED");
}
