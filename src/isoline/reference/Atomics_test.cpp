// SPDX-License-Identifier: Apache-2.0
//
// The reference interpreter's threads instructions (plan D3–D10, Task 9): every atomic access row against the
// scalar kernels, the trap order, wait and notify on an unshared memory, the Atomic poll only when observed,
// and shared memories read and written by agents on threads of their own, which clang-tsan holds free of data
// races.
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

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
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/reference/Atomics.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::FeatureSet;
using isoline::binary::AtomicAccessRow;
using isoline::binary::AtomicAccessTable;
using isoline::binary::AtomicOperation;
using isoline::binary::ExternKind;
using isoline::binary::Sharing;
using isoline::reference::AtomicOperands;
using isoline::reference::ReferenceInterpreter;
using isoline::runtime::AtomicCheck;
using isoline::runtime::AtomicTrapOrderTable;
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
using isoline::runtime::testing::PollCounter;
using isoline::runtime::testing::PollTrigger;

namespace
{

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

/// The memory declaration of one page, shared or not.
std::string memoryOf(Sharing sharing)
{
    return sharing == Sharing::Shared ? "(memory 1 1 shared)" : "(memory 1 1)";
}

/// Both sharings a memory has.
constexpr auto Sharings = std::array { Sharing::Shared, Sharing::Unshared };

/// How a test's INFO names @p sharing.
std::string_view nameOf(Sharing sharing)
{
    return sharing == Sharing::Shared ? "shared" : "unshared";
}

/// The 32 bytes every row's memory starts with at address 0: 0xA0, 0xA1, ...
constexpr auto InitialBytes = std::string_view {
    R"(\a0\a1\a2\a3\a4\a5\a6\a7\a8\a9\aa\ab\ac\ad\ae\af\b0\b1\b2\b3\b4\b5\b6\b7\b8\b9\ba\bb\bc\bd\be\bf)"
};

/// The initial little-endian value of @p width bytes at @p offset.
uint64_t initialValue(uint64_t offset, uint32_t width)
{
    auto value = uint64_t { 0 };
    for (auto const index: std::views::iota(0U, width))
        value |= (0xA0U + offset + index) << (8U * index);
    return value;
}

/// The module of one AtomicAccessTable row: function 0 takes the address and the row's operands and runs it.
std::string moduleOfRow(AtomicAccessRow const& row, std::string_view memory)
{
    auto const& operation = isoline::binary::atomicOperationRow(row.operation);
    auto const type = row.value == isoline::binary::I64 ? "i64" : "i32";
    auto params = std::string { "i32" };
    auto body = std::string { "local.get 0" };
    for (auto const index: std::views::iota(0U, uint32_t { operation.valueOperands }))
    {
        params += std::format(" {}", type);
        body += std::format(" local.get {}", index + 1);
    }
    auto const result = operation.valueResults == 0 ? std::string {} : std::format("(result {})", type);
    return std::format(R"((module {} (data (i32.const 0) "{}") (func (param {}) {} {} {})))",
                       memory,
                       InitialBytes,
                       params,
                       result,
                       body,
                       isoline::binary::opcodeInfo(row.opcode).text);
}

/// The unsigned integer of @p Width bytes.
template <uint8_t Width>
using UnsignedOf = std::conditional_t<
    Width == 1,
    uint8_t,
    std::conditional_t<Width == 2, uint16_t, std::conditional_t<Width == 4, uint32_t, uint64_t>>>;

/// What row @p Index leaves in its bytes, given what they held: the AtomicAccess scalar kernels.
template <std::size_t Index>
uint64_t writtenBy(uint64_t old, AtomicOperands const& operands)
{
    constexpr auto Row = AtomicAccessTable[Index];
    using T = UnsignedOf<Row.widthBytes>;
    if constexpr (Row.operation == AtomicOperation::Load)
        return old;
    else if constexpr (Row.operation == AtomicOperation::Store)
        return static_cast<T>(operands[0]);
    else if constexpr (Row.operation == AtomicOperation::CompareExchange)
        return static_cast<T>(old) == static_cast<T>(operands[0]) ? static_cast<T>(operands[1]) : old;
    else
        return isoline::runtime::applyAtomicOperation<Row.operation, T>(static_cast<T>(old),
                                                                        static_cast<T>(operands[0]));
}

/// writtenBy() of every AtomicAccessTable row, by row index.
constexpr auto WrittenBy = []<std::size_t... Indices>(std::index_sequence<Indices...> /*indices*/) {
    return std::array<uint64_t (*)(uint64_t, AtomicOperands const&), sizeof...(Indices)> {
        &writtenBy<Indices>...
    };
}(std::make_index_sequence<AtomicAccessTable.size()> {});

/// The argument of a value of @p row's value type.
Value valueOf(AtomicAccessRow const& row, uint64_t bits)
{
    if (row.value == isoline::binary::I64)
        return I64 { bits };
    return I32 { static_cast<uint32_t>(bits) };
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

TEST_CASE("AtomicTrapOrder.unalignedAndOutOfBounds", "[atomics]")
{
    // The order Task 0 measured in the spec interpreter and Wasmtime: alignment first, then bounds; a wait
    // checks sharing between them.
    CHECK(std::ranges::equal(AtomicTrapOrderTable[0].order(),
                             std::array { AtomicCheck::Alignment, AtomicCheck::Bounds }));
    CHECK(
        std::ranges::equal(AtomicTrapOrderTable[1].order(),
                           std::array { AtomicCheck::Alignment, AtomicCheck::Sharing, AtomicCheck::Bounds }));
    CHECK(std::ranges::equal(AtomicTrapOrderTable[2].order(),
                             std::array { AtomicCheck::Alignment, AtomicCheck::Bounds }));

    // An access both unaligned and out of bounds traps UnalignedAtomic, on every kind of instruction.
    for (auto const sharing: Sharings)
    {
        INFO(nameOf(sharing));
        auto agent = Agent { std::format(R"((module {}
            (func (param i32) (result i32) (i32.atomic.load (local.get 0)))
            (func (param i32) (result i64) (i64.atomic.rmw.add (local.get 0) (i64.const 1)))
            (func (param i32) (result i32) (i32.atomic.rmw16.cmpxchg_u (local.get 0) (i32.const 0) (i32.const 1)))
            (func (param i32) (i32.atomic.store (local.get 0) (i32.const 1)))
            (func (param i32) (result i32) (memory.atomic.notify (local.get 0) (i32.const 1)))
            (func (param i32) (result i32) (memory.atomic.wait32 (local.get 0) (i32.const 0) (i64.const 0)))
            (func (param i32) (result i32) (memory.atomic.wait64 (local.get 0) (i64.const 0) (i64.const 0)))))",
                                         memoryOf(sharing)) };
        for (auto const function: std::views::iota(0U, 7U))
        {
            INFO("function " << function);
            CHECK(trapOf(agent.call(function, { I32 { 65'535 } })) == TrapCode::UnalignedAtomic);
            // Aligned, out of bounds: bounds, but a wait on an unshared memory checks sharing first.
            auto const aligned = trapOf(agent.call(function, { I32 { 65'536 } }));
            CHECK(aligned
                  == (sharing == Sharing::Unshared && function >= 5 ? TrapCode::ExpectedSharedMemory
                                                                    : TrapCode::OutOfBoundsMemoryAccess));
        }
    }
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
    while (memory->waiters().waiters() == 0)
        std::this_thread::yield();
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
    while (memory->waiters().waiters() == 0)
        std::this_thread::yield();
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
        auto inconsistencies = uint32_t { 0 };
        auto seen = uint32_t { 0 };
        while (seen != Initial + Rounds)
        {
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
