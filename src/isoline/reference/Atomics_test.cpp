// SPDX-License-Identifier: Apache-2.0
//
// The reference interpreter's threads instructions (plan D3–D10, Task 9): every atomic access row against the
// scalar kernels, the trap order, wait and notify on an unshared memory, the Atomic poll only when observed,
// and shared memories read and written by agents on threads of their own, which clang-tsan holds free of data
// races.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <future>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/reference/Atomics.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/AgentGuards.hpp>
#include <isoline/runtime/testing/AtomicModules.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::FeatureSet;
using isoline::binary::AtomicAccessTable;
using isoline::binary::AtomicOperation;
using isoline::binary::ExternKind;
using isoline::binary::Sharing;
using isoline::reference::atomicNextValue;
using isoline::reference::AtomicWrite;
using isoline::reference::executeAtomicStep;
using isoline::reference::ReferenceInterpreter;
using isoline::runtime::AtomicMemory;
using isoline::runtime::AtomicOperands;
using isoline::runtime::ExternValue;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::IPollObserver;
using isoline::runtime::PollSite;
using isoline::runtime::SharedLinearMemory;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::InitialBytes;
using isoline::runtime::testing::initialValue;
using isoline::runtime::testing::InterruptOnExit;
using isoline::runtime::testing::memoryOf;
using isoline::runtime::testing::moduleOfRow;
using isoline::runtime::testing::nameOf;
using isoline::runtime::testing::PollCounter;
using isoline::runtime::testing::PollTrigger;
using isoline::runtime::testing::Sharings;
using isoline::runtime::testing::valueOf;
using isoline::runtime::testing::WrittenBy;
using isoline::runtime::testing::yieldUntil;

namespace
{

/// Whether a compare-exchange finds what it expects.
enum class CompareMatch : uint8_t
{
    No,
    Yes,
};

/// How long a test waits for an agent's thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 60 };

/// What a call returns: its results, or the trap it ended with.
using CallResult = std::expected<std::vector<Value>, Trap>;

/// One agent of the threads proposal: a store of its own, running the reference interpreter, with one
/// instance of a module compiled from text. Constructed on the test's thread; call() may run on any one
/// thread at a time.
class Agent
{
  public:
    /// An agent instantiating @p text, whose only import, if any, is @p memory.
    /// @param text The module, in the text format.
    /// @param memory The shared memory it imports, or null when it imports nothing.
    /// @param observer Observes the store's polls, or null.
    explicit Agent(std::string_view text,
                   std::shared_ptr<SharedLinearMemory> const& memory = nullptr,
                   IPollObserver* observer = nullptr):
        _store { StoreLimits {}, StoreServices { .allocator = _allocator, .pollObserver = observer } }
    {
        auto const bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());
        auto validated =
            isoline::validate::ValidatedModule::load(*bytes,
                                                     FeatureSet::all(),
                                                     isoline::binary::DecodeLimits {},
                                                     isoline::validate::BodyOrder::InSectionOrder,
                                                     FeatureSet::none());
        REQUIRE(validated.has_value());
        auto imports = std::vector<ExternValue> {};
        if (memory != nullptr)
        {
            auto const imported = _store.importSharedMemory(memory);
            REQUIRE(imported.has_value());
            imports.push_back(ExternValue { .kind = ExternKind::Memory, .address = *imported });
        }
        auto const address =
            isoline::runtime::instantiate(_store, _interpreter, std::move(*validated), imports);
        REQUIRE(address.has_value());
        _address = *address;
    }

    /// Calls the instance's function @p index with @p args.
    /// @return Its results, or its trap.
    [[nodiscard]] CallResult call(uint32_t index, std::vector<Value> const& args = {})
    {
        auto const function = _store.moduleInstance(_address).functions.at(index);
        auto results = std::vector<Value>(_store.functionType(function).results.size());
        auto const outcome =
            isoline::runtime::invokeChecked(_store, _interpreter, function, args, results).outcome;
        if (outcome)
            return results;
        if (auto const* trapped = std::get_if<Trap>(&outcome.error()))
            return std::unexpected { *trapped };
        return std::unexpected { Trap { TrapCode::Unreachable } }; // no test throws
    }

    /// The instance's memory 0, shared.
    [[nodiscard]] std::shared_ptr<SharedLinearMemory> const& sharedMemory()
    {
        return _store.memory(_store.moduleInstance(_address).memories.at(0)).shared();
    }

    /// The bytes of the instance's memory 0 from @p offset, @p count of them, shared or not.
    [[nodiscard]] std::vector<std::byte> bytes(uint64_t offset, std::size_t count)
    {
        auto& memory = _store.memory(_store.moduleInstance(_address).memories.at(0));
        auto result = std::vector<std::byte>(count);
        if (memory.shared() != nullptr)
            memory.shared()->read(offset, result);
        else
            std::ranges::copy(memory.bytes().subspan(offset, count), result.begin());
        return result;
    }

    /// The store, as the test's thread reads it.
    [[nodiscard]] Store& store() noexcept { return _store; }

  private:
    HeapMemoryAllocator _allocator;
    Store _store;
    ReferenceInterpreter _interpreter;
    uint32_t _address = 0;
};

/// The single result of @p called, as raw bits; fails the test when it trapped.
uint64_t resultOf(CallResult const& called)
{
    REQUIRE(called.has_value());
    REQUIRE(called->size() == 1);
    if (auto const* value = std::get_if<I32>(&called->front()))
        return value->bits;
    return std::get<I64>(called->front()).bits;
}

/// The trap @p called ended with; fails the test when it returned.
TrapCode trapOf(CallResult const& called)
{
    REQUIRE_FALSE(called.has_value());
    return called.error().code;
}

} // namespace

TEST_CASE("ReferenceAtomics.everyRowExecutes", "[atomics]")
{
    // One module per row, on a shared memory and on an unshared one: what it pushes and what it leaves in its
    // bytes are what the AtomicAccess kernels make of the bytes it found, operands wrapped to its width.
    constexpr auto Address = uint64_t { 8 };
    for (auto const [index, row]: core::views::enumerate(AtomicAccessTable))
        for (auto const sharing: Sharings)
        {
            auto const& text = isoline::binary::opcodeInfo(row.opcode).text;
            INFO(text << " (" << nameOf(sharing) << ")");
            auto agent = Agent { moduleOfRow(row, memoryOf(sharing)) };
            auto const old = initialValue(Address, row.widthBytes);
            // A compare-exchange expects what is there, so that it writes; every other row takes one operand.
            auto const operands = row.operation == AtomicOperation::CompareExchange
                                      ? AtomicOperands { old, 0xFEDC'BA98'7654'3210 }
                                      : AtomicOperands { 0x0123'4567'89AB'CDEF, 0 };
            auto args = std::vector<Value> { I32 { static_cast<uint32_t>(Address) } };
            for (auto const operand: std::span { operands }.first(
                     isoline::binary::atomicOperationRow(row.operation).valueOperands))
                args.push_back(valueOf(row, operand));
            auto const called = agent.call(0, args);
            REQUIRE(called.has_value());
            if (row.operation != AtomicOperation::Store)
                CHECK(resultOf(called) == old);
            auto const expected = WrittenBy.at(static_cast<std::size_t>(index))(old, operands);
            auto written = uint64_t { 0 };
            for (auto const [byte, value]: core::views::enumerate(agent.bytes(Address, row.widthBytes)))
                written |= uint64_t { std::to_integer<uint8_t>(value) } << (8U * static_cast<uint32_t>(byte));
            CHECK(written == expected);
            // Nothing past its width changes.
            CHECK(agent.bytes(Address + row.widthBytes, 1).front()
                  == static_cast<std::byte>(0xA0 + Address + row.widthBytes));
            if (row.operation != AtomicOperation::CompareExchange)
                continue;
            // A compare-exchange expecting anything else writes nothing and returns what is there.
            auto const before = agent.bytes(Address, row.widthBytes);
            auto mismatch = std::vector<Value> { I32 { static_cast<uint32_t>(Address) } };
            mismatch.push_back(valueOf(row, written ^ 1U));
            mismatch.push_back(valueOf(row, 0));
            CHECK(resultOf(agent.call(0, mismatch)) == written);
            CHECK(agent.bytes(Address, row.widthBytes) == before);
        }
}

TEST_CASE("ReferenceAtomics.stepComputesEachOperationPlainly", "[atomics]")
{
    // The reference's own step (B-I1) against values worked out by hand rather than by the kernels the other
    // engines run: the operands wrap to the access's width, and what it writes is masked to it.
    struct Case
    {
        AtomicOperation operation;
        uint32_t widthBytes;
        uint64_t old;
        AtomicOperands operands;
        uint64_t next;
    };
    using enum AtomicOperation;
    constexpr auto Cases = std::to_array<Case>({
        { .operation = Load, .widthBytes = 4, .old = 0xDEAD'BEEF, .operands = { 0, 0 }, .next = 0xDEAD'BEEF },
        { .operation = Store,
          .widthBytes = 2,
          .old = 0x1234,
          .operands = { 0xABCD'5678, 0 },
          .next = 0x5678 },
        { .operation = Add, .widthBytes = 1, .old = 0xFF, .operands = { 0x0102, 0 }, .next = 0x01 },
        { .operation = Sub, .widthBytes = 1, .old = 0x05, .operands = { 0x0107, 0 }, .next = 0xFE },
        { .operation = Sub, .widthBytes = 8, .old = 0, .operands = { 1, 0 }, .next = 0xFFFF'FFFF'FFFF'FFFF },
        { .operation = And, .widthBytes = 2, .old = 0xF0F0, .operands = { 0xFFFF'0FF0, 0 }, .next = 0x00F0 },
        { .operation = Or, .widthBytes = 4, .old = 0xFF, .operands = { 0x1'0000'FF00, 0 }, .next = 0xFFFF },
        { .operation = Xor, .widthBytes = 2, .old = 0xFFFF, .operands = { 0xF0F0'00FF, 0 }, .next = 0xFF00 },
        { .operation = Exchange, .widthBytes = 1, .old = 0x12, .operands = { 0x1AB, 0 }, .next = 0xAB },
        // The expected value's bits past the width are ignored, and the replacement wraps.
        { .operation = CompareExchange,
          .widthBytes = 1,
          .old = 0xA8,
          .operands = { 0x1A8, 0x1FF },
          .next = 0xFF },
        { .operation = CompareExchange,
          .widthBytes = 4,
          .old = 0xFFFF'FFFF,
          .operands = { 0xFFFF'FFFF'FFFF'FFFF, 7 },
          .next = 7 },
        { .operation = CompareExchange, .widthBytes = 2, .old = 0xA8, .operands = { 0xA9, 1 }, .next = 0xA8 },
    });
    for (auto const& entry: Cases)
    {
        INFO(std::format("operation {} width {}", std::to_underlying(entry.operation), entry.widthBytes));
        CHECK(atomicNextValue(entry.operation, entry.widthBytes, entry.old, entry.operands) == entry.next);
    }
}

TEST_CASE("ReferenceAtomics.stepWritesOnlyWhereItWrites", "[atomics]")
{
    // On a shared memory and an unshared one alike: every row pushes what the bytes held (a store 0), leaves
    // in them what atomicNextValue() makes of them and nothing past its width, and says it wrote except for a
    // load and a compare-exchange that did not match, which leave the bytes as they were.
    constexpr auto Address = uint64_t { 8 };
    for (auto const& row: AtomicAccessTable)
        for (auto const sharing: Sharings)
            for (auto const matches: { CompareMatch::No, CompareMatch::Yes })
            {
                if (matches == CompareMatch::Yes && row.operation != AtomicOperation::CompareExchange)
                    continue;
                auto const& text = isoline::binary::opcodeInfo(row.opcode).text;
                INFO(text << " (" << nameOf(sharing) << ")");
                alignas(8) auto bytes = std::array<std::byte, 24> {};
                for (auto const [index, byte]: core::views::enumerate(bytes))
                    byte = static_cast<std::byte>(0xA0 + index);
                auto const old = initialValue(Address, row.widthBytes);
                auto const expected = matches == CompareMatch::Yes ? old : old ^ 1U;
                auto const operands = row.operation != AtomicOperation::CompareExchange
                                          ? AtomicOperands { 0x0123'4567'89AB'CDEF, 0 }
                                          : AtomicOperands { expected, 0x55 };
                auto const memory =
                    AtomicMemory { .base = bytes.data(), .length = bytes.size(), .sharing = sharing };
                auto const step = executeAtomicStep(row, memory, Address, operands);
                CHECK(step.result == (row.operation == AtomicOperation::Store ? 0 : old));
                auto const writes =
                    row.operation != AtomicOperation::Load
                    && (row.operation != AtomicOperation::CompareExchange || matches == CompareMatch::Yes);
                CHECK(step.write == (writes ? AtomicWrite::Written : AtomicWrite::None));
                auto written = uint64_t { 0 };
                for (auto const index: std::views::iota(0U, uint32_t { row.widthBytes }))
                    written |= uint64_t { std::to_integer<uint8_t>(bytes[Address + index]) } << (8U * index);
                CHECK(written == atomicNextValue(row.operation, row.widthBytes, old, operands));
                CHECK(bytes[Address + row.widthBytes]
                      == static_cast<std::byte>(0xA0 + Address + row.widthBytes));
            }
}

TEST_CASE("ReferenceAtomics.cmpxchg8WrapsExpected", "[atomics]")
{
    // A narrow compare-exchange wraps its expected operand to its width: 0x1A8 and 0xFFFF'FFFF'FFFF'FFA8
    // expect the byte 0xA8, so each swaps, and returns the byte zero-extended.
    for (auto const sharing: Sharings)
    {
        INFO(nameOf(sharing));
        auto agent = Agent { std::format(
            R"((module {} (data (i32.const 0) "{}")
                 (func (param i32 i32 i32) (result i32)
                   (i32.atomic.rmw8.cmpxchg_u (local.get 0) (local.get 1) (local.get 2)))
                 (func (param i32 i64 i64) (result i64)
                   (i64.atomic.rmw8.cmpxchg_u (local.get 0) (local.get 1) (local.get 2)))))",
            memoryOf(sharing),
            InitialBytes) };
        CHECK(resultOf(agent.call(0, { I32 { 8 }, I32 { 0x1A8 }, I32 { 0x155 } })) == 0xA8);
        CHECK(agent.bytes(8, 1).front() == std::byte { 0x55 });
        CHECK(resultOf(agent.call(1, { I32 { 9 }, I64 { 0xFFFF'FFFF'FFFF'FFA9 }, I64 { 0x66 } })) == 0xA9);
        CHECK(agent.bytes(9, 1).front() == std::byte { 0x66 });
        // A mismatch writes nothing and returns what is there.
        CHECK(resultOf(agent.call(0, { I32 { 10 }, I32 { 0xAB }, I32 { 0x77 } })) == 0xAA);
        CHECK(agent.bytes(10, 1).front() == std::byte { 0xAA });
    }
}

TEST_CASE("ReferenceAtomics.memory64EffectiveAddressWraps", "[atomics]")
{
    // On a memory64, address plus offset may overflow 64 bits: the wrapped sum 0x10 is aligned and in bounds,
    // yet the true one is not, so the access traps out of bounds rather than reaching byte 0x10.
    for (auto const sharing: Sharings)
    {
        INFO(nameOf(sharing));
        auto agent = Agent { std::format(
            R"((module (memory i64 1 1{})
                 (func (param i64) (result i32) (i32.atomic.load offset=0xFFFFFFFFFFFFFFF0 (local.get 0)))))",
            sharing == Sharing::Shared ? " shared" : "") };
        CHECK(trapOf(agent.call(0, { I64 { 0x20 } })) == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("ReferenceAtomics.addressPastTheEndTraps", "[atomics]")
{
    // An aligned address beyond the memory's end, not just straddling it: the bounds check must not
    // compute length - effective, which would wrap and let the access through.
    for (auto const sharing: Sharings)
    {
        INFO(nameOf(sharing));
        auto agent = Agent { std::format(
            R"((module (memory 1 1{})
                 (func (param i32) (result i32) (i32.atomic.load (local.get 0)))))",
            sharing == Sharing::Shared ? " shared" : "") };
        CHECK(trapOf(agent.call(0, { I32 { 65'540 } })) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(trapOf(agent.call(0, { I32 { 0x7FFF'FFFC } })) == TrapCode::OutOfBoundsMemoryAccess);
    }
}

TEST_CASE("ReferenceAtomics.unalignedTraps", "[atomics]")
{
    // Every row wider than a byte traps UnalignedAtomic at an address its width does not divide, shared or
    // not, and the alignment is the effective address's: base plus offset.
    for (auto const& row: AtomicAccessTable)
    {
        if (row.widthBytes == 1)
            continue;
        for (auto const sharing: Sharings)
        {
            INFO(isoline::binary::opcodeInfo(row.opcode).text << " (" << nameOf(sharing) << ")");
            auto agent = Agent { moduleOfRow(row, memoryOf(sharing)) };
            auto args = std::vector<Value> { I32 { 1 } };
            for (auto const index: std::views::iota(
                     0U, uint32_t { isoline::binary::atomicOperationRow(row.operation).valueOperands }))
                args.push_back(valueOf(row, index));
            CHECK(trapOf(agent.call(0, args)) == TrapCode::UnalignedAtomic);
            CHECK(agent.bytes(0, 16) == Agent { moduleOfRow(row, memoryOf(sharing)) }.bytes(0, 16));
        }
    }
    auto agent = Agent {
        R"((module (memory 1 1 shared)
                               (func (param i32) (result i32) (i32.atomic.load offset=1 (local.get 0)))
                               (func (param i32) (result i32) (memory.atomic.notify offset=2 (local.get 0) (i32.const 1)))
                               (func (param i32) (result i32)
                                 (memory.atomic.wait32 offset=1 (local.get 0) (i32.const 0) (i64.const 0)))))"
    };
    CHECK(trapOf(agent.call(0, { I32 { 0 } })) == TrapCode::UnalignedAtomic);
    CHECK(resultOf(agent.call(0, { I32 { 3 } })) == 0);
    CHECK(trapOf(agent.call(1, { I32 { 0 } })) == TrapCode::UnalignedAtomic);
    CHECK(resultOf(agent.call(1, { I32 { 2 } })) == 0);
    CHECK(trapOf(agent.call(2, { I32 { 0 } })) == TrapCode::UnalignedAtomic);
}

TEST_CASE("ReferenceAtomics.waitOnUnsharedTraps", "[atomics]")
{
    // An aligned, in-bounds wait on an unshared memory traps ExpectedSharedMemory before it compares or
    // polls.
    auto counter = PollCounter {};
    auto agent = Agent { R"((module (memory 1 1)
                               (func (result i32) (memory.atomic.wait32 (i32.const 4) (i32.const 0) (i64.const 0)))
                               (func (result i32) (memory.atomic.wait64 (i32.const 8) (i64.const 1) (i64.const -1)))))",
                         nullptr,
                         &counter };
    CHECK(trapOf(agent.call(0)) == TrapCode::ExpectedSharedMemory);
    CHECK(trapOf(agent.call(1)) == TrapCode::ExpectedSharedMemory);
    CHECK(counter.count(PollSite::AtomicWait) == 0);
}

TEST_CASE("ReferenceAtomics.notifyOnUnsharedReturnsZero", "[atomics]")
{
    // A notify on an unshared memory has no waiter to wake: it counts 0 after its checks, which still trap.
    auto agent = Agent {
        R"((module (memory 1 1)
                               (func (param i32 i32) (result i32) (memory.atomic.notify (local.get 0) (local.get 1)))))"
    };
    CHECK(resultOf(agent.call(0, { I32 { 4 }, I32 { 5 } })) == 0);
    CHECK(resultOf(agent.call(0, { I32 { 65'532 }, I32 { 0xFFFF'FFFF } })) == 0);
    CHECK(trapOf(agent.call(0, { I32 { 65'536 }, I32 { 1 } })) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(trapOf(agent.call(0, { I32 { 2 }, I32 { 1 } })) == TrapCode::UnalignedAtomic);
}

TEST_CASE("ReferenceAtomics.notifyWakesWaiters", "[threading][atomics]")
{
    // A notify wakes at most its count of the waiters parked on its address, and counts those it woke: none
    // at another address or for a count of 0, then the one parked, whose wait returns 0 (ok).
    constexpr auto Text = R"((module (memory (export "m") 1 1 shared)
        (func (result i32) (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))
        (func (param i32 i32) (result i32) (memory.atomic.notify (local.get 0) (local.get 1)))))";
    auto waiter = Agent { Text };
    auto notifier = Agent { R"((module (import "host" "m" (memory 1 1 shared))
        (func (param i32 i32) (result i32) (memory.atomic.notify (local.get 0) (local.get 1)))))",
                            waiter.sharedMemory() };
    auto const memory = waiter.sharedMemory();
    auto waiting = std::async(std::launch::async, [&waiter] { return resultOf(waiter.call(0)); });
    auto const interruptOnExit = InterruptOnExit { { waiter.store().interrupter() } };
    REQUIRE(yieldUntil([&memory] { return memory->waiters().waiters() != 0; }, Deadline));
    CHECK(resultOf(notifier.call(0, { I32 { 4 }, I32 { 1 } })) == 0);
    CHECK(resultOf(notifier.call(0, { I32 { 0 }, I32 { 0 } })) == 0);
    CHECK(memory->waiters().waiters() == 1);
    CHECK(resultOf(notifier.call(0, { I32 { 0 }, I32 { 2 } })) == 1);
    REQUIRE(waiting.wait_for(Deadline) == std::future_status::ready);
    CHECK(waiting.get() == 0);
    CHECK(memory->waiters().waiters() == 0);
}

TEST_CASE("ReferenceAtomics.wait32ComparesOnlyItsFourBytes", "[atomics]")
{
    // A wait32 loads and compares the 4 bytes at its address and no others: with different neighbours it
    // times out on its own value and is not-equal on another, and it writes none of the bytes around it.
    auto agent = Agent { R"((module (memory 1 1 shared)
        (data (i32.const 0) "\aa\bb\cc\dd\04\03\02\01\ee\ff\11\22")
        (func (param i32) (result i32) (memory.atomic.wait32 (i32.const 4) (local.get 0) (i64.const 0)))))" };
    auto const before = agent.bytes(0, 12);
    CHECK(resultOf(agent.call(0, { I32 { 0x0102'0304 } })) == 2); // timed-out
    CHECK(resultOf(agent.call(0, { I32 { 0x0102'0305 } })) == 1); // not-equal
    CHECK(agent.bytes(0, 12) == before);
}

TEST_CASE("ReferenceAtomics.overlappingCopyOnSharedMemory", "[atomics]")
{
    // memory.copy within a shared memory is a memmove in either direction.
    constexpr auto Text = R"((module (memory 1 1 shared)
        (data (i32.const 0) "0123456789")
        (func (param i32 i32 i32) (memory.copy (local.get 0) (local.get 1) (local.get 2)))))";
    auto const text = [](std::string_view bytes) {
        auto const span = std::as_bytes(std::span { bytes });
        return std::vector<std::byte>(span.begin(), span.end());
    };
    auto upwards = Agent { Text };
    REQUIRE(upwards.call(0, { I32 { 2 }, I32 { 0 }, I32 { 8 } }).has_value());
    CHECK(upwards.bytes(0, 10) == text("0101234567"));
    auto downwards = Agent { Text };
    REQUIRE(downwards.call(0, { I32 { 0 }, I32 { 2 }, I32 { 8 } }).has_value());
    CHECK(downwards.bytes(0, 10) == text("2345678989"));
}

TEST_CASE("ReferenceAtomics.atomicPollOnlyWhenObserved", "[atomics]")
{
    // Every threads instruction but a wait polls PollSite::Atomic when the store has a poll observer, before
    // it checks its address; without one it takes none (PollEmission::ObserverOnly), so it runs alike and
    // charges the same steps either way.
    constexpr auto Text = R"((module (memory 1 1 shared)
        (func (result i32)
          (i32.atomic.store (i32.const 0) (i32.const 7))
          (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
          (atomic.fence)
          (drop (memory.atomic.notify (i32.const 0) (i32.const 1)))
          (i32.atomic.load (i32.const 0)))
        (func (result i32) (i32.atomic.load (i32.const 65536)))))";
    auto counter = PollCounter {};
    auto observed = Agent { Text, nullptr, &counter };
    CHECK(resultOf(observed.call(0)) == 8);
    CHECK(counter.count(PollSite::Atomic) == 5);
    CHECK(counter.count(PollSite::AtomicWait) == 0);
    // The poll comes before the checks: an access out of bounds has polled.
    CHECK(trapOf(observed.call(1)) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(counter.count(PollSite::Atomic) == 6);
    CHECK(isoline::runtime::PollSiteTable[static_cast<std::size_t>(PollSite::Atomic)].emission
          == isoline::runtime::PollEmission::ObserverOnly);

    auto unobserved = Agent { Text };
    CHECK(resultOf(unobserved.call(0)) == 8);
    CHECK(counter.count(PollSite::FunctionEntry) == 2);

    // An interrupt there ends the call: an observer that interrupts at the second Atomic poll stops it before
    // the add.
    auto trigger = PollCounter { PollTrigger { .site = PollSite::Atomic, .ordinal = 2 } };
    auto interrupted = Agent { Text, nullptr, &trigger };
    trigger.interruptAtTrigger(interrupted.store().interrupter());
    CHECK(trapOf(interrupted.call(0)) == TrapCode::Interrupted);
    CHECK(interrupted.bytes(0, 4)
          == std::vector { std::byte { 7 }, std::byte { 0 }, std::byte { 0 }, std::byte { 0 } });

    // At the third the fence ends it, at the fourth the notify: each after the add.
    for (auto const ordinal: { 3U, 4U })
    {
        auto late = PollCounter { PollTrigger { .site = PollSite::Atomic, .ordinal = ordinal } };
        auto agent = Agent { Text, nullptr, &late };
        late.interruptAtTrigger(agent.store().interrupter());
        CHECK(trapOf(agent.call(0)) == TrapCode::Interrupted);
        CHECK(agent.bytes(0, 4)
              == std::vector { std::byte { 8 }, std::byte { 0 }, std::byte { 0 }, std::byte { 0 } });
    }
}

TEST_CASE("ReferenceAtomics.waitTakesNoAtomicPoll", "[atomics]")
{
    // D7 step 2: a wait's only poll is AtomicWait, observed or not, so its steps and schedule points are the
    // same either way.
    auto counter = PollCounter {};
    auto agent = Agent { R"((module (memory 1 1 shared)
                               (func (result i32) (memory.atomic.wait32 (i32.const 0) (i32.const 1) (i64.const 0)))
                               (func (result i32) (memory.atomic.wait64 (i32.const 8) (i64.const 0) (i64.const 0)))))",
                         nullptr,
                         &counter };
    CHECK(resultOf(agent.call(0)) == 1); // not-equal
    CHECK(resultOf(agent.call(1)) == 2); // timed-out
    CHECK(counter.count(PollSite::AtomicWait) == 2);
    CHECK(counter.count(PollSite::Atomic) == 0);
}

TEST_CASE("ReferenceAtomics.waitEndsOnAnInterrupt", "[threading][atomics]")
{
    // An interrupt ends a wait at its AtomicWait poll, before it parks, and while it is parked: either way
    // the call traps as interrupted.
    constexpr auto Text = R"((module (memory 1 1 shared)
        (func (result i32) (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))))";
    auto trigger = PollCounter { PollTrigger { .site = PollSite::AtomicWait, .ordinal = 1 } };
    auto polled = Agent { Text, nullptr, &trigger };
    trigger.interruptAtTrigger(polled.store().interrupter());
    CHECK(trapOf(polled.call(0)) == TrapCode::Interrupted);

    auto parked = Agent { Text };
    auto const memory = parked.sharedMemory();
    auto const interrupter = parked.store().interrupter();
    auto waiting = std::async(std::launch::async, [&parked] { return trapOf(parked.call(0)); });
    auto const interruptOnExit = InterruptOnExit { { interrupter } };
    REQUIRE(yieldUntil([&memory] { return memory->waiters().waiters() != 0; }, Deadline));
    interrupter->interrupt();
    CHECK(waiting.get() == TrapCode::Interrupted);
}

TEST_CASE("ReferenceAtomics.plainAccessesOnSharedMemory", "[atomics]")
{
    // The non-atomic instructions on a shared memory take its relaxed accesses: a 2-byte store and load, and
    // memory.init, memory.fill and memory.copy, each of which traps out of bounds before it writes.
    auto agent = Agent { R"((module (memory 1 1 shared)
        (data $d "\01\02\03\04")
        (func (result i32) (i32.store16 (i32.const 2) (i32.const 0x1234)) (i32.load16_u (i32.const 2)))
        (func (memory.init $d (i32.const 8) (i32.const 0) (i32.const 4)))
        (func (memory.fill (i32.const 65535) (i32.const 9) (i32.const 2)))
        (func (memory.copy (i32.const 0) (i32.const 65535) (i32.const 2)))))" };
    CHECK(resultOf(agent.call(0)) == 0x1234);
    CHECK(agent.bytes(2, 2) == std::vector { std::byte { 0x34 }, std::byte { 0x12 } });
    CHECK(agent.call(1).has_value());
    CHECK(agent.bytes(8, 4)
          == std::vector { std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 4 } });
    CHECK(trapOf(agent.call(2)) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(agent.bytes(65535, 1) == std::vector { std::byte { 0 } });
    CHECK(trapOf(agent.call(3)) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(agent.bytes(0, 1) == std::vector { std::byte { 0 } });
}

TEST_CASE("ReferenceAtomics.memorySizeIsSeqCstAndRefreshes", "[atomics]")
{
    // memory.size of a shared memory loads its length afresh, sequentially consistently (D4): a grow through
    // another store is seen by the next memory.size, and the bytes it adds by the next access.
    auto creator = Agent {
        R"((module (memory (export "m") 1 4 shared)
                                 (func (result i32) (memory.size))
                                 (func (param i32) (result i32) (i32.store (local.get 0) (i32.const 9)) (i32.load (local.get 0)))))"
    };
    auto importer = Agent { R"((module (import "host" "m" (memory 1 4 shared))
                                  (func (result i32) (memory.grow (i32.const 2)))))",
                            creator.sharedMemory() };
    CHECK(resultOf(creator.call(0)) == 1);
    CHECK(trapOf(creator.call(1, { I32 { 65'536 } })) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(resultOf(importer.call(0)) == 1);
    CHECK(resultOf(creator.call(0)) == 3);
    CHECK(resultOf(creator.call(1, { I32 { (3 * 65'536) - 4 } })) == 9);
}

TEST_CASE("SharedMemory.growPublishedByAtomicIsVisible", "[threading][atomics]")
{
    // One agent grows a shared memory a byte at a time and publishes each new size with an atomic store; the
    // other, reading the size atomically, always finds memory.size at least that large and the last byte
    // reachable. 10^4 rounds, of one-byte pages so that the memory stays small.
    static constexpr auto Rounds = uint32_t { 10'000 };
    static constexpr auto Initial = uint32_t { 16 };
    auto grower = Agent { std::format(R"((module (memory {} {} shared (pagesize 1))
        (func (drop (memory.grow (i32.const 1))) (i32.atomic.store (i32.const 0) (memory.size)))))",
                                      Initial,
                                      Initial + Rounds) };
    auto observer = Agent { std::format(R"((module (import "host" "m" (memory {} {} shared (pagesize 1)))
        (func (result i32) (local $published i32)
          (local.set $published (i32.atomic.load (i32.const 0)))
          (if (i32.lt_u (memory.size) (local.get $published)) (then (return (i32.const -1))))
          (if (local.get $published) (then (drop (i32.load8_u (i32.sub (local.get $published) (i32.const 1))))))
          (local.get $published))))",
                                        Initial,
                                        Initial + Rounds),
                            grower.sharedMemory() };
    auto growing = std::async(std::launch::async, [&grower] {
        auto failures = uint32_t { 0 };
        for ([[maybe_unused]] auto const round: std::views::iota(0U, Rounds))
            failures += grower.call(0).has_value() ? 0U : 1U;
        return failures;
    });
    auto watching = std::async(std::launch::async, [&observer] {
        // Bounded, so that a grower that stopped short fails the case instead of spinning the watcher for
        // ever.
        auto const deadline = std::chrono::steady_clock::now() + Deadline;
        auto inconsistencies = uint32_t { 0 };
        auto seen = uint32_t { 0 };
        while (seen != Initial + Rounds)
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                ++inconsistencies;
                break;
            }
            auto const called = observer.call(0);
            if (!called || std::get<I32>(called->front()).bits == 0xFFFF'FFFF)
            {
                ++inconsistencies;
                break;
            }
            seen = std::get<I32>(called->front()).bits;
        }
        return inconsistencies;
    });
    REQUIRE(growing.wait_for(Deadline) == std::future_status::ready);
    REQUIRE(watching.wait_for(Deadline) == std::future_status::ready);
    CHECK(growing.get() == 0);
    CHECK(watching.get() == 0);
}

namespace
{
/// Runs @p rounds calls of function @p index of each agent, one thread per agent, and counts the calls that
/// trapped.
uint32_t raceAgents(std::span<Agent* const> agents, uint32_t index, uint32_t rounds)
{
    auto runs = std::vector<std::future<uint32_t>> {};
    for (auto* const agent: agents)
        runs.push_back(std::async(std::launch::async, [agent, index, rounds] {
            auto traps = uint32_t { 0 };
            for (auto const round: std::views::iota(0U, rounds))
                traps += agent->call(index, { I32 { round } }).has_value() ? 0U : 1U;
            return traps;
        }));
    auto traps = uint32_t { 0 };
    for (auto& run: runs)
    {
        REQUIRE(run.wait_for(Deadline) == std::future_status::ready);
        traps += run.get();
    }
    return traps;
}

/// A guest that races plain and atomic accesses and bulk operations on one region of its imported memory.
constexpr auto RacyGuest = R"((module (import "host" "m" (memory 1 1 shared))
    (func (param $round i32)
      (i32.store (i32.and (local.get $round) (i32.const 60)) (local.get $round))
      (i64.store offset=3 (i32.and (local.get $round) (i32.const 56)) (i64.extend_i32_u (local.get $round)))
      (drop (i32.load offset=1 (i32.const 8)))
      (drop (i32.atomic.rmw.add (i32.const 64) (i32.const 1)))
      (memory.fill (i32.const 70) (local.get $round) (i32.const 40))
      (memory.copy (i32.const 128) (i32.const 0) (i32.const 64))
      (memory.copy (i32.const 1) (i32.const 64) (i32.const 61)))
    (func (param $round i32)
      (v128.store (i32.and (local.get $round) (i32.const 48)) (i32x4.splat (local.get $round)))
      (v128.store offset=1 (i32.const 16) (v128.load offset=3 (i32.const 0)))
      (v128.store32_lane 2 (i32.const 36) (v128.load32_lane 1 (i32.const 8) (v128.const i64x2 0 0)))
      (v128.store8_lane 15 (i32.const 5) (v128.load64_lane 0 (i32.const 40) (v128.const i64x2 0 0)))
      (drop (v128.load32_splat (i32.const 12)))
      (drop (v128.load16x4_s (i32.const 20))))))";
} // namespace

TEST_CASE("ThreadsTsan.racyGuestIsTsanClean", "[threading][atomics]")
{
    // A guest race on a shared memory, plain stores and loads against bulk copies, fills and atomics, is
    // never a data race in Isoline's own code (D5): under clang-tsan a single report fails the run.
    auto creator = Agent { R"((module (memory (export "m") 1 1 shared)))" };
    auto first = Agent { RacyGuest, creator.sharedMemory() };
    auto second = Agent { RacyGuest, creator.sharedMemory() };
    auto const agents = std::array { &first, &second };
    CHECK(raceAgents(agents, 0, 2'000) == 0);
}

TEST_CASE("ThreadsTsan.v128AndLaneAccessesAreClean", "[threading][atomics]")
{
    // Two agents race v128 loads and stores, aligned and not, and load_lane/store_lane on one region.
    auto creator = Agent { R"((module (memory (export "m") 1 1 shared)))" };
    auto first = Agent { RacyGuest, creator.sharedMemory() };
    auto second = Agent { RacyGuest, creator.sharedMemory() };
    auto const agents = std::array { &first, &second };
    CHECK(raceAgents(agents, 1, 2'000) == 0);
}

TEST_CASE("ThreadsTsan.dataSegmentWhileAnotherAgentRuns", "[threading][atomics]")
{
    // A module instantiated into a shared memory another agent is writing copies its active data segment in
    // relaxed steps (D5), and the agent's writes stay race-free beside it.
    auto creator = Agent { R"((module (memory (export "m") 1 1 shared)))" };
    auto writer = Agent { RacyGuest, creator.sharedMemory() };
    auto stop = std::atomic<bool> { false };
    auto writing = std::async(std::launch::async, [&writer, &stop] {
        auto traps = uint32_t { 0 };
        for (auto const round: std::views::iota(0U))
        {
            if (stop.load(std::memory_order_acquire))
                break;
            traps += writer.call(0, { I32 { round } }).has_value() ? 0U : 1U;
        }
        return traps;
    });
    for ([[maybe_unused]] auto const instance: std::views::iota(0, 50))
    {
        [[maybe_unused]] auto const segment = Agent { R"((module (import "host" "m" (memory 1 1 shared))
                                          (data (i32.const 0) "0123456789abcdef0123456789abcdef0123456789abcdef")))",
                                                      creator.sharedMemory() };
    }
    stop.store(true, std::memory_order_release);
    REQUIRE(writing.wait_for(Deadline) == std::future_status::ready);
    CHECK(writing.get() == 0);
}

// The contract tests below end the process at a failed check, so they are hidden from the unit run:
// tests/CMakeLists.txt runs each in a process of its own and expects the check's text.

TEST_CASE("Contract.AtomicExecution.accessOfATableRow", "[.contract]")
{
    // A row that is a copy, not one of AtomicAccessTable's, has no kernel at its index.
    isoline::runtime::testing::endAtContractViolation();
    auto const copy = AtomicAccessTable.front();
    auto bytes = std::array<std::byte, 8> {};
    auto const memory =
        AtomicMemory { .base = bytes.data(), .length = bytes.size(), .sharing = Sharing::Unshared };
    static_cast<void>(isoline::runtime::executeAtomicAccess(copy, memory, 0, AtomicOperands {}));
    FAIL("SURVIVED: an atomic access of a row outside AtomicAccessTable");
}

TEST_CASE("Contract.AtomicExecution.readSharedBytesOfAnAccessWidth", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto const source = std::array<std::byte, 16> {};
    auto bytes = std::array<std::byte, 3> {};
    isoline::runtime::readSharedBytes(source.data(), bytes);
    FAIL("SURVIVED: a shared read of 3 bytes");
}

TEST_CASE("Contract.AtomicExecution.writeSharedBytesOfAnAccessWidth", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto target = std::array<std::byte, 16> {};
    auto const bytes = std::array<std::byte, 3> {};
    isoline::runtime::writeSharedBytes(target.data(), bytes);
    FAIL("SURVIVED: a shared write of 3 bytes");
}
