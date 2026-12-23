// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iostream>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/translation/Atomics.hpp>
#include <isoline/compiler/translation/MemoryTranslation.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SyntheticFrames.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/WaiterTable.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/runtime/testing/TableElements.hpp>

using isoline::compiler::ExecutionState;
using isoline::compiler::FloatRoundOperation;
using isoline::compiler::InstanceContext;
using isoline::compiler::PendingKind;
using isoline::compiler::RuntimeStub;
using isoline::compiler::StubSucceeded;
using isoline::execution::operandCountOf;
using isoline::execution::rowOf;
using isoline::execution::RuntimeStubTable;
using isoline::execution::Settles;
using isoline::execution::StubEntry;
using isoline::execution::StubStatus;
using isoline::execution::testing::callStub;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::HarnessLimits;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::BudgetState;
using isoline::runtime::HostFailure;
using isoline::runtime::PollSite;
using isoline::runtime::StoreLimits;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::PollCounter;

namespace
{

constexpr auto Deterministic = isoline::runtime::ExecutionMode::Deterministic;

/// A store with a memory of one page, a table of 4 slots, a passive data and a passive element segment.
constexpr auto StubModule = std::string_view { R"((module
  (memory 1)
  (table 4 funcref)
  (data "abcdefgh")
  (elem func $f)
  (func $f))
)" };

/// HarnessLimits as @p adjust changes them.
template <typename Adjust>
[[nodiscard]] StoreLimits harnessLimitsWith(Adjust const& adjust)
{
    auto limits = isoline::execution::testing::HarnessLimits;
    adjust(limits);
    return limits;
}

/// The status word of a stub that left its Abrupt pending.
constexpr auto Pending = uint64_t { std::to_underlying(StubStatus::Pending) };

/// An instance of @p wat for calling stubs directly.
std::unique_ptr<CompiledInstance> instanceOf(std::string_view wat, InstanceOptions options = {})
{
    auto created = CompiledInstance::create(moduleOf(wat), hostConfig(Deterministic, {}), std::move(options));
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// Calls @p stub with @p words within @p instance's lent budget, then checks the lease is lent again.
/// @return The stub's result.
isoline::compiler::StubResult runStub(CompiledInstance& instance,
                                      RuntimeStub stub,
                                      std::vector<uint64_t> const& words)
{
    auto result = isoline::compiler::StubResult {};
    auto budget = BudgetState::Settled;
    instance.lent([&](ExecutionState& state, InstanceContext const& context) {
        result = callStub(rowOf(stub).entry, state, context, words);
        budget = instance.store().budgetState();
    });
    // Whatever the stub returned, generated code goes on (or leaves) under a lease.
    CHECK(budget == BudgetState::Lent);
    return result;
}

/// The trap @p instance's record holds for the stub that returned Pending last.
std::optional<TrapCode> pendingTrapOf(CompiledInstance& instance)
{
    auto const& abrupt = instance.record().abrupt;
    if (!abrupt)
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&*abrupt);
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// A stub translation calls outside MemoryTranslation's StubCallTable, and the operand words it passes.
struct OwnOperands
{
    RuntimeStub stub;     ///< The stub.
    std::size_t operands; ///< Its operand words.
};

/// Every stub outside StubCallTable: PollSlow takes its site, CallHost the function, FloatRound the operation
/// and the bits, Throw the tag's index, ThrowReference the exnref's word, VectorFusedMultiplyAdd the
/// operation and a half of each of its three vectors, VectorSwizzle the vector's halves and a half of the
/// indices, TypedHostFailed none (the thunk's Abrupt waits in the state's TypedHostFrame), AllocateObject and
/// BulkArray their opcode and its two immediates (their operands wait in the host scratch), and CastSlow the
/// two TypeIds.
constexpr auto OwnOperandCounts = std::to_array<OwnOperands>({
    { .stub = RuntimeStub::PollSlow, .operands = 1 },
    { .stub = RuntimeStub::CallHost, .operands = 1 },
    { .stub = RuntimeStub::FloatRound, .operands = 2 },
    { .stub = RuntimeStub::Throw, .operands = 1 },
    { .stub = RuntimeStub::ThrowReference, .operands = 1 },
    { .stub = RuntimeStub::VectorFusedMultiplyAdd, .operands = 4 },
    { .stub = RuntimeStub::VectorSwizzle, .operands = 3 },
    { .stub = RuntimeStub::TypedHostFailed, .operands = 0 },
    { .stub = RuntimeStub::AllocateObject, .operands = 3 },
    { .stub = RuntimeStub::BulkArray, .operands = 3 },
    { .stub = RuntimeStub::CastSlow, .operands = 2 },
    { .stub = RuntimeStub::CopyElements, .operands = 3 },
});

} // namespace

TEST_CASE("RuntimeStubs.tableIsComplete")
{
    // One row per RuntimeStub, each taking the operands translation passes it (MemoryTranslation's
    // StubCallTable: its indices, then its WebAssembly operands, a shared stub as its row; an atomic stub as
    // AtomicStubTable says; the rest as OwnOperandCounts lists them).
    auto names = std::set<std::string_view> {};
    auto entries = std::set<void const*> {};
    for (auto const& row: RuntimeStubTable)
    {
        CAPTURE(row.name);
        CHECK(!row.name.empty());
        names.insert(row.name);
        auto const* entry = isoline::execution::entryAddress(row.entry);
        CHECK(entry != nullptr);
        entries.insert(entry);
        CHECK(isoline::execution::stubEntries()[static_cast<std::size_t>(row.stub)] == entry);
        auto const call = std::ranges::find(isoline::compiler::translation::StubCallTable,
                                            row.stub,
                                            &isoline::compiler::translation::StubCallRow::stub);
        auto expected = std::size_t { 0 };
        if (call != isoline::compiler::translation::StubCallTable.end())
            expected = isoline::compiler::translation::indexCountOf(call->indices) + call->operands;
        else if (auto const shared =
                     std::ranges::find(isoline::compiler::translation::StubCallTable,
                                       row.stub,
                                       &isoline::compiler::translation::StubCallRow::sharedStub);
                 shared != isoline::compiler::translation::StubCallTable.end())
            expected = isoline::compiler::translation::indexCountOf(shared->indices) + shared->operands;
        else if (auto const atomic = std::ranges::find(isoline::compiler::translation::AtomicStubTable,
                                                       row.stub,
                                                       &isoline::compiler::translation::AtomicStubRow::stub);
                 atomic != isoline::compiler::translation::AtomicStubTable.end())
            expected = atomic->operands + isoline::compiler::translation::AtomicStubImmediates;
        else
        {
            auto const own = std::ranges::find(OwnOperandCounts, row.stub, &OwnOperands::stub);
            REQUIRE(own != OwnOperandCounts.end());
            expected = own->operands;
        }
        CHECK(operandCountOf(row.entry) == expected);
    }
    CHECK(RuntimeStubTable.size() == static_cast<std::size_t>(isoline::compiler::LastRuntimeStub) + 1);
    CHECK(names.size() == RuntimeStubTable.size());
    CHECK(entries.size() == RuntimeStubTable.size());
    CHECK(isoline::execution::stubEntries().size() == RuntimeStubTable.size());
    // What settles is what polls, charges or calls out.
    for (auto const stub: { RuntimeStub::PollSlow,
                            RuntimeStub::MemoryFill,
                            RuntimeStub::MemoryCopy,
                            RuntimeStub::MemoryInit,
                            RuntimeStub::TableFill,
                            RuntimeStub::TableCopy,
                            RuntimeStub::TableInit,
                            RuntimeStub::CallHost,
                            RuntimeStub::Throw,
                            RuntimeStub::ThrowReference })
        CHECK(rowOf(stub).settles == Settles::Yes);
    CHECK(rowOf(RuntimeStub::FloatRound).settles == Settles::No);
    CHECK(rowOf(RuntimeStub::VectorFusedMultiplyAdd).settles == Settles::No);
    CHECK(rowOf(RuntimeStub::VectorSwizzle).settles == Settles::No);
    // What only polls settles only where its poll goes through the store, or where it may suspend its fiber
    // (WaitPolicy::Suspend), and only there may switch the store's stack.
    for (auto const stub: { RuntimeStub::AtomicWait32, RuntimeStub::AtomicWait64 })
    {
        CHECK(rowOf(stub).settles == Settles::WhenObservedOrSuspends);
        CHECK(rowOf(stub).stackSwitch == isoline::execution::StackSwitch::WhenSuspends);
    }
}

TEST_CASE("RuntimeStubs.boundaryTypesAreWordSized")
{
    // (amended for P6, 2026-11-26: I8) every stub parameter and result is a 32/64-bit integer or a pointer,
    // and each is a non-member function: what compiler::machine::HostBoundaryFunction states.
    using isoline::compiler::machine::HostBoundaryFunction;
    STATIC_CHECK(HostBoundaryFunction<isoline::execution::StubFunction<0>>);
    STATIC_CHECK(HostBoundaryFunction<isoline::execution::StubFunction<1>>);
    STATIC_CHECK(HostBoundaryFunction<isoline::execution::StubFunction<2>>);
    STATIC_CHECK(HostBoundaryFunction<isoline::execution::StubFunction<3>>);
    STATIC_CHECK(HostBoundaryFunction<isoline::execution::StubFunction<4>>);
    STATIC_CHECK(HostBoundaryFunction<isoline::execution::StubFunction<5>>);
    STATIC_CHECK(HostBoundaryFunction<isoline::compiler::EntryTrampoline>);
    STATIC_CHECK(std::variant_size_v<StubEntry> == 6);
    for (auto const& row: RuntimeStubTable)
        CHECK(std::visit([](auto function) { return HostBoundaryFunction<decltype(function)>; }, row.entry));
    STATIC_CHECK(sizeof(isoline::compiler::StubResult) == 16);
}

TEST_CASE("RuntimeStubs.trappingStubsReturn")
{
    SECTION("an out-of-bounds memory.fill returns Pending, writes nothing and lends the budget again")
    {
        auto instance = instanceOf(StubModule);
        auto const result = runStub(*instance, RuntimeStub::MemoryFill, { 0, 65'000, 1, 1'000 });
        CHECK(result.status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(instance->state().pending.kind == PendingKind::StubAbrupt);
        auto const bytes = instance->store().memory(instance->store().moduleInstance(0).memories[0]).bytes();
        CHECK(std::ranges::all_of(bytes, [](std::byte byte) { return byte == std::byte { 0 }; }));
        CHECK(instance->store().budgetState() == BudgetState::Settled);
        CHECK(instance->store().chargedStackValues() == 0);
    }
    SECTION("an out-of-bounds table.get and table.set, a dropped segment's init")
    {
        auto instance = instanceOf(StubModule);
        CHECK(runStub(*instance, RuntimeStub::TableGet, { 0, 4 }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsTableAccess);
        CHECK(runStub(*instance, RuntimeStub::TableSet, { 0, 4, 0 }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsTableAccess);
        CHECK(runStub(*instance, RuntimeStub::DataDrop, { 0 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::MemoryInit, { 0, 0, 0, 0, 1 }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(runStub(*instance, RuntimeStub::ElementDrop, { 0 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::TableInit, { 0, 0, 0, 0, 1 }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsTableAccess);
        CHECK(runStub(*instance, RuntimeStub::MemoryCopy, { 0, 0, 65'000, 0, 1'000 }).status == Pending);
        CHECK(runStub(*instance, RuntimeStub::TableCopy, { 0, 0, 3, 0, 2 }).status == Pending);
        CHECK(runStub(*instance, RuntimeStub::TableFill, { 0, 3, 0, 2 }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsTableAccess);
    }
    SECTION("compiled code: a failing host and an out-of-bounds fill end the call, nothing left charged")
    {
        if (!hostRunsCompiledCode())
            SKIP("the compiled engine runs no code on this host");
        constexpr auto Failing = std::string_view { R"((module
  (import "host" "fail" (func $fail (param i32) (result i32)))
  (memory 1)
  (func (export "host") (result i32) (call $fail (i32.const 5)))
  (func (export "fill") (memory.fill (i32.const 65000) (i32.const 1) (i32.const 1000))))
)" };
        auto received = std::vector<Value> {};
        auto options = InstanceOptions {};
        options.imports = [&](isoline::runtime::Store& store) {
            auto const address = store.addHostFunction(
                isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                            .results = { isoline::binary::I32 } },
                isoline::runtime::makeHostFunction([&](isoline::runtime::HostContext& /*context*/,
                                                       std::span<Value const> arguments,
                                                       std::span<Value> /*results*/) noexcept
                                                       -> std::expected<void, Abrupt> {
                    received.assign(arguments.begin(), arguments.end());
                    return std::unexpected { Abrupt { HostFailure { .code = 7, .mismatch = std::nullopt } } };
                }));
            REQUIRE(address.has_value());
            return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                                 .address = *address } };
        };
        auto instance = instanceOf(Failing, std::move(options));
        auto const host = instance->call(0, {});
        REQUIRE_FALSE(host.has_value());
        CHECK(host.error() == Abrupt { HostFailure { .code = 7, .mismatch = std::nullopt } });
        CHECK(received == std::vector<Value> { isoline::runtime::I32 { .bits = 5 } });
        CHECK(instance->store().chargedStackValues() == 0);
        CHECK(instance->store().budgetState() == BudgetState::Settled);
        auto const fill = instance->call(1, {});
        REQUIRE_FALSE(fill.has_value());
        CHECK(fill.error() == Abrupt { Trap { TrapCode::OutOfBoundsMemoryAccess } });
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("RuntimeStubs.throwStubsLeaveTheExceptionPending")
{
    // Throw allocates an exception of the tag the calling instance names at its index
    // (InstanceContext::tags), its payload read from the host-call scratch by the tag's params, and
    // ThrowReference takes the exception its exnref names, a null trapping with NullExceptionReference. Until
    // the unwinder catches in compiled frames (P5b Task 13), both leave the exception pending as uncaught,
    // the budget lent again.
    using isoline::runtime::Ref;
    using isoline::runtime::RefKind;
    using isoline::runtime::Thrown;
    auto tags = std::array<isoline::runtime::TagAddr, 2> {};
    auto options = InstanceOptions {};
    options.imports = [&tags](isoline::runtime::Store& store) {
        auto const empty = store.internType(isoline::binary::FuncType {});
        auto const pair = store.internType(isoline::binary::FuncType {
            .params = { isoline::binary::I32, isoline::binary::I64 }, .results = {} });
        tags = { store.addTag(empty).value(), store.addTag(pair).value() };
        return std::vector<isoline::runtime::ExternValue> {};
    };
    auto instance = instanceOf(StubModule, std::move(options));
    auto& store = instance->store();
    // The tag of index i is tags[i], as the instance's tag index space would hold them.
    auto const call = [&](RuntimeStub stub, uint64_t word, auto const& prepare) {
        auto result = isoline::compiler::StubResult {};
        auto budget = BudgetState::Settled;
        instance->lent([&](ExecutionState& state, InstanceContext const& context) {
            auto withTags = context;
            withTags.tags = tags.data();
            prepare(state);
            result = callStub(rowOf(stub).entry, state, withTags, std::array { word });
            budget = store.budgetState();
        });
        CHECK(budget == BudgetState::Lent);
        return result;
    };
    auto const nothing = [](ExecutionState& /*state*/) {
    };
    auto const thrownOf = [&]() -> std::optional<Thrown> {
        auto const& abrupt = instance->record().abrupt;
        if (!abrupt || !std::holds_alternative<Thrown>(*abrupt))
            return std::nullopt;
        return std::get<Thrown>(*abrupt);
    };

    SECTION("Throw: the payload from the scratch, the exception pending")
    {
        REQUIRE(instance->state().hostScratchCapacity >= 2);
        auto const thrown = call(RuntimeStub::Throw, 1, [](ExecutionState& state) {
            state.hostScratch[0] = isoline::runtime::encodeValue(isoline::runtime::I32 { .bits = 7 });
            state.hostScratch[1] = isoline::runtime::encodeValue(isoline::runtime::I64 { .bits = 9 });
        });
        CHECK(thrown.status == Pending);
        CHECK(instance->state().pending.kind == PendingKind::StubAbrupt);
        auto const exception = thrownOf();
        REQUIRE(exception.has_value());
        auto const& allocated = store.exception(exception->exception);
        CHECK(allocated.tag == tags[1]);
        CHECK(allocated.payload
              == std::vector<Value> { isoline::runtime::I32 { .bits = 7 },
                                      isoline::runtime::I64 { .bits = 9 } });
        CHECK(store.liveExceptions() == 1);
        CHECK(store.budgetState() == BudgetState::Settled);
    }
    SECTION("Throw: an arena too full traps ExceptionLimitExceeded")
    {
        auto limited = InstanceOptions {};
        limited.limits = harnessLimitsWith([](StoreLimits& limits) { limits.maxExceptions = 0; });
        limited.imports = [&tags](isoline::runtime::Store& store) {
            tags[0] = store.addTag(store.internType(isoline::binary::FuncType {})).value();
            return std::vector<isoline::runtime::ExternValue> {};
        };
        auto full = instanceOf(StubModule, std::move(limited));
        auto result = isoline::compiler::StubResult {};
        full->lent([&](ExecutionState& state, InstanceContext const& context) {
            auto withTags = context;
            withTags.tags = tags.data();
            result =
                callStub(rowOf(RuntimeStub::Throw).entry, state, withTags, std::array { uint64_t { 0 } });
        });
        CHECK(result.status == Pending);
        CHECK(pendingTrapOf(*full) == TrapCode::ExceptionLimitExceeded);
    }
    SECTION("ThrowReference: the exception its exnref names, or a trap on a null")
    {
        auto const thrown = call(RuntimeStub::Throw, 0, nothing);
        REQUIRE(thrown.status == Pending);
        auto const exception = thrownOf();
        REQUIRE(exception.has_value());
        auto const word =
            uint64_t { std::to_underlying(RefKind::Exn) }
            | (uint64_t { std::to_underlying(isoline::binary::AbstractHeapType::Exn) }
               << isoline::compiler::intermediate::RefWordHeapKindShift)
            | (uint64_t { exception->exception } << isoline::compiler::intermediate::RefWordAddressShift);
        instance->record().abrupt.reset();
        CHECK(call(RuntimeStub::ThrowReference, word, nothing).status == Pending);
        CHECK(thrownOf() == exception);
        auto const null = uint64_t { std::to_underlying(isoline::binary::AbstractHeapType::NoExn) }
                          << isoline::compiler::intermediate::RefWordHeapKindShift;
        CHECK(call(RuntimeStub::ThrowReference, null, nothing).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::NullExceptionReference);
        CHECK(store.liveExceptions() == 1);
    }
}

TEST_CASE("RuntimeStubs.resumeDeliversTheCaughtValues")
{
    // Throw, ThrowReference and a CallHost whose host threw each unwind from the exit frame generated code
    // recorded (P5b D15): a frame that catches with a catch_ref resumes there (Resume), and before it does
    // the scratch holds what its landing pad reads, the payload one value per cell, then the exnref. One
    // synthetic frame, stopped at its site inside a try_table of that clause, the code indexed in place of
    // the executor's own for the stub's call.
    using isoline::binary::CatchKind;
    using isoline::compiler::SiteKind;
    using isoline::execution::testing::FrameChain;
    using isoline::execution::testing::SyntheticClause;
    using isoline::execution::testing::SyntheticFrame;
    using isoline::execution::testing::syntheticPadOffset;
    using isoline::execution::testing::syntheticSiteOffset;
    using isoline::runtime::Ref;
    using isoline::runtime::RefKind;
    constexpr auto Base = std::uintptr_t { 0x1000'0000 };
    auto const payload =
        std::vector<Value> { isoline::runtime::I32 { .bits = 7 }, isoline::runtime::I64 { .bits = 9 } };
    auto tags = std::array<isoline::runtime::TagAddr, 1> {};
    auto hostThrows = std::optional<isoline::runtime::ExnAddr> {};
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        tags[0] = store
                      .addTag(store.internType(isoline::binary::FuncType {
                          .params = { isoline::binary::I32, isoline::binary::I64 }, .results = {} }))
                      .value();
        auto const address = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction([&](isoline::runtime::HostContext& /*context*/,
                                                   std::span<Value const> /*arguments*/,
                                                   std::span<Value> /*results*/) noexcept
                                                   -> std::expected<void, Abrupt> {
                return std::unexpected { Abrupt { isoline::runtime::Thrown { .exception = *hostThrows } } };
            }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto instance = instanceOf(R"((module (import "host" "throws" (func))))", std::move(options));
    auto& store = instance->store();
    auto const host = store.moduleInstance(instance->context().moduleInstance).functions[0];
    // The tag of index 0 is tags[0], as the instance's tag index space would hold it.
    auto const frameContext = InstanceContext { .tags = tags.data() };
    auto const frames = std::vector<SyntheticFrame> {
        { .kind = SiteKind::Throw,
          .labelDepth = 1,
          .tries = { { .labelDepth = 1,
                       .clauses = { SyntheticClause { .kind = CatchKind::CatchRef, .tag = 0 } } } } },
    };
    auto const code =
        isoline::execution::testing::syntheticCode(isoline::compiler::machine::Architecture::X64, frames);
    auto chain = FrameChain { isoline::compiler::machine::Architecture::X64, 1 };
    chain.link(0, 0x10, Base + isoline::execution::testing::syntheticAdapterReturnOffset(code));
    chain.setContext(0, &frameContext);
    auto index = isoline::execution::CompiledCodeIndex {};
    index.add(code, Base);
    // Runs @p stub with @p word from the synthetic frame, @p prepare having written the scratch.
    auto const resumed = [&](RuntimeStub stub, uint64_t word, auto const& prepare) {
        REQUIRE(instance->state().hostScratchCapacity >= payload.size() + 1);
        auto result = isoline::compiler::StubResult {};
        auto* const executorIndex = instance->record().codeIndex;
        instance->record().codeIndex = &index;
        instance->lent([&](ExecutionState& state, InstanceContext const& context) {
            auto withTags = context;
            withTags.tags = tags.data();
            for (auto& cell: std::span { state.hostScratch, state.hostScratchCapacity })
                cell = isoline::runtime::RawValue {};
            prepare(state);
            state.exitFramePointer = chain.framePointer(0);
            state.exitReturnAddress = Base + syntheticSiteOffset(0);
            result = callStub(rowOf(stub).entry, state, withTags, std::array { word });
            state.exitFramePointer = 0;
            state.exitReturnAddress = 0;
        });
        instance->record().codeIndex = executorIndex;
        CHECK(result.status == std::to_underlying(StubStatus::Resume));
        CHECK(instance->state().resume.landingPad == Base + syntheticPadOffset(0, 0));
        CHECK(instance->state().resume.framePointer == chain.framePointer(0));
        // The landing pad's caught values: the payload's cells, then the exnref's.
        auto const scratch = std::span { instance->state().hostScratch, payload.size() + 1 };
        auto caught = std::vector<Value> {};
        caught.push_back(isoline::runtime::decodeValue(scratch[0], isoline::binary::I32));
        caught.push_back(isoline::runtime::decodeValue(scratch[1], isoline::binary::I64));
        CHECK(caught == payload);
        auto const exnref = isoline::runtime::decodeValue(scratch[2], isoline::binary::ExnRef);
        REQUIRE(std::holds_alternative<Ref>(exnref));
        auto const reference = std::get<Ref>(exnref);
        CHECK(reference.kind == RefKind::Exn);
        CHECK(store.exception(reference.address).tag == tags[0]);
        CHECK(store.exception(reference.address).payload == payload);
        return reference.address;
    };
    auto const nothing = [](ExecutionState& /*state*/) {
    };
    SECTION("Throw: its own payload back, and the exnref of the exception it made")
    {
        std::ignore = resumed(RuntimeStub::Throw, 0, [&](ExecutionState& state) {
            state.hostScratch[0] = isoline::runtime::encodeValue(payload[0]);
            state.hostScratch[1] = isoline::runtime::encodeValue(payload[1]);
        });
    }
    SECTION("ThrowReference: the payload and the exnref of the exception it names")
    {
        auto const exception = store.addException(tags[0], payload).value();
        auto const word = isoline::execution::encodeReferenceWord(
            Ref { .kind = RefKind::Exn,
                  .heap = { .kind = isoline::binary::AbstractHeapType::Exn },
                  .address = exception });
        CHECK(resumed(RuntimeStub::ThrowReference, word, nothing) == exception);
    }
    SECTION("CallHost: the payload and the exnref of the exception the host threw")
    {
        hostThrows = store.addException(tags[0], payload).value();
        CHECK(resumed(RuntimeStub::CallHost, host, nothing) == *hostThrows);
    }
}

TEST_CASE("RuntimeStubs.pollSlowKeepsTheOrder")
{
    auto const site = std::vector<uint64_t> { std::to_underlying(PollSite::LoopBackEdge) };
    // Generated code that took every step lent has a countdown of 0, which sends its next poll here.
    auto const exhausted = [&](CompiledInstance& instance) {
        auto status = uint64_t { 0 };
        instance.lent([&](ExecutionState& state, InstanceContext const& context) {
            state.stepsLeft = 0;
            status = callStub(rowOf(RuntimeStub::PollSlow).entry, state, context, site).status;
        });
        return status;
    };
    SECTION("lent 0 steps and interrupted: Interrupted, not the step limit")
    {
        auto instance =
            instanceOf(StubModule, InstanceOptions { .limits = harnessLimitsWith([](StoreLimits& limits) {
                                                         limits.maxSteps = 10;
                                                     }) });
        instance->store().interrupter()->interrupt();
        CHECK(exhausted(*instance) == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::Interrupted);
    }
    SECTION("lent 0 steps: the step limit, no step charged past it")
    {
        auto instance =
            instanceOf(StubModule, InstanceOptions { .limits = harnessLimitsWith([](StoreLimits& limits) {
                                                         limits.maxSteps = 10;
                                                     }) });
        CHECK(exhausted(*instance) == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::StepLimitExceeded);
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == 10);
    }
    SECTION("observed: through the store, a step charged, the countdown lent again")
    {
        auto polls = PollCounter {};
        auto instance = instanceOf(StubModule, InstanceOptions { .observer = &polls });
        auto stepsLent = uint64_t { 1 };
        instance->lent([&](ExecutionState& state, InstanceContext const& context) {
            CHECK(state.stepsLeft == 0); // an observed store lends no steps
            CHECK(callStub(rowOf(RuntimeStub::PollSlow).entry, state, context, site).status == StubSucceeded);
            stepsLent = state.stepsLeft;
        });
        CHECK(stepsLent == 0);
        CHECK(polls.count(PollSite::LoopBackEdge) == 1);
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == 1);
    }
    SECTION("unobserved: the countdown settled, charged and lent again")
    {
        auto instance =
            instanceOf(StubModule, InstanceOptions { .limits = harnessLimitsWith([](StoreLimits& limits) {
                                                         limits.maxSteps = 10;
                                                     }) });
        auto steps = std::pair<uint64_t, uint64_t> {};
        instance->lent([&](ExecutionState& state, InstanceContext const& context) {
            state.stepsLeft = 6; // generated code took 4
            CHECK(callStub(rowOf(RuntimeStub::PollSlow).entry, state, context, site).status == StubSucceeded);
            steps = { state.stepsLeft, instance->store().used(isoline::runtime::Limit::Steps) };
        });
        CHECK(steps == std::pair<uint64_t, uint64_t> { 5, 5 });
    }
}

TEST_CASE("RuntimeStubs.bulkFillPollsPerGranule")
{
    // A 1 MiB fill polls 16 times at BulkGranule, once per 64 KiB, as the reference does.
    constexpr auto Fill = std::string_view { R"((module
  (memory 16)
  (func (export "fill") (memory.fill (i32.const 0) (i32.const 7) (i32.const 1048576))))
)" };
    auto const module = moduleOf(Fill);
    auto referencePolls = PollCounter {};
    auto const reference = runReference(module, 0, {}, InstanceOptions { .observer = &referencePolls });
    REQUIRE(reference.outcome.has_value());
    CHECK(referencePolls.count(PollSite::BulkGranule) == 16);
    SECTION("the stub")
    {
        auto polls = PollCounter {};
        auto instance = instanceOf(Fill, InstanceOptions { .observer = &polls });
        CHECK(runStub(*instance, RuntimeStub::MemoryFill, { 0, 0, 7, 1'048'576 }).status == StubSucceeded);
        CHECK(polls.count(PollSite::BulkGranule) == referencePolls.count(PollSite::BulkGranule));
        auto const bytes = instance->store().memory(instance->store().moduleInstance(0).memories[0]).bytes();
        CHECK(std::ranges::count(bytes, std::byte { 7 }) == 1'048'576);
    }
    SECTION("compiled code: the same polls and steps as the reference")
    {
        if (!hostRunsCompiledCode())
            SKIP("the compiled engine runs no code on this host");
        auto polls = PollCounter {};
        auto instance = instanceOf(Fill, InstanceOptions { .observer = &polls });
        REQUIRE(instance->call(0, {}).has_value());
        CHECK(polls.count(PollSite::BulkGranule) == referencePolls.count(PollSite::BulkGranule));
        CHECK(polls.count(PollSite::FunctionEntry) == referencePolls.count(PollSite::FunctionEntry));
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == reference.steps);
    }
}

TEST_CASE("RuntimeStubs.copyOfOneGranuleTakesItsStepInPlace")
{
    // memory.copy of one granule, in bounds, with a step lent and no interrupt: the copy and one step taken
    // from the lease in place. Everything else takes the settled path, in copyItems()'s order: the bounds
    // before the poll, the interrupt before the step limit, an observer's poll, a granule per poll.
    auto const limited =
        InstanceOptions { .limits = harnessLimitsWith([](StoreLimits& limits) { limits.maxSteps = 10; }) };
    /// Copies 4 bytes from 0 to 100 of a memory holding "abcd" at 0, its lease's countdown at @p stepsLeft.
    struct Copied
    {
        uint64_t status = 0;
        uint64_t stepsLeft = 0; ///< The countdown after the stub.
        std::string at100;      ///< The 4 bytes at 100 after it.
    };
    auto const copy = [](CompiledInstance& instance, std::optional<uint64_t> stepsLeft, uint64_t count) {
        auto& store = instance.store();
        auto const bytes = store.memory(store.moduleInstance(0).memories[0]).bytes();
        std::ranges::copy(std::string_view { "abcd" }, reinterpret_cast<char*>(bytes.data()));
        auto copied = Copied {};
        instance.lent([&](ExecutionState& state, InstanceContext const& context) {
            if (stepsLeft)
                state.stepsLeft = *stepsLeft;
            auto const words = std::array<uint64_t, 5> { 0, 0, 100, 0, count };
            copied.status = callStub(rowOf(RuntimeStub::MemoryCopy).entry, state, context, words).status;
            copied.stepsLeft = state.stepsLeft;
        });
        copied.at100 = std::string { reinterpret_cast<char const*>(bytes.data()) + 100, 4 };
        return copied;
    };
    SECTION("in place: copied, one step from the countdown, the lease never settled")
    {
        auto instance = instanceOf(StubModule, limited);
        auto const copied = copy(*instance, 6, 4);
        CHECK(copied.status == StubSucceeded);
        CHECK(copied.stepsLeft == 5);
        CHECK(copied.at100 == "abcd");
        // Settled at the lease's end: the 4 steps generated code took before the stub, and the granule's.
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == 5);
    }
    SECTION("no step left: the step limit, nothing copied")
    {
        auto instance = instanceOf(StubModule, limited);
        auto const copied = copy(*instance, 0, 4);
        CHECK(copied.status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::StepLimitExceeded);
        CHECK(copied.at100 != "abcd");
    }
    SECTION("out of bounds, no step left: the bounds trap first")
    {
        auto instance = instanceOf(StubModule, limited);
        auto copied = Copied {};
        instance->lent([&](ExecutionState& state, InstanceContext const& context) {
            state.stepsLeft = 0;
            auto const words = std::array<uint64_t, 5> { 0, 0, 65'534, 0, 4 };
            copied.status = callStub(rowOf(RuntimeStub::MemoryCopy).entry, state, context, words).status;
        });
        CHECK(copied.status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsMemoryAccess);
    }
    SECTION("out of bounds, steps lent: the bounds trap, no step taken")
    {
        auto instance = instanceOf(StubModule, limited);
        auto copied = Copied {};
        instance->lent([&](ExecutionState& state, InstanceContext const& context) {
            state.stepsLeft = 6;
            auto const words = std::array<uint64_t, 5> { 0, 0, 65'534, 0, 4 };
            copied.status = callStub(rowOf(RuntimeStub::MemoryCopy).entry, state, context, words).status;
            copied.stepsLeft = state.stepsLeft;
        });
        CHECK(copied.status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(copied.stepsLeft == 6);
    }
    SECTION("interrupted: Interrupted, nothing copied")
    {
        auto instance = instanceOf(StubModule, limited);
        instance->store().interrupter()->interrupt();
        auto const copied = copy(*instance, 6, 4);
        CHECK(copied.status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::Interrupted);
        CHECK(copied.at100 != "abcd");
    }
    SECTION("observed: the store's poll, once")
    {
        auto polls = PollCounter {};
        auto instance = instanceOf(StubModule, InstanceOptions { .observer = &polls });
        auto const instantiation = polls.count(PollSite::BulkGranule); // its element item evaluation
        auto const copied = copy(*instance, std::nullopt, 4);
        CHECK(copied.status == StubSucceeded);
        CHECK(copied.at100 == "abcd");
        CHECK(polls.count(PollSite::BulkGranule) == instantiation + 1);
    }
    SECTION("nothing to copy: no poll, no step")
    {
        auto instance = instanceOf(StubModule, limited);
        auto const copied = copy(*instance, 6, 0);
        CHECK(copied.status == StubSucceeded);
        CHECK(copied.stepsLeft == 6);
    }
}

TEST_CASE("RuntimeStubs.doTheirWork")
{
    auto instance =
        instanceOf(StubModule, InstanceOptions { .limits = harnessLimitsWith([](StoreLimits& limits) {
                                                     limits.maxMemoryBytes = uint64_t { 2 } * 65'536;
                                                 }) });
    auto& store = instance->store();
    auto const memory = store.moduleInstance(0).memories[0];
    auto const table = store.moduleInstance(0).tables[0];
    SECTION("grows: the old size, or all ones once refused")
    {
        CHECK(runStub(*instance, RuntimeStub::MemoryGrow, { 0, 1 }).value == 1);
        CHECK(runStub(*instance, RuntimeStub::MemoryGrow, { 0, 1 }).value == ~uint64_t { 0 });
        CHECK(store.memory(memory).bytes().size() == std::size_t { 2 } * 65'536);
        CHECK(runStub(*instance, RuntimeStub::TableGrow, { 0, 0, 2 }).value == 4);
        CHECK(isoline::runtime::testing::elementsOf(store.table(table)).size() == 6);
        CHECK(runStub(*instance, RuntimeStub::TableGrow, { 0, 0, uint64_t { 1 } << 40U }).value
              == ~uint64_t { 0 });
    }
    SECTION("memory: init, copy and fill write what the reference writes")
    {
        CHECK(runStub(*instance, RuntimeStub::MemoryInit, { 0, 0, 10, 2, 4 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::MemoryCopy, { 0, 0, 20, 10, 4 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::MemoryFill, { 0, 30, 0x41, 2 }).status == StubSucceeded);
        auto const bytes = store.memory(memory).bytes();
        auto const text = [&](std::size_t offset, std::size_t size) {
            auto const range = bytes.subspan(offset, size);
            return std::string { reinterpret_cast<char const*>(range.data()), range.size() };
        };
        CHECK(text(10, 4) == "cdef");
        CHECK(text(20, 4) == "cdef");
        CHECK(text(30, 2) == "AA");
    }
    SECTION("tables: init, set, get, copy and fill keep a Ref's word")
    {
        auto const function = store.moduleInstance(0).functions[0];
        auto const word =
            uint64_t { std::to_underlying(isoline::runtime::RefKind::Func) } | (uint64_t { function } << 32U);
        // A null, as every engine stores it: the bottom of its hierarchy, nofunc (runtime::nullReference()).
        auto const nullWord = uint64_t {
            std::to_underlying(isoline::runtime::nullReference(isoline::binary::FuncRef.heap).heap.kind)
        } << isoline::compiler::intermediate::RefWordHeapKindShift;
        CHECK(runStub(*instance, RuntimeStub::TableInit, { 0, 0, 1, 0, 1 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::TableGet, { 0, 1 }).value == word);
        CHECK(runStub(*instance, RuntimeStub::TableGet, { 0, 0 }).value == nullWord);
        CHECK(runStub(*instance, RuntimeStub::TableSet, { 0, 0, word }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::TableCopy, { 0, 0, 2, 0, 2 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::TableGet, { 0, 3 }).value == word);
        CHECK(runStub(*instance, RuntimeStub::TableFill, { 0, 0, nullWord, 4 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::TableGet, { 0, 3 }).value == nullWord);
    }
    SECTION("FloatRound: numerics:: for every operation")
    {
        // Values on which the four roundings differ pairwise between them: ties both ways, and fractions
        // below and above a half, of either sign.
        namespace numerics = isoline::numerics;
        using F32 = isoline::runtime::F32;
        using F64 = isoline::runtime::F64;
        struct Kernel
        {
            FloatRoundOperation operation;
            uint64_t (*round)(double value);
        };
        constexpr auto Kernels = std::to_array<Kernel>({
            { FloatRoundOperation::F32Ceil,
              [](double value) -> uint64_t {
                  return numerics::ceil(F32 { std::bit_cast<uint32_t>(static_cast<float>(value)) }).bits;
              } },
            { FloatRoundOperation::F32Floor,
              [](double value) -> uint64_t {
                  return numerics::floor(F32 { std::bit_cast<uint32_t>(static_cast<float>(value)) }).bits;
              } },
            { FloatRoundOperation::F32Trunc,
              [](double value) -> uint64_t {
                  return numerics::trunc(F32 { std::bit_cast<uint32_t>(static_cast<float>(value)) }).bits;
              } },
            { FloatRoundOperation::F32Nearest,
              [](double value) -> uint64_t {
                  return numerics::nearest(F32 { std::bit_cast<uint32_t>(static_cast<float>(value)) }).bits;
              } },
            { FloatRoundOperation::F64Ceil,
              [](double value) -> uint64_t {
                  return numerics::ceil(F64 { std::bit_cast<uint64_t>(value) }).bits;
              } },
            { FloatRoundOperation::F64Floor,
              [](double value) -> uint64_t {
                  return numerics::floor(F64 { std::bit_cast<uint64_t>(value) }).bits;
              } },
            { FloatRoundOperation::F64Trunc,
              [](double value) -> uint64_t {
                  return numerics::trunc(F64 { std::bit_cast<uint64_t>(value) }).bits;
              } },
            { FloatRoundOperation::F64Nearest,
              [](double value) -> uint64_t {
                  return numerics::nearest(F64 { std::bit_cast<uint64_t>(value) }).bits;
              } },
        });
        for (auto const& [operation, round]: Kernels)
            for (auto const value: { 2.5, -2.5, 1.5, -1.5, 1.25, -1.75 })
            {
                auto const isSingle =
                    std::to_underlying(operation) < std::to_underlying(FloatRoundOperation::F64Ceil);
                auto const bits = isSingle ? uint64_t { std::bit_cast<uint32_t>(static_cast<float>(value)) }
                                           : std::bit_cast<uint64_t>(value);
                CAPTURE(std::to_underlying(operation), value);
                CHECK(
                    runStub(*instance, RuntimeStub::FloatRound, { std::to_underlying(operation), bits }).value
                    == round(value));
            }
    }
}

TEST_CASE("RuntimeStubs.callHostPollsAsTheReference")
{
    // A host call from compiled code: the callee's FunctionEntry poll, then the host frame and its HostReturn
    // poll, its arguments and results through the scratch, the steps the reference takes.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Calling = std::string_view { R"((module
  (import "host" "twice" (func $twice (param i64 f32) (result f32 i64)))
  (func (param i64) (result i64)
    (call $twice (local.get 0) (f32.const 1.5))
    (call $twice (i64.const 3) (f32.const 0))
    drop drop (local.set 0) drop (local.get 0)))
)" };
    auto const importsOf = [](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I64, isoline::binary::F32 },
                                        .results = { isoline::binary::F32, isoline::binary::I64 } },
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& /*context*/,
                   std::span<Value const> arguments,
                   std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                    results[0] = arguments[1];
                    results[1] =
                        isoline::runtime::I64 { .bits =
                                                    std::get<isoline::runtime::I64>(arguments[0]).bits * 2 };
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto const arguments = std::vector<Value> { isoline::runtime::I64 { .bits = 21 } };
    auto referencePolls = PollCounter {};
    auto const reference =
        runReference(moduleOf(Calling),
                     0,
                     arguments,
                     InstanceOptions { .observer = &referencePolls, .imports = importsOf });
    REQUIRE(reference.outcome.has_value());
    SECTION("interrupted: the callee's entry poll ends the call before the host runs")
    {
        auto calls = 0;
        auto options = InstanceOptions { .interruption = isoline::execution::testing::Interruption::Pending };
        options.imports = [&](isoline::runtime::Store& store) {
            auto const address = store.addHostFunction(
                isoline::binary::FuncType {},
                isoline::runtime::makeHostFunction(
                    [&](isoline::runtime::HostContext& /*context*/,
                        std::span<Value const> /*arguments*/,
                        std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                        ++calls;
                        return {};
                    }));
            REQUIRE(address.has_value());
            return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                                 .address = *address } };
        };
        auto instance = instanceOf(R"((module (import "host" "none" (func))))", std::move(options));
        auto const host = instance->store().moduleInstance(instance->context().moduleInstance).functions[0];
        CHECK(runStub(*instance, RuntimeStub::CallHost, { host }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::Interrupted);
        CHECK(calls == 0);
        CHECK(instance->store().chargedStackValues() == 0);
    }
    SECTION("observed: every poll through the store")
    {
        auto polls = PollCounter {};
        auto instance = instanceOf(Calling, InstanceOptions { .observer = &polls, .imports = importsOf });
        auto const called = instance->call(0, arguments);
        REQUIRE(called.has_value());
        CHECK(*called == *reference.outcome);
        for (auto const site: { PollSite::FunctionEntry, PollSite::HostReturn })
            CHECK(polls.count(site) == referencePolls.count(site));
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == reference.steps);
    }
    SECTION("unobserved: the countdown lent, the same steps")
    {
        auto const unobserved =
            runReference(moduleOf(Calling), 0, arguments, InstanceOptions { .imports = importsOf });
        auto instance = instanceOf(Calling, InstanceOptions { .imports = importsOf });
        auto const called = instance->call(0, arguments);
        REQUIRE(called.has_value());
        CHECK(*called == std::vector<Value> { isoline::runtime::I64 { .bits = 42 } });
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == unobserved.steps);
        CHECK(instance->store().chargedStackValues() == 0);
    }
}

TEST_CASE("RuntimeStubs.callHostUnwindsTheHostsException")
{
    // A host function that throws, called from compiled code two frames deep: callHost() hands the host's
    // exception to unwound() (P5b D15), whose uncaught side leaves it pending, so the invocation ends Thrown
    // with that exception, as the reference's does, in the reference's steps. Nothing writes the exit frame
    // pointer yet (ContextLayout.hpp, P5b Task 14), so today the walk starts at no frame; once Task 14 writes
    // it, this case walks the two compiled frames.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Throwing = std::string_view { R"((module
  (import "host" "throw" (func $throw))
  (func $inner (call $throw))
  (func (call $inner)))
)" };
    auto thrown = std::vector<isoline::runtime::ExnAddr> {};
    auto const importsOf = [&thrown](isoline::runtime::Store& store) {
        auto const tag = store.addTag(store.internType(isoline::binary::FuncType {}));
        REQUIRE(tag.has_value());
        auto const throwing =
            [&thrown, tag = *tag](isoline::runtime::HostContext& context,
                                  std::span<Value const> /*arguments*/,
                                  std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
            auto const exception = context.addException(tag, {});
            if (!exception)
                return std::unexpected { exception.error() };
            thrown.push_back(*exception);
            return std::unexpected { Abrupt { isoline::runtime::Thrown { .exception = *exception } } };
        };
        auto const address =
            store.addHostFunction(isoline::binary::FuncType {}, isoline::runtime::makeHostFunction(throwing));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto const reference = runReference(moduleOf(Throwing), 1, {}, InstanceOptions { .imports = importsOf });
    REQUIRE(thrown.size() == 1);
    REQUIRE_FALSE(reference.outcome.has_value());
    CHECK(reference.outcome.error() == Abrupt { isoline::runtime::Thrown { .exception = thrown[0] } });
    auto instance = instanceOf(Throwing, InstanceOptions { .imports = importsOf });
    auto const called = instance->call(1, {});
    REQUIRE(thrown.size() == 2);
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error() == Abrupt { isoline::runtime::Thrown { .exception = thrown[1] } });
    CHECK(instance->store().used(isoline::runtime::Limit::Steps) == reference.steps);
}

TEST_CASE("RuntimeStubs.compiledCopyTakesTheStubsChecks")
{
    // memory.copy in compiled code: a copy of one granule within both memories, with a step lent and no
    // interrupt raised, copies inline (Pseudo::CopyMemory); every other copy takes the stub out of line.
    // Either way it ends as the reference does, with the same steps, unobserved (a store lends steps, the
    // inline path runs) and observed (it lends none, every copy goes out of line, every poll counted).
    struct Row
    {
        std::string_view name; ///< What it copies.
        std::string_view wat;  ///< The module: run() copies, then sums two words of memory 0.
        StoreLimits limits = isoline::execution::testing::HarnessLimits; ///< The store's limits.
        isoline::execution::testing::Interruption interruption =
            isoline::execution::testing::Interruption::None;
    };
    auto const fewSteps = harnessLimitsWith([](StoreLimits& limits) { limits.maxSteps = 200; });
    auto const rows = std::to_array<Row>({
        { .name = "forward, overlapping",
          .wat = R"((module (memory 1) (data (i32.const 0) "0123456789abcdefghijklmnopqrstuv")
  (func (export "run") (result i64)
    (memory.copy (i32.const 4) (i32.const 0) (i32.const 12))
    (i64.add (i64.load (i32.const 0)) (i64.load (i32.const 8)))))
)" },
        { .name = "backward, overlapping",
          .wat = R"((module (memory 1) (data (i32.const 0) "0123456789abcdefghijklmnopqrstuv")
  (func (export "run") (result i64)
    (memory.copy (i32.const 0) (i32.const 4) (i32.const 12))
    (i64.add (i64.load (i32.const 0)) (i64.load (i32.const 8)))))
)" },
        { .name = "no bytes", .wat = R"((module (memory 1) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 8) (i32.const 0) (i32.const 0))
    (i64.add (i64.load (i32.const 0)) (i64.load (i32.const 8)))))
)" },
        { .name = "one granule, to the memory's end",
          .wat = R"((module (memory 2) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 65536) (i32.const 0) (i32.const 65536))
    (i64.add (i64.load (i32.const 65536)) (i64.load (i32.const 131064)))))
)" },
        { .name = "past one granule", .wat = R"((module (memory 3) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 1) (i32.const 0) (i32.const 65537))
    (i64.add (i64.load (i32.const 0)) (i64.load (i32.const 65536)))))
)" },
        { .name = "destination past the end", .wat = R"((module (memory 1)
  (func (export "run") (result i64)
    (memory.copy (i32.const 65534) (i32.const 0) (i32.const 4))
    (i64.const 0)))
)" },
        { .name = "source past the end", .wat = R"((module (memory 1)
  (func (export "run") (result i64)
    (memory.copy (i32.const 0) (i32.const 65533) (i32.const 4))
    (i64.const 0)))
)" },
        { .name = "copies in a loop until the step limit",
          .wat = R"((module (memory 1) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64) (local i32)
    (loop $l
      (memory.copy (i32.add (i32.const 16) (local.get 0)) (local.get 0) (i32.const 8))
      (br_if $l (i32.lt_u (local.tee 0 (i32.add (local.get 0) (i32.const 1))) (i32.const 1000))))
    (i64.add (i64.load (i32.const 16)) (i64.load (i32.const 24)))))
)",
          .limits = fewSteps },
        { .name = "interrupted",
          .wat = R"((module (memory 1) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 4) (i32.const 0) (i32.const 8))
    (i64.load (i32.const 0))))
)",
          .interruption = isoline::execution::testing::Interruption::Pending },
        { .name = "from another memory",
          .wat = R"((module (memory 1) (memory $m 1) (data (memory $m) (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy 0 1 (i32.const 8) (i32.const 0) (i32.const 16))
    (i64.add (i64.load (i32.const 8)) (i64.load (i32.const 16)))))
)" },
        // A memory of three pages has an offset span of one page (copyOffsetSpanOf()): ends within it copy
        // inline, masked under the Spectre guard; a range past it is checked against the memories' bytes out
        // of line, copying inline within them (a grown memory's too), the stub trapping past them.
        { .name = "within the offset span",
          .wat = R"((module (memory 3) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 40000) (i32.const 0) (i32.const 16))
    (i64.add (i64.load (i32.const 40000)) (i64.load (i32.const 40008)))))
)" },
        { .name = "past the offset span, within the minimum",
          .wat = R"((module (memory 3) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 65530) (i32.const 0) (i32.const 16))
    (i64.add (i64.load (i32.const 65530)) (i64.load (i32.const 65538)))))
)" },
        { .name = "from past the offset span",
          .wat = R"((module (memory 3) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 70000) (i32.const 0) (i32.const 16))
    (i64.add (i64.load (i32.const 70000)) (i64.load (i32.const 70008)))))
)" },
        { .name = "a whole granule within the offset span",
          .wat = R"((module (memory 4) (data (i32.const 0) "01234567") (data (i32.const 65528) "89abcdef")
  (func (export "run") (result i64)
    (memory.copy (i32.const 1) (i32.const 0) (i32.const 65536))
    (i64.add (i64.load (i32.const 0)) (i64.load (i32.const 65529)))))
)" },
        { .name = "past the declared minimum, within a grown memory",
          .wat = R"((module (memory 3) (data (i32.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (drop (memory.grow (i32.const 1)))
    (memory.copy (i32.const 196600) (i32.const 0) (i32.const 16))
    (i64.add (i64.load (i32.const 196600)) (i64.load (i32.const 196608)))))
)" },
        { .name = "past a grown memory's end", .wat = R"((module (memory 3)
  (func (export "run") (result i64)
    (drop (memory.grow (i32.const 1)))
    (memory.copy (i32.const 262142) (i32.const 0) (i32.const 4))
    (i64.const 0)))
)" },
        // Two memories take the offset span of the smaller minimum: each range past it is checked against its
        // own memory's bytes.
        { .name = "from another memory, within the offset span",
          .wat = R"((module (memory 3) (memory $m 3) (data (memory $m) (i32.const 40000) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy 0 1 (i32.const 8) (i32.const 40000) (i32.const 16))
    (i64.add (i64.load (i32.const 8)) (i64.load (i32.const 16)))))
)" },
        { .name = "from another memory, past the smaller minimum",
          .wat = R"((module (memory 4) (memory $m 3) (data (memory $m) (i32.const 196600) "01234567")
  (func (export "run") (result i64)
    (drop (memory.grow 1 (i32.const 1)))
    (memory.copy 0 1 (i32.const 70000) (i32.const 196600) (i32.const 16))
    (i64.add (i64.load (i32.const 70000)) (i64.load (i32.const 70008)))))
)" },
        { .name = "from past another memory's end", .wat = R"((module (memory 4) (memory $m 3)
  (func (export "run") (result i64)
    (memory.copy 0 1 (i32.const 0) (i32.const 196600) (i32.const 16))
    (i64.const 0)))
)" },
        // Operands of a 64-bit memory that are no constants below 2^32 may reach past it: the stub copies.
        { .name = "of a 64-bit memory, through the stub",
          .wat = R"((module (memory i64 1) (data (i64.const 0) "0123456789abcdef")
  (global $to (mut i64) (i64.const 4)) (global $from (mut i64) (i64.const 0)) (global $count (mut i64) (i64.const 8))
  (func (export "run") (result i64)
    (memory.copy (global.get $to) (global.get $from) (global.get $count))
    (i64.load (i64.const 4))))
)" },
        // Constants below 2^32 of a 64-bit memory copy inline, as a 32-bit memory's do.
        { .name = "of a 64-bit memory, constants below 2^32",
          .wat = R"((module (memory i64 1) (data (i64.const 0) "0123456789abcdef")
  (func (export "run") (result i64)
    (memory.copy (i64.const 4) (i64.const 0) (i64.const 8))
    (i64.load (i64.const 4))))
)" },
    });
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const module = moduleOf(row.wat);
        auto options = InstanceOptions { .limits = row.limits, .interruption = row.interruption };
        auto const reference = runReference(module, 0, {}, options);
        auto instance = instanceOf(row.wat, options);
        CHECK(instance->call(0, {}) == reference.outcome);
        CHECK(instance->store().used(isoline::runtime::Limit::Steps) == reference.steps);
        auto referencePolls = PollCounter {};
        auto polls = PollCounter {};
        auto observed = options;
        observed.observer = &referencePolls;
        auto const observedReference = runReference(module, 0, {}, observed);
        observed.observer = &polls;
        auto observedInstance = instanceOf(row.wat, observed);
        CHECK(observedInstance->call(0, {}) == observedReference.outcome);
        for (auto const site: { PollSite::FunctionEntry, PollSite::LoopBackEdge, PollSite::BulkGranule })
            CHECK(polls.count(site) == referencePolls.count(site));
    }
}

TEST_CASE("RuntimeStubs.nestedInvocationFitsItsBytes")
{
    // A host function that invokes the guest again takes the host stack of one nested invocation below its
    // caller's frames: the host call's stub, the host function, the entry, the trampoline and the adapter,
    // and the callee's own frame. Each level's step, measured where every host call starts, stays within the
    // published NestedInvocationBytes, the bound requiredNativeStack() counts per nesting, on every target
    // and in both modes.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Nesting = std::string_view { R"((module
  (import "host" "nest" (func $nest (param i32) (result i32)))
  (func (param i32) (result i32) (call $nest (local.get 0))))
)" };
    constexpr auto Levels = HarnessLimits.maxNestedInvocations - 1;
    auto addresses = std::vector<std::uintptr_t> {};
    auto const importsOf = [&addresses](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                        .results = { isoline::binary::I32 } },
            isoline::runtime::makeHostFunction(
                [&addresses](isoline::runtime::HostContext& context,
                             std::span<Value const> arguments,
                             std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                    addresses.push_back(isoline::execution::currentStackAddress());
                    auto const remaining = std::get<isoline::runtime::I32>(arguments[0]).bits;
                    results[0] = isoline::runtime::I32 { .bits = remaining };
                    if (remaining == 0)
                        return {};
                    auto const& caller = context.store().moduleInstance(*context.callerInstance());
                    auto const deeper =
                        std::array<Value, 1> { isoline::runtime::I32 { .bits = remaining - 1 } };
                    return context.invoke(caller.functions[1], deeper, results);
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    for (auto const mode:
         { isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic })
    {
        CAPTURE(mode);
        addresses.clear();
        auto created = CompiledInstance::create(
            moduleOf(Nesting), hostConfig(mode, {}), InstanceOptions { .imports = importsOf });
        REQUIRE(created.has_value());
        auto const arguments = std::array<Value, 1> { isoline::runtime::I32 { .bits = Levels } };
        auto const called = (*created)->call(0, arguments);
        REQUIRE(called.has_value());
        REQUIRE(addresses.size() == std::size_t { Levels } + 1);
        auto deepest = std::uintptr_t { 0 };
        for (auto const level: std::views::iota(std::size_t { 1 }, addresses.size()))
        {
            REQUIRE(addresses[level] < addresses[level - 1]);
            deepest = std::max(deepest, addresses[level - 1] - addresses[level]);
        }
        INFO("one nested invocation took " << deepest << " bytes of host stack");
        // The measurement, against the bound, for the reports (F7).
        std::cout << std::format("nested invocation ({}): {} bytes, against NestedInvocationBytes {}\n",
                                 mode == isoline::runtime::ExecutionMode::Production ? "production"
                                                                                     : "deterministic",
                                 deepest,
                                 isoline::execution::NestedInvocationBytes);
        CHECK(deepest <= isoline::execution::NestedInvocationBytes);
    }
}

TEST_CASE("RuntimeStubs.atomicStubsCheckInTrapOrder")
{
    // wait32, wait64 and notify make their checks in runtime::AtomicTrapOrderTable's order, before any poll:
    // a wait's alignment, sharing, then bounds; notify's alignment, then bounds. On StubModule's unshared
    // memory every wait traps, and an in-bounds notify wakes no one. (A shared memory's waits and wakes are
    // compiled once a compile admits one: P21b's backend tasks.)
    struct Row
    {
        std::string_view name;
        RuntimeStub stub;
        std::vector<uint64_t> words;  ///< (memory, address, offset, operands...).
        std::optional<TrapCode> trap; ///< None: it succeeds, with value 0.
    };
    constexpr auto Past = uint64_t { 65'536 }; // the first offset past the memory's one page
    constexpr auto Forever = static_cast<uint64_t>(-1);
    auto const rows = std::to_array<Row>({
        { "wait32, aligned, in bounds: sharing",
          RuntimeStub::AtomicWait32,
          { 0, 0, 0, 0, Forever },
          TrapCode::ExpectedSharedMemory },
        { "wait32, unaligned: alignment before sharing",
          RuntimeStub::AtomicWait32,
          { 0, 2, 0, 0, Forever },
          TrapCode::UnalignedAtomic },
        { "wait32, unaligned by its offset",
          RuntimeStub::AtomicWait32,
          { 0, 0, 1, 0, Forever },
          TrapCode::UnalignedAtomic },
        { "wait32, unaligned and out of bounds: alignment first",
          RuntimeStub::AtomicWait32,
          { 0, Past + 1, 0, 0, Forever },
          TrapCode::UnalignedAtomic },
        { "wait32, aligned, out of bounds: sharing before bounds",
          RuntimeStub::AtomicWait32,
          { 0, Past, 0, 0, Forever },
          TrapCode::ExpectedSharedMemory },
        { "wait64, aligned to 4 only",
          RuntimeStub::AtomicWait64,
          { 0, 4, 0, 0, Forever },
          TrapCode::UnalignedAtomic },
        { "wait64, aligned, in bounds: sharing",
          RuntimeStub::AtomicWait64,
          { 0, 8, 0, 0, Forever },
          TrapCode::ExpectedSharedMemory },
        { "notify, in bounds: no waiters on an unshared memory",
          RuntimeStub::AtomicNotify,
          { 0, 4, 0, 1 },
          std::nullopt },
        { "notify, unaligned", RuntimeStub::AtomicNotify, { 0, 2, 0, 1 }, TrapCode::UnalignedAtomic },
        { "notify, unaligned and out of bounds: alignment first",
          RuntimeStub::AtomicNotify,
          { 0, Past + 2, 0, 1 },
          TrapCode::UnalignedAtomic },
        { "notify, aligned, out of bounds",
          RuntimeStub::AtomicNotify,
          { 0, Past, 0, 1 },
          TrapCode::OutOfBoundsMemoryAccess },
        { "notify, its last word in bounds", RuntimeStub::AtomicNotify, { 0, Past - 4, 0, 1 }, std::nullopt },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        for (auto const interrupted: { false, true })
        {
            // An interrupt pending changes nothing: the checks come before a wait's AtomicWait poll, and
            // notify does not poll.
            INFO("interrupted " << interrupted);
            auto instance = instanceOf(StubModule);
            if (interrupted)
                instance->store().interrupter()->interrupt();
            auto const result = runStub(*instance, row.stub, row.words);
            if (row.trap)
            {
                CHECK(result.status == Pending);
                CHECK(pendingTrapOf(*instance) == row.trap);
                continue;
            }
            CHECK(result.status == isoline::compiler::StubSucceeded);
            CHECK(result.value == 0);
        }
    }
}

TEST_CASE("RuntimeStubs.sharedStubsRun", "[threading]")
{
    // On a shared memory: memory.init and memory.fill write in relaxed steps (D5) and trap past its length,
    // and a wait polls before it parks, so that an interrupt pending fails its poll, and one made while it
    // is parked wakes it with the trap.
    constexpr auto SharedModule = std::string_view { R"((module
  (memory 1 1 shared)
  (data "abcdefgh"))
)" };
    constexpr auto Past = uint64_t { 65'536 };
    constexpr auto Forever = static_cast<uint64_t>(-1);
    auto instance = instanceOf(SharedModule);
    auto& store = instance->store();
    auto const& shared = store.memory(store.moduleInstance(0).memories[0]).shared();
    REQUIRE(shared != nullptr);
    SECTION("init and fill write, and trap past the length")
    {
        CHECK(runStub(*instance, RuntimeStub::SharedMemoryInit, { 0, 0, 10, 2, 4 }).status == StubSucceeded);
        CHECK(runStub(*instance, RuntimeStub::SharedMemoryFill, { 0, 30, 0x41, 2 }).status == StubSucceeded);
        auto const text = [&](std::size_t offset, std::size_t size) {
            return std::string { reinterpret_cast<char const*>(shared->base() + offset), size };
        };
        CHECK(text(10, 4) == "cdef");
        CHECK(text(30, 2) == "AA");
        CHECK(runStub(*instance, RuntimeStub::SharedMemoryInit, { 0, 0, Past - 1, 0, 2 }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(runStub(*instance, RuntimeStub::SharedMemoryFill, { 0, Past - 1, 0x41, 2 }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::OutOfBoundsMemoryAccess);
    }
    SECTION("a wait whose values differ, or whose timeout is none, does not park")
    {
        CHECK(runStub(*instance, RuntimeStub::AtomicWait32, { 0, 0, 0, 1, Forever }).value == 1);
        CHECK(runStub(*instance, RuntimeStub::AtomicWait32, { 0, 0, 0, 0, 0 }).value == 2);
    }
    SECTION("an interrupt pending fails the wait's poll")
    {
        store.interrupter()->interrupt();
        CHECK(runStub(*instance, RuntimeStub::AtomicWait32, { 0, 0, 0, 0, Forever }).status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::Interrupted);
    }
    SECTION("an interrupt made while the wait is parked wakes it with the trap")
    {
        auto interrupter = std::thread { [&] {
            while (shared->waiters().waiters() == 0)
                std::this_thread::yield();
            store.interrupter()->interrupt();
        } };
        auto const result = runStub(*instance, RuntimeStub::AtomicWait32, { 0, 0, 0, 0, Forever });
        interrupter.join();
        CHECK(result.status == Pending);
        CHECK(pendingTrapOf(*instance) == TrapCode::Interrupted);
    }
}

TEST_CASE("RuntimeStubs.waitPollsTheLeaseUnlessObserved", "[threading]")
{
    // A wait's AtomicWait poll (D7 step 2) settles the lease only on an observed store, whose polls go
    // through Store::poll(); on any other it counts down the lent countdown, as generated code's own polls
    // do, and the store's budget stays lent: its steps taken are not written back until generated code
    // settles. The wait compares unequal, so it never parks.
    constexpr auto SharedModule = std::string_view { "(module (memory 1 1 shared))" };
    constexpr auto Forever = static_cast<uint64_t>(-1);
    auto const unequal = std::vector<uint64_t> { 0, 0, 0, 1, Forever };
    struct Row
    {
        std::string_view name;
        bool isObserved;     ///< Whether the store has a poll observer.
        uint64_t stepsLent;  ///< The countdown generated code holds at the call (unobserved only).
        uint64_t status;     ///< What the stub returns.
        uint64_t stepsLeft;  ///< The countdown after it.
        uint64_t stepsTaken; ///< The store's steps taken after it.
    };
    auto const rows = std::to_array<Row>({
        { "unobserved: the lent countdown, nothing settled", false, 6, StubSucceeded, 5, 0 },
        { "unobserved, no step left: the step limit", false, 0, Pending, 0, 0 },
        { "observed: through the store, a step charged", true, 0, StubSucceeded, 0, 1 },
    });
    for (auto const& row: rows)
    {
        DYNAMIC_SECTION(row.name)
        {
            auto polls = PollCounter {};
            auto instance = instanceOf(SharedModule,
                                       InstanceOptions { .limits = harnessLimitsWith([](StoreLimits& limits) {
                                                             limits.maxSteps = 10;
                                                         }),
                                                         .observer = row.isObserved ? &polls : nullptr });
            auto result = isoline::compiler::StubResult {};
            auto stepsLeft = uint64_t { 0 };
            auto stepsTaken = uint64_t { 0 };
            instance->lent([&](ExecutionState& state, InstanceContext const& context) {
                if (!row.isObserved)
                    state.stepsLeft = row.stepsLent;
                result = callStub(rowOf(RuntimeStub::AtomicWait32).entry, state, context, unequal);
                stepsLeft = state.stepsLeft;
                stepsTaken = instance->store().used(isoline::runtime::Limit::Steps);
            });
            CHECK(result.status == row.status);
            CHECK(stepsLeft == row.stepsLeft);
            CHECK(stepsTaken == row.stepsTaken);
            if (row.status == StubSucceeded)
                CHECK(result.value == 1);
            else
                CHECK(pendingTrapOf(*instance) == TrapCode::StepLimitExceeded);
            CHECK(polls.count(PollSite::AtomicWait) == (row.isObserved ? 1U : 0U));
        }
    }
}
