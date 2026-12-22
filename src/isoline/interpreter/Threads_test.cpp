// SPDX-License-Identifier: Apache-2.0
//
// The threads proposal on the interpreter (P21 Task 12): every threads operation and every plain access of a
// shared memory as the reference runs it, observed or not; the length of a shared memory read afresh; the
// observed bodies (D10) picked by the store's observer; and the trap order every engine shares (D9).

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/BodyUnits.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/LoweringTable.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/AtomicExecution.hpp>
#include <isoline/runtime/AtomicTrapOrder.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/AgentGuards.hpp>
#include <isoline/runtime/testing/AtomicModules.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::binary::AddressType;
using isoline::binary::AtomicAccessTable;
using isoline::binary::AtomicOperation;
using isoline::binary::bodyUnits;
using isoline::binary::ExternKind;
using isoline::binary::MemoryAccessKind;
using isoline::binary::MemoryAccessTable;
using isoline::binary::Sharing;
using isoline::binary::ValueKind;
using isoline::binary::VectorShape;
using isoline::interpreter::AtomicReach;
using isoline::interpreter::inlineAtomicRowOf;
using isoline::interpreter::OperationFamily;
using isoline::interpreter::OperationId;
using isoline::interpreter::OperationTable;
using isoline::interpreter::testing::EngineUnderTest;
using isoline::interpreter::testing::Harness;
using isoline::interpreter::testing::interpreterOfEachDispatch;
using isoline::interpreter::testing::operationsOf;
using isoline::interpreter::testing::productionInterpreterOfEachDispatch;
using isoline::interpreter::testing::Reference;
using isoline::interpreter::testing::referenceAndInterpreterOfEachDispatch;
using isoline::runtime::AtomicCheck;
using isoline::runtime::AtomicOperands;
using isoline::runtime::AtomicTrapOrderTable;
using isoline::runtime::DebugCode;
using isoline::runtime::ExternValue;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::IPollObserver;
using isoline::runtime::Limit;
using isoline::runtime::PollSite;
using isoline::runtime::Store;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::addressTypeText;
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

/// How long a test waits for an agent's thread before it fails.
constexpr auto Deadline = std::chrono::seconds { 60 };

/// Both address types a memory has.
constexpr auto AddressTypes = std::array { AddressType::I32, AddressType::I64 };

/// The binary module of @p text, in the text format.
[[nodiscard]] std::vector<std::byte> binaryOf(std::string_view text)
{
    auto bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// The address @p value of a memory of @p addressType addresses.
[[nodiscard]] Value addressOf(AddressType addressType, uint64_t value)
{
    if (addressType == AddressType::I64)
        return I64 { value };
    return I32 { static_cast<uint32_t>(value) };
}

/// The bits of @p value, an i32 or i64.
[[nodiscard]] uint64_t bitsOf(Value const& value)
{
    if (auto const* narrow = std::get_if<I32>(&value))
        return narrow->bits;
    return std::get<I64>(value).bits;
}

/// Every byte of @p harness's memory @p index, shared or not, as it is now.
[[nodiscard]] std::vector<std::byte> bytesOf(Harness& harness, uint32_t index)
{
    auto& memory = harness.store().memory(harness.instance().memories.at(index));
    if (auto const& shared = memory.shared())
    {
        auto bytes = std::vector<std::byte>(shared->sizeBytes());
        shared->read(0, bytes);
        return bytes;
    }
    return { memory.bytes().begin(), memory.bytes().end() };
}

/// Every byte of @p harness's memory 0, shared or not, as it is now.
[[nodiscard]] std::vector<std::byte> bytesOf(Harness& harness)
{
    return bytesOf(harness, 0);
}

/// The little-endian value of the @p width bytes of @p bytes at @p offset, assembled byte by byte so that it
/// means the same on a big-endian host.
[[nodiscard]] uint64_t littleEndianAt(std::span<std::byte const> bytes, uint64_t offset, uint32_t width)
{
    auto value = uint64_t { 0 };
    for (auto const index: std::views::iota(0U, width))
        value |= uint64_t { std::to_integer<uint8_t>(bytes[offset + index]) } << (8U * index);
    return value;
}

/// Invokes @p harness's function @p function with @p args on a thread of its own and waits for it at most
/// Deadline: a call that has not returned by then, a wait parked for ever, is interrupted, which ends it at
/// its next poll, and fails the case instead of hanging the suite.
/// @return Its results, or how it ended abruptly.
[[nodiscard]] std::expected<std::vector<Value>, isoline::runtime::Abrupt> outcomeWithin(
    Harness& harness, uint32_t function, std::vector<Value> const& args = {})
{
    auto calling = std::async(std::launch::async, [&] { return harness.outcome(function, args); });
    if (calling.wait_for(Deadline) != std::future_status::ready)
    {
        harness.store().interrupter()->interrupt();
        FAIL("function " << function << " did not return within the deadline");
    }
    return calling.get();
}

/// Records the sites of a store's polls, in order. Written on the executing thread only.
class PollSequence final: public IPollObserver
{
  public:
    void onPoll(PollSite site) noexcept override { _sites.push_back(site); }

    /// The sites polled so far, first to last.
    [[nodiscard]] std::vector<PollSite> const& sites() const noexcept { return _sites; }

  private:
    std::vector<PollSite> _sites;
};

/// Whether a store has a poll observer, which makes the interpreter run the observed bodies (D10).
enum class Observation : uint8_t
{
    Unobserved, ///< No observer: the production bodies.
    Observed,   ///< An observer: the observed bodies, an AtomicPoll before each threads instruction.
};

/// Both observations.
constexpr auto Observations = std::array { Observation::Unobserved, Observation::Observed };

/// Runs modules of the text format on the reference and on the interpreter, observed and not: the same
/// outcomes, steps, memory bytes and polls. Counts the operations their lowerings ran, observed bodies
/// included.
class ThreadsAgreement
{
  public:
    explicit ThreadsAgreement(EngineUnderTest engine): _engine { engine } {}

    /// Runs @p text's function @p function on both engines with each of @p argumentSets in turn, in one store
    /// per engine and observation, so that what one call leaves in memory the next finds.
    void check(std::string const& text,
               uint32_t function,
               std::vector<std::vector<Value>> const& argumentSets)
    {
        auto const module = binaryOf(text);
        for (auto const observation: Observations)
        {
            INFO((observation == Observation::Observed ? "observed" : "unobserved"));
            auto referencePolls = PollSequence {};
            auto polls = PollSequence {};
            auto const observed = observation == Observation::Observed;
            auto reference = Harness { module, Reference, {}, {}, observed ? &referencePolls : nullptr };
            auto harness = Harness { module, _engine, {}, {}, observed ? &polls : nullptr };
            _executed.merge(operationsOf(*harness.code()));
            if (observed)
                for (auto const& body: harness.code()->observedBodies())
                    _executed.merge(operationsOf(body));
            for (auto const& args: argumentSets)
            {
                CHECK(outcomeWithin(harness, function, args) == outcomeWithin(reference, function, args));
                CHECK(harness.store().used(Limit::Steps) == reference.store().used(Limit::Steps));
                CHECK(bytesOf(harness) == bytesOf(reference));
            }
            // Debug code has no observed body, so no Atomic poll; it polls everywhere else.
            auto expectedPolls = referencePolls.sites();
            if (_engine.debugCode == DebugCode::Emitted)
                std::erase(expectedPolls, PollSite::Atomic);
            CHECK(polls.sites() == expectedPolls);
        }
    }

    /// The operations every module checked so far was lowered to.
    [[nodiscard]] std::set<OperationId> const& executed() const noexcept { return _executed; }

  private:
    EngineUnderTest _engine;
    std::set<OperationId> _executed;
};

/// The text format's name of a value of @p kind.
[[nodiscard]] std::string_view typeText(ValueKind kind)
{
    switch (kind)
    {
        case ValueKind::I32: return "i32";
        case ValueKind::I64: return "i64";
        case ValueKind::F32: return "f32";
        case ValueKind::F64: return "f64";
        case ValueKind::V128:
        case ValueKind::Ref: break;
    }
    return "v128";
}

/// The constant a store of @p kind writes: every byte distinct, a float a NaN with a payload.
[[nodiscard]] std::string_view storedConstant(ValueKind kind)
{
    switch (kind)
    {
        case ValueKind::I32: return "(i32.const 0x89abcdef)";
        case ValueKind::I64: return "(i64.const 0x0123456789abcdef)";
        case ValueKind::F32: return "(f32.const nan:0x200001)";
        case ValueKind::F64: return "(f64.const -nan:0x4000000000001)";
        case ValueKind::V128:
        case ValueKind::Ref: break;
    }
    return "(v128.const i64x2 0x0123456789abcdef 0x1122334455667788)";
}

/// What an access takes besides its address: a store the value it writes (storedConstant()), a lane load the
/// v128 of ones whose lane it replaces; nothing for any other load.
[[nodiscard]] std::string_view operandOf(isoline::binary::MemoryAccess const& row)
{
    if (row.access == MemoryAccessKind::Store)
        return storedConstant(row.value);
    if (row.shape == VectorShape::Lane)
        return "(v128.const i64x2 -1 -1)";
    return {};
}

/// The module of one MemoryAccessTable row, a plain load or store: function 0 takes the address; a load
/// returns what it read, a lane access of lane 1 of a v128 of ones, and a store writes storedConstant().
[[nodiscard]] std::string moduleOfAccess(isoline::binary::MemoryAccess const& row,
                                         Sharing sharing,
                                         AddressType addressType)
{
    auto const& name = isoline::binary::opcodeInfo(row.opcode).text;
    auto const lane = row.shape == VectorShape::Lane ? std::string_view { " 1" } : std::string_view {};
    auto const load = row.access == MemoryAccessKind::Load;
    return std::format(R"((module {} (data ({}.const 0) "{}")
                             (func (param {}) {} ({}{} (local.get 0) {}))))",
                       memoryOf(sharing, addressType),
                       addressTypeText(addressType),
                       InitialBytes,
                       addressTypeText(addressType),
                       load ? std::format("(result {})", typeText(row.value)) : std::string {},
                       name,
                       lane,
                       operandOf(row));
}

/// The arguments of one address each, of @p addressType: in bounds, unaligned, at the edge, past it, and
/// past every bound.
[[nodiscard]] std::vector<std::vector<Value>> addressesOf(AddressType addressType)
{
    auto sets = std::vector<std::vector<Value>> {};
    for (auto const at: { uint64_t { 0 },
                          uint64_t { 8 },
                          uint64_t { 9 },
                          uint64_t { 65'528 },
                          uint64_t { 65'533 },
                          uint64_t { 65'536 },
                          std::numeric_limits<uint64_t>::max() })
        sets.push_back({ addressOf(addressType, at) });
    return sets;
}

/// The argument sets of an AtomicAccessTable row: each address of addressesOf() with the row's operands, a
/// compare-exchange first with what lies at address 8, so that it writes, then with that and every bit past
/// its width set, which a narrow one must ignore and so write again, then with what does not lie there.
[[nodiscard]] std::vector<std::vector<Value>> atomicArgumentsOf(isoline::binary::AtomicAccessRow const& row,
                                                                AddressType addressType)
{
    auto const valueOperands = isoline::binary::atomicOperationRow(row.operation).valueOperands;
    auto operandSets = std::vector<AtomicOperands> {};
    if (row.operation == AtomicOperation::CompareExchange)
    {
        auto const old = initialValue(8, row.widthBytes);
        auto const pastWidth =
            row.widthBytes == 8 ? uint64_t { 0 } : ~((uint64_t { 1 } << (8U * row.widthBytes)) - 1);
        operandSets.push_back({ old, 0xFEDC'BA98'7654'3210 });
        operandSets.push_back({ old | pastWidth, 0x0F0F'0F0F'0F0F'0F0F });
    }
    operandSets.push_back({ 0x0123'4567'89AB'CDEF, 0x0F0F'0F0F'0F0F'0F0F });
    auto sets = std::vector<std::vector<Value>> {};
    for (auto const& operands: operandSets)
        for (auto const& address: addressesOf(addressType))
        {
            auto args = address;
            for (auto const operand: std::span { operands }.first(valueOperands))
                args.push_back(valueOf(row, operand));
            sets.push_back(std::move(args));
        }
    return sets;
}

/// The argument sets of a wait or notify: each address of addressesOf() with each of @p operands.
[[nodiscard]] std::vector<std::vector<Value>> addressesWith(AddressType addressType,
                                                            std::vector<Value> const& operands)
{
    auto sets = std::vector<std::vector<Value>> {};
    for (auto const& operand: operands)
        for (auto const& address: addressesOf(addressType))
            sets.push_back({ address.front(), operand });
    return sets;
}

} // namespace

TEST_CASE("InterpreterThreads.everyRowMatchesReference", "[atomics]")
{
    // Every AtomicAccessTable row, the waits, notify and the fence, and every plain access of a shared memory
    // (LoadShared, StoreShared), over memories of either address type, shared and not, in bounds, unaligned
    // and past the end: the same results, traps, steps, bytes and polls as the reference, observed and not.
    // Together their modules lower to every operation of the Atomics and InlineAtomics families and both
    // shared accesses: the checks at the end find each in the code lowered for them, the observed bodies
    // included.
    auto const engine = interpreterOfEachDispatch();
    auto agreement = ThreadsAgreement { engine };
    for (auto const addressType: AddressTypes)
        for (auto const sharing: Sharings)
        {
            INFO(addressTypeText(addressType) << " addresses, " << nameOf(sharing));
            for (auto const& row: AtomicAccessTable)
            {
                INFO(isoline::binary::opcodeInfo(row.opcode).text);
                agreement.check(moduleOfRow(row, memoryOf(sharing, addressType), addressType),
                                0,
                                atomicArgumentsOf(row, addressType));
            }
            auto const address = addressTypeText(addressType);
            auto const waits = std::format(R"((module {} (data ({}.const 0) "{}")
                (func (param {} i32) (result i32) (memory.atomic.wait32 (local.get 0) (local.get 1) (i64.const 0)))
                (func (param {} i64) (result i32) (memory.atomic.wait64 (local.get 0) (local.get 1) (i64.const 0)))
                (func (param {} i32) (result i32) (memory.atomic.notify (local.get 0) (local.get 1)))
                (func (atomic.fence))
                (func (param {} i32) (result i32)
                  (memory.atomic.wait32 (local.get 0) (local.get 1) (i64.const 0x7FFF_FFFF_FFFF_FFFF)))
                (func (param {} i64) (result i32)
                  (memory.atomic.wait64 (local.get 0) (local.get 1) (i64.const 0x7FFF_FFFF_FFFF_FFFF)))))",
                                           memoryOf(sharing, addressType),
                                           address,
                                           InitialBytes,
                                           address,
                                           address,
                                           address,
                                           address,
                                           address);
            // Expecting what lies at address 8 times out at once; expecting 0 finds it not equal.
            agreement.check(
                waits,
                0,
                addressesWith(addressType, { I32 { 0 }, I32 { static_cast<uint32_t>(initialValue(8, 4)) } }));
            agreement.check(waits, 1, addressesWith(addressType, { I64 { 0 }, I64 { initialValue(8, 8) } }));
            agreement.check(
                waits, 2, addressesWith(addressType, { I32 { 0 }, I32 { 1 }, I32 { 0xFFFF'FFFF } }));
            agreement.check(waits, 3, { {} });
            // The longest timeout, expecting what lies nowhere (the bytes are InitialBytes, then zero): not
            // equal at once, never a wait.
            agreement.check(waits, 4, addressesWith(addressType, { I32 { 0xFFFF'FFFF } }));
            agreement.check(waits, 5, addressesWith(addressType, { I64 { ~uint64_t { 0 } } }));
            for (auto const& row: MemoryAccessTable)
            {
                INFO(isoline::binary::opcodeInfo(row.opcode).text);
                agreement.check(moduleOfAccess(row, sharing, addressType), 0, addressesOf(addressType));
            }
        }

    for (auto const& row: OperationTable)
    {
        if (row.family != OperationFamily::Atomics && row.family != OperationFamily::InlineAtomics
            && row.id != OperationId::LoadShared && row.id != OperationId::StoreShared)
            continue;
        // Only an observed body holds the poll.
        if (row.id == OperationId::AtomicPoll && engine.debugCode == DebugCode::Emitted)
            continue;
        INFO(row.name);
        CHECK(agreement.executed().contains(row.id));
    }
}

TEST_CASE("InterpreterThreads.boundFreshAfterAtomic", "[threading][atomics]")
{
    // D4: a shared memory's length is read afresh at every access, never kept for an invocation. One agent
    // accesses the memory, then spins until another publishes, by an atomic store, that it grew the memory;
    // the first agent's next plain access, to the page the grow added, must find it.
    auto const engine = interpreterOfEachDispatch();
    auto accessor = Harness { binaryOf(R"((module (memory (export "m") 1 4 shared)
        (func (result i32)
          (i32.store (i32.const 16) (i32.const 1))
          (i32.atomic.store (i32.const 4) (i32.const 1))
          (loop $spin (br_if $spin (i32.eqz (i32.atomic.load (i32.const 0)))))
          (i32.store (i32.const 70000) (i32.const 9))
          (i32.add (i32.load (i32.const 70000)) (i32.atomic.load (i32.const 70004))))))"),
                              engine };
    auto const& memory = accessor.store().memory(accessor.instance().memories.at(0)).shared();
    REQUIRE(memory != nullptr);
    auto grower =
        Harness { binaryOf(R"((module (import "host" "m" (memory 1 4 shared))
        (func (result i32)
          (loop $started (br_if $started (i32.eqz (i32.atomic.load (i32.const 4)))))
          (memory.grow (i32.const 1))
          (i32.atomic.store (i32.const 0) (i32.const 1)))))"),
                  engine,
                  [&memory](Store& store) {
                      auto const address = store.importSharedMemory(memory);
                      REQUIRE(address.has_value());
                      return std::vector { ExternValue { .kind = ExternKind::Memory, .address = *address } };
                  } };
    auto accessing = std::async(std::launch::async, [&accessor] { return accessor.outcome(0); });
    auto growing = std::async(std::launch::async, [&grower] { return grower.outcome(0); });
    // Both agents spin until the other acts: a failure here interrupts them before the futures join them.
    auto const interruptOnExit =
        InterruptOnExit { { accessor.store().interrupter(), grower.store().interrupter() } };
    REQUIRE(growing.wait_for(Deadline) == std::future_status::ready);
    REQUIRE(accessing.wait_for(Deadline) == std::future_status::ready);
    auto const grown = growing.get();
    REQUIRE(grown.has_value());
    CHECK(bitsOf(grown->front()) == 1);
    auto const accessed = accessing.get();
    REQUIRE(accessed.has_value());
    CHECK(bitsOf(accessed->front()) == 9);
}

TEST_CASE("InterpreterThreads.statsCountEachFunctionOnce", "[atomics]")
{
    // A function with a threads instruction is lowered twice, the second time as its observed body (D10), but
    // bodyUnits counts the decoded units of every function once; observedBodyUnits counts the units lowered
    // again, which bound the work both bodies took.
    auto harness = Harness { binaryOf(R"((module (memory 1 1 shared)
        (func (result i32) (i32.atomic.load (i32.const 0)))
        (func (result i32) (i32.const 7))))"),
                             productionInterpreterOfEachDispatch() };
    auto const& functions = harness.validated().module().code;
    REQUIRE(functions.size() == 2);
    auto const& stats = harness.code()->stats();
    CHECK(stats.bodyUnits == bodyUnits(functions[0]) + bodyUnits(functions[1]));
    CHECK(stats.observedBodyUnits == bodyUnits(functions[0]));
}

TEST_CASE("InterpreterThreads.rmwOnBigEndian", "[atomics]")
{
    // Every read-modify-write and compare-exchange row, against the AtomicAccess kernels rather than another
    // engine, its bytes read back one at a time as little-endian: what it returns is the value it found, what
    // it leaves is what the kernel makes of it, and nothing past its width changes. On a big-endian host (the
    // s390x lane) a narrow access at the wrong end of a slot, or a value stored in host order, fails here.
    constexpr auto Address = uint64_t { 8 };
    auto const engine = interpreterOfEachDispatch();
    for (auto const [index, row]: core::views::enumerate(AtomicAccessTable))
    {
        if (row.operation == AtomicOperation::Load || row.operation == AtomicOperation::Store)
            continue;
        for (auto const sharing: Sharings)
        {
            INFO(isoline::binary::opcodeInfo(row.opcode).text << " (" << nameOf(sharing) << ")");
            auto harness = Harness { binaryOf(moduleOfRow(row, memoryOf(sharing))), engine };
            auto const old = initialValue(Address, row.widthBytes);
            auto const operands = row.operation == AtomicOperation::CompareExchange
                                      ? AtomicOperands { old, 0xFEDC'BA98'7654'3210 }
                                      : AtomicOperands { 0x0123'4567'89AB'CDEF, 0 };
            auto args = std::vector<Value> { I32 { static_cast<uint32_t>(Address) } };
            for (auto const operand: std::span { operands }.first(
                     isoline::binary::atomicOperationRow(row.operation).valueOperands))
                args.push_back(valueOf(row, operand));
            CHECK(bitsOf(harness.result(0, args)) == old);
            auto const bytes = bytesOf(harness);
            CHECK(littleEndianAt(bytes, Address, row.widthBytes)
                  == WrittenBy.at(static_cast<std::size_t>(index))(old, operands));
            CHECK(littleEndianAt(bytes, Address + row.widthBytes, 1) == 0xA0 + Address + row.widthBytes);
            CHECK(littleEndianAt(bytes, Address - 1, 1) == 0xA0 + Address - 1);
        }
    }
}

TEST_CASE("InterpreterThreads.atomicPollParity", "[atomics]")
{
    // Observed, the interpreter polls where the reference does, in the same order: an Atomic poll before
    // every threads instruction but a wait, whose only poll is AtomicWait, among the entries and back edges.
    // An interrupt at any Atomic poll ends both at the same instruction, with the same bytes written.
    constexpr auto Text = R"((module (memory 1 1 shared)
        (func $atomics (result i32)
          (i32.atomic.store (i32.const 0) (i32.const 7))
          (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
          (atomic.fence)
          (drop (memory.atomic.notify (i32.const 0) (i32.const 1)))
          (drop (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const 0)))
          (i32.atomic.load (i32.const 0)))
        (func (param i32) (result i32) (local $sum i32)
          (loop $again
            (local.set $sum (i32.add (local.get $sum) (call $atomics)))
            (br_if $again (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
          (i32.add (local.get $sum) (i32.wrap_i64 (i64.atomic.rmw8.xchg_u (i32.const 16) (i64.const 3)))))
        (func (result i32) (i32.atomic.load (i32.const 65536)))))";
    auto const module = binaryOf(Text);
    auto const engine = productionInterpreterOfEachDispatch();
    auto referencePolls = PollSequence {};
    auto polls = PollSequence {};
    auto reference = Harness { module, Reference, {}, {}, &referencePolls };
    auto harness = Harness { module, engine, {}, {}, &polls };
    CHECK(harness.outcome(1, { I32 { 3 } }) == reference.outcome(1, { I32 { 3 } }));
    // The poll comes before the checks: an access out of bounds has polled.
    CHECK(harness.trap(2) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(reference.trap(2) == TrapCode::OutOfBoundsMemoryAccess);
    CHECK(polls.sites() == referencePolls.sites());
    CHECK(std::ranges::count(polls.sites(), PollSite::Atomic) == (3 * 5) + 2);
    CHECK(std::ranges::count(polls.sites(), PollSite::AtomicWait) == 3);

    for (auto const ordinal: std::views::iota(uint64_t { 1 }, uint64_t { 17 }))
    {
        INFO("interrupted at Atomic poll " << ordinal);
        auto referenceTrigger = PollCounter { PollTrigger { .site = PollSite::Atomic, .ordinal = ordinal } };
        auto trigger = PollCounter { PollTrigger { .site = PollSite::Atomic, .ordinal = ordinal } };
        auto interruptedReference = Harness { module, Reference, {}, {}, &referenceTrigger };
        auto interrupted = Harness { module, engine, {}, {}, &trigger };
        referenceTrigger.interruptAtTrigger(interruptedReference.store().interrupter());
        trigger.interruptAtTrigger(interrupted.store().interrupter());
        CHECK(interrupted.trap(1, { I32 { 3 } }) == TrapCode::Interrupted);
        CHECK(interruptedReference.trap(1, { I32 { 3 } }) == TrapCode::Interrupted);
        CHECK(bytesOf(interrupted) == bytesOf(interruptedReference));
        CHECK(interrupted.store().used(Limit::Steps) == interruptedReference.store().used(Limit::Steps));
    }
}

TEST_CASE("InterpreterThreads.observerPicksObservedBody", "[atomics]")
{
    // D10: a store with a poll observer runs the observed bodies, whichever way a function is reached: as the
    // entry, by a call from a function without atomics (whose one body both sets share), by call_indirect,
    // and by a call from an observed body; a store without one runs the production bodies, alike but for the
    // polls. Function 1 polls twice itself and once more in function 4, which it calls.
    constexpr auto Text = R"((module (memory 1 1 shared)
        (type $result (func (result i32)))
        (table funcref (elem $atomics))
        (func (result i32) (call $atomics))
        (func $atomics (result i32)
          (drop (i32.atomic.rmw.add (i32.const 0) (i32.const 1)))
          (call $fence)
          (i32.atomic.load (i32.const 0)))
        (func (result i32) (call_indirect (type $result) (i32.const 0)))
        (func (result i32) (call 0))
        (func $fence (atomic.fence))))";
    auto const module = binaryOf(Text);
    auto const engine = productionInterpreterOfEachDispatch();
    for (auto const function: { 0U, 1U, 2U, 3U })
    {
        INFO("function " << function);
        auto counter = PollCounter {};
        auto observed = Harness { module, engine, {}, {}, &counter };
        auto unobserved = Harness { module, engine };
        CHECK(bitsOf(observed.result(function)) == 1);
        CHECK(counter.count(PollSite::Atomic) == 3);
        CHECK(bitsOf(unobserved.result(function)) == 1);
        CHECK(unobserved.store().used(Limit::Steps) == observed.store().used(Limit::Steps));
    }
}

TEST_CASE("InterpreterThreads.bulkOperationsOnSharedMemory", "[atomics]")
{
    // memory.init, memory.fill and memory.copy of a shared memory take its relaxed copies (D5), as the
    // reference's do: in bounds they write what they name, out of bounds they trap before they write. A copy
    // from an unshared memory into the shared one takes them too.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { binaryOf(R"((module (memory 1 1 shared) (memory $unshared 1)
        (data $d "\01\02\03\04")
        (data (memory $unshared) (i32.const 32) "\05\06")
        (func (memory.init $d (i32.const 8) (i32.const 0) (i32.const 4)))
        (func (memory.fill (i32.const 16) (i32.const 9) (i32.const 3)))
        (func (memory.copy (i32.const 7) (i32.const 8) (i32.const 4)))
        (func (memory.copy 0 $unshared (i32.const 24) (i32.const 32) (i32.const 2)))
        (func (memory.init $d (i32.const 65534) (i32.const 0) (i32.const 4)))
        (func (memory.fill (i32.const 65535) (i32.const 9) (i32.const 2)))
        (func (memory.copy (i32.const 0) (i32.const 65535) (i32.const 2)))))"),
                             engine };
    for (auto const function: std::views::iota(0U, 4U))
        CHECK(harness.outcome(function).has_value());
    auto const bytes = bytesOf(harness);
    auto const at = [&bytes](std::size_t offset, std::size_t count) {
        return std::vector(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                           bytes.begin() + static_cast<std::ptrdiff_t>(offset + count));
    };
    CHECK(at(7, 5)
          == std::vector {
              std::byte { 1 }, std::byte { 2 }, std::byte { 3 }, std::byte { 4 }, std::byte { 4 } });
    CHECK(at(16, 4) == std::vector { std::byte { 9 }, std::byte { 9 }, std::byte { 9 }, std::byte { 0 } });
    CHECK(at(24, 2) == std::vector { std::byte { 5 }, std::byte { 6 } });
    for (auto const function: std::views::iota(4U, 7U))
    {
        INFO("function " << function);
        CHECK(harness.trap(function) == TrapCode::OutOfBoundsMemoryAccess);
    }
    CHECK(bytesOf(harness) == bytes);
}

TEST_CASE("InterpreterThreads.waitEndsOnAnInterrupt", "[threading][atomics]")
{
    // As on the reference: an interrupt ends a wait at its AtomicWait poll, before it parks, and while it is
    // parked; either way the call traps as interrupted.
    auto const module = binaryOf(R"((module (memory 1 1 shared)
        (func (result i32) (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))))");
    auto const engine = interpreterOfEachDispatch();
    auto trigger = PollCounter { PollTrigger { .site = PollSite::AtomicWait, .ordinal = 1 } };
    auto polled = Harness { module, engine, {}, {}, &trigger };
    trigger.interruptAtTrigger(polled.store().interrupter());
    CHECK(polled.trap(0) == TrapCode::Interrupted);

    auto parked = Harness { module, engine };
    auto const& memory = parked.store().memory(parked.instance().memories.at(0)).shared();
    REQUIRE(memory != nullptr);
    auto const interrupter = parked.store().interrupter();
    auto waiting = std::async(std::launch::async, [&parked] { return parked.trap(0); });
    auto const interruptOnExit = InterruptOnExit { { interrupter } };
    REQUIRE(yieldUntil([&memory] { return memory->waiters().waiters() != 0; }, Deadline));
    interrupter->interrupt();
    REQUIRE(waiting.wait_for(Deadline) == std::future_status::ready);
    CHECK(waiting.get() == TrapCode::Interrupted);
}

TEST_CASE("InterpreterThreads.waitsTakeTheirTimeout", "[threading][atomics]")
{
    // A wait expecting what is there parks for as long as its timeout says: a millisecond times out;
    // INT64_MAX nanoseconds, and 2^40 (whose low half is zero), outlast the test, so only an interrupt ends
    // them. A timeout decoded wrongly parks the first for ever, which the deadline interrupts, or times out
    // another.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto const module = binaryOf(R"((module (memory 1 1 shared)
        (func (param i64) (result i32) (memory.atomic.wait32 (i32.const 0) (i32.const 0) (local.get 0)))
        (func (param i64) (result i32) (memory.atomic.wait64 (i32.const 0) (i64.const 0) (local.get 0)))))");
    for (auto const function: { 0U, 1U })
    {
        INFO("function " << function);
        auto timing = Harness { module, engine };
        auto const timedOut = outcomeWithin(timing, function, { I64 { 1'000'000 } });
        REQUIRE(timedOut.has_value());
        CHECK(bitsOf(timedOut->front()) == 2);

        for (auto const timeout:
             { static_cast<uint64_t>(std::numeric_limits<int64_t>::max()), uint64_t { 1 } << 40 })
        {
            INFO("timeout " << timeout);
            // A store of its own: the interrupt that ends the wait stays.
            auto harness = Harness { module, engine };
            auto const& memory = harness.store().memory(harness.instance().memories.at(0)).shared();
            REQUIRE(memory != nullptr);
            auto const interrupter = harness.store().interrupter();
            auto waiting = std::async(std::launch::async, [&harness, function, timeout] {
                return harness.outcome(function, { I64 { timeout } });
            });
            auto const interruptOnExit = InterruptOnExit { { interrupter } };
            REQUIRE(yieldUntil(
                [&] {
                    return memory->waiters().waiters() != 0
                           || waiting.wait_for(std::chrono::seconds { 0 }) == std::future_status::ready;
                },
                Deadline));
            interrupter->interrupt();
            REQUIRE(waiting.wait_for(Deadline) == std::future_status::ready);
            auto const waited = waiting.get();
            REQUIRE_FALSE(waited.has_value());
            REQUIRE(std::holds_alternative<isoline::runtime::Trap>(waited.error()));
            CHECK(std::get<isoline::runtime::Trap>(waited.error()).code == TrapCode::Interrupted);
        }
    }
}

TEST_CASE("InterpreterThreads.notifyOfEveryWaiterWakesThemAll", "[threading][atomics]")
{
    // Two agents park on one address; a notify of 0xFFFFFFFF, every waiter, wakes and counts both. A count
    // decoded wrongly wakes fewer.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto notifier = Harness { binaryOf(R"((module (memory (export "m") 1 1 shared)
        (func (param i32) (result i32) (memory.atomic.notify (i32.const 0) (local.get 0)))))"),
                              engine };
    auto const& memory = notifier.store().memory(notifier.instance().memories.at(0)).shared();
    REQUIRE(memory != nullptr);
    auto const waiterOf = [&] {
        return std::make_unique<Harness>(
            binaryOf(R"((module (import "host" "m" (memory 1 1 shared))
                (func (result i32) (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1)))))"),
            engine,
            [&memory](Store& store) {
                auto const address = store.importSharedMemory(memory);
                REQUIRE(address.has_value());
                return std::vector { ExternValue { .kind = ExternKind::Memory, .address = *address } };
            });
    };
    auto const first = waiterOf();
    auto const second = waiterOf();
    auto firstWaiting = std::async(std::launch::async, [&first] { return first->outcome(0); });
    auto secondWaiting = std::async(std::launch::async, [&second] { return second->outcome(0); });
    auto const interruptOnExit =
        InterruptOnExit { { first->store().interrupter(), second->store().interrupter() } };
    REQUIRE(yieldUntil([&memory] { return memory->waiters().waiters() == 2; }, Deadline));
    REQUIRE(bitsOf(notifier.result(0, { I32 { 0xFFFF'FFFF } })) == 2);
    for (auto* const waiting: { &firstWaiting, &secondWaiting })
    {
        REQUIRE(waiting->wait_for(Deadline) == std::future_status::ready);
        auto const woken = waiting->get();
        REQUIRE(woken.has_value());
        CHECK(bitsOf(woken->front()) == 0);
    }
}

TEST_CASE("AtomicTrapOrder.unalignedAndOutOfBounds", "[atomics]")
{
    // The order Task 0 measured in the spec interpreter and Wasmtime: alignment first, then bounds; a wait
    // checks sharing between them. Every engine reads AtomicTrapOrderTable, so each traps alike.
    CHECK(std::ranges::equal(AtomicTrapOrderTable[0].order(),
                             std::array { AtomicCheck::Alignment, AtomicCheck::Bounds }));
    CHECK(
        std::ranges::equal(AtomicTrapOrderTable[1].order(),
                           std::array { AtomicCheck::Alignment, AtomicCheck::Sharing, AtomicCheck::Bounds }));
    CHECK(std::ranges::equal(AtomicTrapOrderTable[2].order(),
                             std::array { AtomicCheck::Alignment, AtomicCheck::Bounds }));

    // An access both unaligned and out of bounds traps UnalignedAtomic, on every kind of instruction.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    for (auto const sharing: Sharings)
    {
        INFO(nameOf(sharing));
        auto harness = Harness { binaryOf(std::format(R"((module {}
            (func (param i32) (result i32) (i32.atomic.load (local.get 0)))
            (func (param i32) (result i64) (i64.atomic.rmw.add (local.get 0) (i64.const 1)))
            (func (param i32) (result i32) (i32.atomic.rmw16.cmpxchg_u (local.get 0) (i32.const 0) (i32.const 1)))
            (func (param i32) (i32.atomic.store (local.get 0) (i32.const 1)))
            (func (param i32) (result i32) (memory.atomic.notify (local.get 0) (i32.const 1)))
            (func (param i32) (result i32) (memory.atomic.wait32 (local.get 0) (i32.const 0) (i64.const 0)))
            (func (param i32) (result i32) (memory.atomic.wait64 (local.get 0) (i64.const 0) (i64.const 0)))))",
                                                      memoryOf(sharing))),
                                 engine };
        for (auto const function: std::views::iota(0U, 7U))
        {
            INFO("function " << function);
            CHECK(harness.trap(function, { I32 { 65'535 } }) == TrapCode::UnalignedAtomic);
            // Aligned, out of bounds: bounds, but a wait on an unshared memory checks sharing first.
            CHECK(harness.trap(function, { I32 { 65'536 } })
                  == (sharing == Sharing::Unshared && function >= 5 ? TrapCode::ExpectedSharedMemory
                                                                    : TrapCode::OutOfBoundsMemoryAccess));
        }
    }
}

TEST_CASE("InterpreterThreads.inlineAtomicLowering", "[atomics]")
{
    // Every atomic access of i32 addresses lowers to its InlineAtomicTable operation on an unshared memory 0
    // and on a shared memory, memory 1 included; one of i64 addresses, or of an unshared memory other than
    // memory 0, to AtomicAccess.
    auto const engine = interpreterOfEachDispatch();
    struct Case
    {
        std::string memories;           ///< The module's memories.
        uint32_t memory;                ///< The one the access names.
        AddressType addressType;        ///< Its addresses.
        std::optional<Sharing> inlined; ///< Its inline operation's sharing; nullopt for AtomicAccess.
    };
    auto const cases = std::array {
        Case { memoryOf(Sharing::Unshared), 0, AddressType::I32, Sharing::Unshared },
        Case { memoryOf(Sharing::Shared), 0, AddressType::I32, Sharing::Shared },
        Case { memoryOf(Sharing::Unshared, AddressType::I64), 0, AddressType::I64, std::nullopt },
        Case { memoryOf(Sharing::Shared, AddressType::I64), 0, AddressType::I64, std::nullopt },
        Case { memoryOf(Sharing::Unshared) + memoryOf(Sharing::Unshared), 1, AddressType::I32, std::nullopt },
        Case {
            memoryOf(Sharing::Unshared) + memoryOf(Sharing::Shared), 1, AddressType::I32, Sharing::Shared },
    };
    for (auto const& row: AtomicAccessTable)
    {
        auto const& name = isoline::binary::opcodeInfo(row.opcode).text;
        INFO(name);
        auto const& inlined = inlineAtomicRowOf(row.operation, row.widthBytes);
        REQUIRE(inlined.operation == row.operation);
        REQUIRE(inlined.widthBytes == row.widthBytes);
        auto const& operation = isoline::binary::atomicOperationRow(row.operation);
        auto const type = row.value == isoline::binary::I64 ? "i64" : "i32";
        auto operands = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0U, uint32_t { operation.valueOperands }))
            operands += std::format(" ({}.const 0)", type);
        for (auto const& [memories, memory, addressType, sharing]: cases)
        {
            INFO(memories << ", memory " << memory);
            auto harness = Harness { binaryOf(std::format("(module {} (func ({} {} ({}.const 0){}){}))",
                                                          memories,
                                                          name,
                                                          memory,
                                                          addressTypeText(addressType),
                                                          operands,
                                                          operation.valueResults != 0 ? " drop" : "")),
                                     engine };
            auto const operations = operationsOf(*harness.code());
            auto expected = OperationId::AtomicAccess;
            if (sharing)
                expected = inlined.operationFor(*sharing == Sharing::Shared ? AtomicReach::Shared
                                                                            : AtomicReach::UnsharedMemory0);
            CHECK(operations.contains(expected));
            CHECK(operations.contains(OperationId::AtomicAccess) == !sharing);
        }
    }
}

TEST_CASE("InterpreterThreads.inlineAtomicOnSharedMemoryOne", "[atomics]")
{
    // Every inline atomic access of a shared memory other than memory 0 reaches the memory its immediate
    // names: its bytes land in memory 1, memory 0 is untouched, and its bounds are memory 1's length, one
    // page where memory 0 has two, as the reference runs it.
    constexpr auto Address = uint64_t { 8 };
    constexpr auto Length = uint64_t { 65'536 };
    auto const engine = interpreterOfEachDispatch();
    for (auto const& row: AtomicAccessTable)
    {
        auto const& name = isoline::binary::opcodeInfo(row.opcode).text;
        INFO(name);
        auto const& operation = isoline::binary::atomicOperationRow(row.operation);
        auto const type = row.value == isoline::binary::I64 ? "i64" : "i32";
        auto params = std::string { "i32" };
        auto body = std::string { "local.get 0" };
        for (auto const index: std::views::iota(0U, uint32_t { operation.valueOperands }))
        {
            params += std::format(" {}", type);
            body += std::format(" local.get {}", index + 1);
        }
        auto const module = binaryOf(std::format(
            R"((module (memory 2) {} (data (memory 1) (i32.const 0) "{}") (func (param {}) {} {} {} 1)))",
            memoryOf(Sharing::Shared),
            InitialBytes,
            params,
            operation.valueResults == 0 ? std::string {} : std::format("(result {})", type),
            body,
            name));
        auto harness = Harness { module, engine };
        auto reference = Harness { module, Reference };
        CHECK(operationsOf(*harness.code())
                  .contains(
                      inlineAtomicRowOf(row.operation, row.widthBytes).operationFor(AtomicReach::Shared)));
        auto const old = initialValue(Address, row.widthBytes);
        auto const argumentsAt = [&](uint64_t address) {
            auto args = std::vector<Value> { I32 { static_cast<uint32_t>(address) } };
            auto const operands = std::array<uint64_t, 2> { old, 0xFEDC'BA98'7654'3210 };
            for (auto const operand: std::span { operands }.first(operation.valueOperands))
                args.push_back(valueOf(row, operand));
            return args;
        };
        CHECK(harness.outcome(0, argumentsAt(Address)) == reference.outcome(0, argumentsAt(Address)));
        CHECK(bytesOf(harness, 1) == bytesOf(reference, 1));
        CHECK(std::ranges::all_of(bytesOf(harness, 0), [](std::byte byte) { return byte == std::byte {}; }));
        // Past memory 1's end, within memory 0's: out of bounds; its last aligned address runs.
        CHECK(harness.trap(0, argumentsAt(Length)) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(reference.trap(0, argumentsAt(Length)) == TrapCode::OutOfBoundsMemoryAccess);
        auto const last = argumentsAt(Length - row.widthBytes);
        CHECK(harness.outcome(0, last) == reference.outcome(0, last));
        CHECK(bytesOf(harness, 1) == bytesOf(reference, 1));
        CHECK(std::ranges::all_of(bytesOf(harness, 0), [](std::byte byte) { return byte == std::byte {}; }));
    }
}

TEST_CASE("InterpreterThreads.inlineAtomicTrapOrder", "[atomics]")
{
    // Every inline atomic access checks its effective address as AtomicTrapOrderTable orders an access's
    // checks: alignment first, then bounds; alignment of the address plus the offset, not of the address.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    for (auto const sharing: Sharings)
        for (auto const& row: AtomicAccessTable)
        {
            INFO(nameOf(sharing) << ", " << isoline::binary::opcodeInfo(row.opcode).text);
            auto const& operation = isoline::binary::atomicOperationRow(row.operation);
            auto harness = Harness { binaryOf(moduleOfRow(row, memoryOf(sharing))), engine };
            auto const argumentsAt = [&](uint64_t address) {
                auto args = std::vector<Value> { I32 { static_cast<uint32_t>(address) } };
                for ([[maybe_unused]] auto const index:
                     std::views::iota(0U, uint32_t { operation.valueOperands }))
                    args.push_back(valueOf(row, 0));
                return args;
            };
            auto const width = uint64_t { row.widthBytes };
            // Aligned, past the end; the last aligned address in bounds runs.
            CHECK(harness.trap(0, argumentsAt(65'536)) == TrapCode::OutOfBoundsMemoryAccess);
            CHECK(harness.outcome(0, argumentsAt(65'536 - width)).has_value());
            if (width == 1)
                continue;
            // Unaligned in bounds, and unaligned across the end: alignment first.
            CHECK(harness.trap(0, argumentsAt(1)) == TrapCode::UnalignedAtomic);
            CHECK(harness.trap(0, argumentsAt(65'536 - width + 1)) == TrapCode::UnalignedAtomic);
            CHECK(harness.trap(0, argumentsAt(0xFFFF'FFFF)) == TrapCode::UnalignedAtomic);
        }

    // The effective address is the address plus the offset: an unaligned address with an offset that aligns
    // it runs, and an aligned one with an offset that does not traps.
    for (auto const sharing: Sharings)
    {
        INFO(nameOf(sharing));
        auto harness = Harness { binaryOf(std::format(R"((module {}
            (func (param i32) (result i32) (i32.atomic.rmw.add offset=3 (local.get 0) (i32.const 1)))
            (func (param i32) (result i64) (i64.atomic.load offset=65535 (local.get 0)))))",
                                                      memoryOf(sharing))),
                                 engine };
        CHECK(harness.outcome(0, { I32 { 1 } }).has_value());
        CHECK(harness.trap(0, { I32 { 4 } }) == TrapCode::UnalignedAtomic);
        CHECK(harness.trap(1, { I32 { 1 } }) == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(harness.trap(1, { I32 { 0 } }) == TrapCode::UnalignedAtomic);
    }
}

TEST_CASE("InterpreterThreads.inlineAtomicNarrowWrap", "[atomics]")
{
    // A narrow access wraps its operands to its width and zero-extends what it reads, and touches no byte
    // past its width, on an unshared memory 0 and on a shared one, as the reference does.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    for (auto const sharing: Sharings)
    {
        INFO(nameOf(sharing));
        auto harness = Harness { binaryOf(std::format(R"((module {}
            (data (i32.const 0) "\ff\ff\ff\ff\ff\ff\ff\ff\34\12\00\00")
            (func (param i32 i64) (result i64) (i64.atomic.rmw8.add_u (local.get 0) (local.get 1)))
            (func (param i32 i64 i64) (result i64)
              (i64.atomic.rmw16.cmpxchg_u (local.get 0) (local.get 1) (local.get 2)))
            (func (param i32) (result i32) (i32.atomic.load16_u (local.get 0)))
            (func (param i32 i32) (i32.atomic.store8 (local.get 0) (local.get 1)))
            (func (param i32 i64) (result i64) (i64.atomic.rmw32.xchg_u (local.get 0) (local.get 1)))))",
                                                      memoryOf(sharing))),
                                 engine };
        auto const result = [&harness](uint32_t function, std::vector<Value> const& args) {
            auto const outcome = harness.outcome(function, args);
            REQUIRE(outcome.has_value());
            REQUIRE(outcome->size() == 1);
            return bitsOf(outcome->front());
        };
        auto const byteAt = [&harness](std::size_t offset) {
            return std::to_integer<uint8_t>(bytesOf(harness).at(offset));
        };
        // 0xFF + 0x01 wraps to 0x00 within the byte: no carry into byte 1, the operand's high bits ignored.
        CHECK(result(0, { I32 { 0 }, I64 { 0x1'0000'0101 } }) == 0xFF);
        CHECK(byteAt(0) == 0x00);
        CHECK(byteAt(1) == 0xFF);
        // The expected value compares by its low 16 bits, and the replacement writes its low 16 bits.
        CHECK(result(1, { I32 { 8 }, I64 { 0xFFFF'FFFF'FFFF'1234 }, I64 { 0xABCD'5678 } }) == 0x1234);
        CHECK(littleEndianAt(bytesOf(harness), 8, 4) == 0x5678);
        CHECK(result(1, { I32 { 8 }, I64 { 0x1234 }, I64 { 0x9999 } }) == 0x5678);
        CHECK(littleEndianAt(bytesOf(harness), 8, 4) == 0x5678);
        // Zero-extended: 0xFF00, not sign-extended.
        CHECK(result(2, { I32 { 0 } }) == 0xFF00);
        // A store of one byte writes the operand's low byte only.
        CHECK(harness.outcome(3, { I32 { 2 }, I32 { 0x1234'56AB } }).has_value());
        CHECK(byteAt(2) == 0xAB);
        CHECK(byteAt(3) == 0xFF);
        // An exchange of 4 bytes returns them zero-extended and writes the operand's low 4.
        CHECK(result(4, { I32 { 4 }, I64 { 0xDEAD'BEEF'0000'0001 } }) == 0xFFFF'FFFF);
        CHECK(littleEndianAt(bytesOf(harness), 4, 4) == 1);
        CHECK(byteAt(8 + 4) == 0x00);
    }
}
