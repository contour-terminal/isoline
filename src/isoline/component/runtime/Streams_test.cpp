// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HandleTable.hpp>
#include <isoline/component/runtime/Streams.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/component/runtime/testing/ResourceDoubles.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>

using isoline::component::ComponentLimits;
using isoline::component::binary::Asyncness;
using isoline::component::binary::CanonOption;
using isoline::component::binary::CanonOptionKind;
using isoline::component::binary::CoreInlineExport;
using isoline::component::binary::CoreSort;
using isoline::component::binary::DefinedValueType;
using isoline::component::binary::ExternDesc;
using isoline::component::binary::OwnType;
using isoline::component::binary::PrimitiveValueType;
using isoline::component::binary::Sort;
using isoline::component::binary::TupleType;
using isoline::component::binary::TypeBound;
using isoline::component::binary::TypeDefinition;
using isoline::component::binary::TypeIndex;
using isoline::component::binary::ValueTypeRef;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::canonical::LiveBytesBudget;
using isoline::component::canonical::ResourceValue;
using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::trapOf;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::BufferMaxLength;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::CopyDirection;
using isoline::component::runtime::CopyResult;
using isoline::component::runtime::ElementType;
using isoline::component::runtime::End;
using isoline::component::runtime::EndBytes;
using isoline::component::runtime::EndRef;
using isoline::component::runtime::EndState;
using isoline::component::runtime::EndTable;
using isoline::component::runtime::Event;
using isoline::component::runtime::EventCode;
using isoline::component::runtime::GuestBuffer;
using isoline::component::runtime::GuestBufferSite;
using isoline::component::runtime::HostResourceIdentity;
using isoline::component::runtime::HostResourceImport;
using isoline::component::runtime::IElementBuffer;
using isoline::component::runtime::IReadableBuffer;
using isoline::component::runtime::IWritableBuffer;
using isoline::component::runtime::LiftedFunction;
using isoline::component::runtime::makeGuestBuffer;
using isoline::component::runtime::ReadableFutureEnd;
using isoline::component::runtime::ReadableGuestBuffer;
using isoline::component::runtime::ReadableStreamEnd;
using isoline::component::runtime::ResolvedImports;
using isoline::component::runtime::SyncWaiter;
using isoline::component::runtime::WaitableKind;
using isoline::component::runtime::WaitableSet;
using isoline::component::runtime::WritableFutureEnd;
using isoline::component::runtime::WritableGuestBuffer;
using isoline::component::runtime::WritableStreamEnd;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::coreModule;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::functionType;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::hostFunction;
using isoline::component::runtime::testing::liftedExport;
using isoline::component::runtime::testing::option;
using isoline::component::runtime::testing::RecordingDestructor;
using isoline::component::types::TypeArena;
using isoline::component::types::TypeId;
using isoline::component::types::ValueKind;

namespace
{

/// The handle indices the tests give a pair's ends.
constexpr auto ReaderIndex = uint32_t { 5 };
constexpr auto WriterIndex = uint32_t { 6 };

/// A copy's event payload: its result, and its progress above the low four bits.
[[nodiscard]] constexpr uint32_t packed(CopyResult result, uint32_t progress) noexcept
{
    return static_cast<uint32_t>(result) | (progress << 4U);
}

/// A host buffer of u32 values a writer offers: it lifts them into Values of the arena's u32.
class FakeReadable final: public IReadableBuffer
{
  public:
    FakeReadable(TypeArena const& arena,
                 std::shared_ptr<LiveBytesBudget> budget,
                 std::vector<uint32_t> elements) noexcept:
        _arena { &arena }, _budget { std::move(budget) }, _elements { std::move(elements) }
    {
    }

    [[nodiscard]] uint32_t remain() const noexcept override
    {
        return static_cast<uint32_t>(_elements.size()) - _progress;
    }
    [[nodiscard]] uint32_t progress() const noexcept override { return _progress; }

    [[nodiscard]] std::expected<Values, Trap> read(uint32_t count) override
    {
        REQUIRE(count <= remain());
        auto const types = std::vector<TypeId>(count, _arena->primitive(ValueKind::U32));
        auto builder = ValueBuilder { *_arena, types, _budget };
        for (auto const index: std::views::iota(_progress, _progress + count))
            builder.scalar(_elements[index]);
        _progress += count;
        auto values = builder.finish();
        REQUIRE(values.has_value());
        return std::move(*values);
    }

  private:
    TypeArena const* _arena;
    std::shared_ptr<LiveBytesBudget> _budget;
    std::vector<uint32_t> _elements;
    uint32_t _progress = 0;
};

/// A host buffer a reader offers: what is written to it goes to a vector the test keeps, as the end
/// destroys its buffer once its event is taken.
class FakeWritable final: public IWritableBuffer
{
  public:
    FakeWritable(uint32_t capacity, std::vector<uint32_t>& out) noexcept:
        _capacity { capacity }, _out { &out }
    {
    }

    [[nodiscard]] uint32_t remain() const noexcept override { return _capacity - _progress; }
    [[nodiscard]] uint32_t progress() const noexcept override { return _progress; }

    [[nodiscard]] std::expected<void, Trap> write(Values const& elements, uint32_t count) override
    {
        REQUIRE(count <= remain());
        REQUIRE(elements.rootCount() == count);
        for (auto const index: std::views::iota(std::size_t { 0 }, elements.rootCount()))
            _out->push_back(elements.root(index).scalar<uint32_t>());
        _progress += count;
        return {};
    }

  private:
    uint32_t _capacity;
    std::vector<uint32_t>* _out;
    uint32_t _progress = 0;
};

/// A budget, an arena, an end table, and the buffers of the copies the tests make.
struct EndsFixture
{
    std::shared_ptr<LiveBytesBudget> budget = std::make_shared<LiveBytesBudget>(uint64_t { 1 } << 20U);
    TypeArena arena { ComponentLimits {} };
    EndTable table { *budget };

    /// The element type of @p kind's primitive.
    [[nodiscard]] ElementType element(ValueKind kind) const
    {
        return { .arena = &arena, .element = arena.primitive(kind) };
    }

    /// A u32 element type.
    [[nodiscard]] ElementType u32() const { return element(ValueKind::U32); }

    /// A writer's buffer offering @p elements.
    [[nodiscard]] std::unique_ptr<IElementBuffer> offering(std::vector<uint32_t> elements) const
    {
        return std::make_unique<FakeReadable>(arena, budget, std::move(elements));
    }

    /// A reader's buffer of @p capacity elements, written to @p out.
    [[nodiscard]] static std::unique_ptr<IElementBuffer> receiving(uint32_t capacity,
                                                                   std::vector<uint32_t>& out)
    {
        return std::make_unique<FakeWritable>(capacity, out);
    }
};

/// The two ends of a new pair, rekeyed to their handles: the readable end at ReaderIndex, the writable at
/// WriterIndex.
struct Pair
{
    EndRef readerRef;
    EndRef writerRef;
    End& reader;
    End& writer;
};

/// A new pair of @p readable's kind in @p table, its readable end owned by @p readerOwner and its writable
/// end by @p writerOwner.
[[nodiscard]] Pair newPair(EndTable& table,
                           WaitableKind readable,
                           ElementType const& type,
                           uint32_t readerOwner = 0,
                           uint32_t writerOwner = 1)
{
    auto made = table.newPair(readable, type, readerOwner);
    REQUIRE(made.has_value());
    auto* reader = table.find(made->first);
    auto* writer = table.find(made->second);
    REQUIRE(reader != nullptr);
    REQUIRE(writer != nullptr);
    reader->rekey(readerOwner, ReaderIndex, type);
    writer->rekey(writerOwner, WriterIndex, type);
    return Pair { .readerRef = made->first, .writerRef = made->second, .reader = *reader, .writer = *writer };
}

/// @p end's copy of @p buffer, made once the end admits the copy: an asynchronous built-in's unless
/// @p asyncness says otherwise.
[[nodiscard]] std::expected<void, Trap> copyOf(End& end,
                                               std::unique_ptr<IElementBuffer> buffer,
                                               CopyDirection direction,
                                               Asyncness asyncness = Asyncness::Async)
{
    return end.copy(asyncness, direction, [&buffer] {
        return std::expected<std::unique_ptr<IElementBuffer>, Trap> { std::move(buffer) };
    });
}

/// The trap @p result failed with (REQUIREd).
template <typename T>
[[nodiscard]] TrapCode trapCodeIn(std::expected<T, Trap> const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error().code;
}

} // namespace

TEST_CASE("Streams.copyCompletesWhenBothSidesPending")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 1, 2, 3, 4 }), CopyDirection::Write).has_value());
    CHECK_FALSE(pair.writer.hasPendingEvent());
    CHECK(pair.writer.state() == EndState::Copying);

    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
    CHECK(pair.reader.takePendingEvent() == Event { EventCode::StreamRead, ReaderIndex, 4U << 4U });
    CHECK(pair.writer.takePendingEvent() == Event { EventCode::StreamWrite, WriterIndex, 4U << 4U });
    CHECK(out == std::vector<uint32_t> { 1, 2, 3, 4 });
    CHECK(pair.reader.state() == EndState::Idle);
    CHECK(pair.writer.state() == EndState::Idle);
}

TEST_CASE("Streams.partialCopyNotifiesBothWithProgress")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 1, 2, 3, 4 }), CopyDirection::Write).has_value());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
    CHECK(pair.writer.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
    CHECK(pair.writer.state() == EndState::Idle);
    CHECK(out == std::vector<uint32_t> { 1, 2 });
}

TEST_CASE("Streams.zeroLengthReadIsReadinessProbe")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 1, 2, 3, 4 }), CopyDirection::Write).has_value());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(0, out), CopyDirection::Read).has_value());
    CHECK(pair.reader.takePendingEvent() == Event { EventCode::StreamRead, ReaderIndex, 0 });
    CHECK(pair.writer.state() == EndState::Copying);
    CHECK_FALSE(pair.writer.hasPendingEvent());
}

TEST_CASE("Streams.zeroLengthWriteToPendingReader")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
    REQUIRE(copyOf(pair.writer, ends.offering({}), CopyDirection::Write).has_value());
    CHECK(pair.writer.takePendingEvent() == Event { EventCode::StreamWrite, WriterIndex, 0 });
    CHECK(pair.reader.state() == EndState::Copying);
    CHECK_FALSE(pair.reader.hasPendingEvent());
}

TEST_CASE("Streams.dropWriterNotifiesReaderDropped")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
    REQUIRE(pair.writer.dropEnd().has_value());
    CHECK(ends.table.find(pair.writerRef) == nullptr);
    CHECK(pair.reader.takePendingEvent() == Event { EventCode::StreamRead, ReaderIndex, 1 });
    CHECK(pair.reader.state() == EndState::Done);
    CHECK(trapCodeIn(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read))
          == TrapCode::ReadFromDroppedStream);
}

TEST_CASE("Streams.cancelReadIsImmediateWithGuestPeer")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
    REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
    REQUIRE(pair.reader.hasPendingEvent());
    CHECK(pair.reader.takePendingEvent() == Event { EventCode::StreamRead, ReaderIndex, 2 });
    CHECK(pair.reader.state() == EndState::Idle);
    // An end with no copy in progress has none to cancel.
    CHECK(trapCodeIn(pair.reader.cancel(Asyncness::Async)) == TrapCode::CancelWithoutCopy);
}

TEST_CASE("Streams.sameOwnerNonNumericTraps")
{
    auto ends = EndsFixture {};
    auto out = std::vector<uint32_t> {};
    {
        auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.element(ValueKind::String), 0, 0);
        REQUIRE(copyOf(pair.writer, ends.offering({ 1 }), CopyDirection::Write).has_value());
        CHECK(trapCodeIn(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read))
              == TrapCode::IntraComponentNonNumeric);
    }
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32(), 0, 0);
    REQUIRE(copyOf(pair.writer, ends.offering({ 1 }), CopyDirection::Write).has_value());
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(out == std::vector<uint32_t> { 1 });
}

TEST_CASE("Streams.forwardSplicesPendingCopies")
{
    auto ends = EndsFixture {};
    auto first = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto second = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(copyOf(first.writer, ends.offering({ 1, 2, 3 }), CopyDirection::Write).has_value());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(second.reader, EndsFixture::receiving(8, out), CopyDirection::Read).has_value());

    REQUIRE(End::forward(first.reader, second.writer).has_value());
    CHECK(ends.table.find(first.readerRef) == nullptr);
    CHECK(ends.table.find(second.writerRef) == nullptr);
    CHECK(second.reader.takePendingEvent() == Event { EventCode::StreamRead, ReaderIndex, 3U << 4U });
    CHECK(first.writer.takePendingEvent() == Event { EventCode::StreamWrite, WriterIndex, 3U << 4U });
    CHECK(out == std::vector<uint32_t> { 1, 2, 3 });
}

TEST_CASE("Streams.forwardOfConnectedPairDropsBoth")
{
    auto ends = EndsFixture {};
    auto const before = ends.budget->live();
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(End::forward(pair.reader, pair.writer).has_value());
    // Both ends are gone, so no event is left on either, and their bytes are released.
    CHECK(ends.table.find(pair.readerRef) == nullptr);
    CHECK(ends.table.find(pair.writerRef) == nullptr);
    CHECK(ends.table.live() == 0);
    CHECK(ends.budget->live() == before);
}

TEST_CASE("Futures.readCompletesWithOneValue")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 7 }), CopyDirection::Write).has_value());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(pair.reader.takePendingEvent() == Event { EventCode::FutureRead, ReaderIndex, 0 });
    CHECK(pair.reader.state() == EndState::Done);
    CHECK(pair.writer.takePendingEvent() == Event { EventCode::FutureWrite, WriterIndex, 0 });
    CHECK(pair.writer.state() == EndState::Done);
    CHECK(out == std::vector<uint32_t> { 7 });
    CHECK(trapCodeIn(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read))
          == TrapCode::ReadFromDoneFuture);
}

TEST_CASE("Futures.dropWritableBeforeWriteTraps")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
    CHECK(trapCodeIn(pair.writer.dropEnd()) == TrapCode::DropUnwrittenFuture);
    // The refused drop leaves the end where it was.
    CHECK(ends.table.find(pair.writerRef) == &pair.writer);
}

TEST_CASE("Streams.busyEndsTrap")
{
    // A copy on an end that copies already, and a drop of one, trap as Wasmtime 51 words them.
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 1 }), CopyDirection::Write).has_value());
    CHECK(trapCodeIn(copyOf(pair.writer, ends.offering({ 1 }), CopyDirection::Write))
          == TrapCode::ConcurrentFutureStreamOp);
    CHECK(trapCodeIn(pair.writer.dropEnd()) == TrapCode::DropBusyStream);
    auto future = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(future.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(trapCodeIn(future.reader.dropEnd()) == TrapCode::DropBusyFuture);
}

TEST_CASE("Streams.endTableChargesItsBudget")
{
    // Each end charges EndBytes before it is made; a pair the budget has no room for is refused whole, and a
    // stale reference finds nothing once its slot is reused.
    auto budget = LiveBytesBudget { 3 * isoline::component::runtime::EndBytes };
    auto arena = TypeArena { ComponentLimits {} };
    auto table = EndTable { budget };
    auto const type = ElementType { .arena = &arena, .element = std::nullopt };
    auto first = table.newPair(WaitableKind::ReadableStream, type, std::nullopt);
    REQUIRE(first.has_value());
    CHECK(budget.live() == 2 * isoline::component::runtime::EndBytes);
    CHECK(trapCodeIn(table.newPair(WaitableKind::ReadableFuture, type, std::nullopt))
          == TrapCode::LiveValueBytes);
    CHECK(table.live() == 2);
    REQUIRE(End::forward(*table.find(first->first), *table.find(first->second)).has_value());
    CHECK(budget.live() == 0);
    auto second = table.newPair(WaitableKind::ReadableFuture, type, std::nullopt);
    REQUIRE(second.has_value());
    CHECK(table.find(first->first) == nullptr);
    CHECK(table.find(first->second) == nullptr);
    CHECK(table.find(second->first)->kind() == WaitableKind::ReadableFuture);
    CHECK(table.find(second->second)->kind() == WaitableKind::WritableFuture);
}

namespace
{

/// A component of one module with a one-page memory: its lifted export `grow` (whose options name the memory
/// and a `realloc`) grows the memory by a page.
[[nodiscard]] std::vector<std::byte> memoryComponent()
{
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(coreModule(R"((module
      (memory (export "mem") 1)
      (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 0))
      (func (export "grow") (drop (memory.grow (i32.const 1)))))
    )"));
    auto const instance = builder.coreInstantiate(module, {});
    auto const type = functionType(builder, {}, std::nullopt);
    auto const core = builder.aliasCoreExport(instance, "grow", CoreSort::Func);
    auto options = std::vector<CanonOption> {
        option(CanonOptionKind::Memory, builder.aliasCoreExport(instance, "mem", CoreSort::Memory)),
        option(CanonOptionKind::Realloc, builder.aliasCoreExport(instance, "realloc", CoreSort::Func)),
    };
    auto const lifted = builder.canonLift(core, std::move(options), type);
    std::ignore = builder.exportItem("grow", Sort::Func, lifted);
    return builder.build();
}

/// The @p length bytes at @p address of @p function's memory (REQUIREd in range).
[[nodiscard]] std::span<std::byte> memoryBytes(isoline::component::runtime::ComponentStore& store,
                                               isoline::component::runtime::LiftedFunction const& function,
                                               uint64_t address,
                                               uint64_t length)
{
    REQUIRE(function.options.memory.has_value());
    auto range = store.coreStore().memoryRange(*function.options.memory, address, length);
    REQUIRE(range.has_value());
    return *range;
}

/// @p values as bytes.
[[nodiscard]] std::vector<std::byte> bytesOf(std::initializer_list<unsigned> values)
{
    auto bytes = std::vector<std::byte> {};
    for (auto const value: values)
        bytes.push_back(static_cast<std::byte>(value));
    return bytes;
}

} // namespace

TEST_CASE("Streams.overlappingSameMemoryCopyReadsBeforeWriting")
{
    // One instance's stream<u8>: the writer at [16, 24), the reader at [20, 28) of the same memory. The
    // reader's bytes are the writer's as they were before the copy: read wholly, then written.
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const site = GuestBufferSite { .instance = instance, .side = grow.side, .options = &grow.options };
    auto const type =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U8) };
    auto const source = bytesOf({ 0, 1, 2, 3, 4, 5, 6, 7 });
    std::ranges::copy(source, memoryBytes(store, grow, 16, 8).begin());

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, type, instance, instance);
    auto writing = makeGuestBuffer(store, site, type, CopyDirection::Write, 16, 8);
    REQUIRE(writing.has_value());
    REQUIRE(copyOf(pair.writer, std::move(*writing), CopyDirection::Write).has_value());
    auto reading = makeGuestBuffer(store, site, type, CopyDirection::Read, 20, 8);
    REQUIRE(reading.has_value());
    REQUIRE(copyOf(pair.reader, std::move(*reading), CopyDirection::Read).has_value());
    CHECK(pair.reader.takePendingEvent() == Event { EventCode::StreamRead, ReaderIndex, 8U << 4U });
    auto const landed = memoryBytes(store, grow, 20, 8);
    CHECK(std::vector<std::byte>(landed.begin(), landed.end()) == source);
}

TEST_CASE("Streams.pendingBufferSurvivesMemoryGrow")
{
    // A reader pending at 65 530 in a one-page memory; the guest grows the memory to two pages, then the
    // writer writes 4: the bytes land where the reader asked, the memory looked up afresh after the grow.
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const site = GuestBufferSite { .instance = instance, .side = grow.side, .options = &grow.options };
    auto const type =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U8) };
    auto const source = bytesOf({ 9, 8, 7, 6 });
    std::ranges::copy(source, memoryBytes(store, grow, 0, 4).begin());

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, type, instance, instance);
    auto reading = makeGuestBuffer(store, site, type, CopyDirection::Read, 65'530, 4);
    REQUIRE(reading.has_value());
    REQUIRE(copyOf(pair.reader, std::move(*reading), CopyDirection::Read).has_value());
    REQUIRE(call(store, instance, "grow").result.has_value());
    auto writing = makeGuestBuffer(store, site, type, CopyDirection::Write, 0, 4);
    REQUIRE(writing.has_value());
    REQUIRE(copyOf(pair.writer, std::move(*writing), CopyDirection::Write).has_value());
    CHECK(pair.writer.takePendingEvent() == Event { EventCode::StreamWrite, WriterIndex, 4U << 4U });
    auto const landed = memoryBytes(store, grow, 65'530, 4);
    CHECK(std::vector<std::byte>(landed.begin(), landed.end()) == source);
}

TEST_CASE("Streams.guestBufferChecksItsRange")
{
    // GuestBuffer.__init__'s traps: a count past Buffer.MAX_LENGTH, then a misaligned or out-of-bounds range
    // of a typed buffer that is not empty.
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const site = GuestBufferSite { .instance = instance, .side = grow.side, .options = &grow.options };
    auto const u32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U32) };
    CHECK(trapCodeIn(
              makeGuestBuffer(store, site, u32, CopyDirection::Read, 0, uint64_t { BufferMaxLength } + 1))
          == TrapCode::StreamOpTooBig);
    CHECK(trapCodeIn(makeGuestBuffer(store, site, u32, CopyDirection::Read, 2, 1))
          == TrapCode::UnalignedPointer);
    CHECK(trapCodeIn(makeGuestBuffer(store, site, u32, CopyDirection::Write, 65'532, 2))
          == TrapCode::OutOfBounds);
    // An empty buffer, or one of no payload, is in range wherever it points.
    CHECK(makeGuestBuffer(store, site, u32, CopyDirection::Read, 3, 0).has_value());
    auto const none = ElementType { .arena = grow.side.arena, .element = std::nullopt };
    CHECK(makeGuestBuffer(store, site, none, CopyDirection::Write, 1'000'000, 5).has_value());
}

TEST_CASE("Streams.guestCopyOfValuesGoesThroughLiftAndLower")
{
    // A copy of u32 elements between a guest buffer and a host one goes through the interpretive lift and
    // lower, and a stream of no payload moves only its count.
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const site = GuestBufferSite { .instance = instance, .side = grow.side, .options = &grow.options };
    auto const u32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U32) };
    auto const source = bytesOf({ 1, 0, 0, 0, 2, 0, 0, 0 });
    std::ranges::copy(source, memoryBytes(store, grow, 64, 8).begin());

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, u32, instance, instance);
    auto writing = makeGuestBuffer(store, site, u32, CopyDirection::Write, 64, 2);
    REQUIRE(writing.has_value());
    REQUIRE(copyOf(pair.writer, std::move(*writing), CopyDirection::Write).has_value());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
    CHECK(out == std::vector<uint32_t> { 1, 2 });

    auto lowered = newPair(table, WaitableKind::ReadableStream, u32, instance, instance);
    auto receiving = makeGuestBuffer(store, site, u32, CopyDirection::Read, 128, 4);
    REQUIRE(receiving.has_value());
    REQUIRE(copyOf(lowered.reader, std::move(*receiving), CopyDirection::Read).has_value());
    auto offering =
        std::make_unique<FakeReadable>(*grow.side.arena, store.liveBytes(), std::vector<uint32_t> { 3, 4 });
    REQUIRE(copyOf(lowered.writer, std::move(offering), CopyDirection::Write).has_value());
    CHECK(lowered.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
    auto const stored = memoryBytes(store, grow, 128, 8);
    CHECK(std::vector<std::byte>(stored.begin(), stored.end()) == bytesOf({ 3, 0, 0, 0, 4, 0, 0, 0 }));

    auto const none = ElementType { .arena = grow.side.arena, .element = std::nullopt };
    auto empty = newPair(table, WaitableKind::ReadableStream, none, instance, instance);
    auto offered = makeGuestBuffer(store, site, none, CopyDirection::Write, 0, 3);
    REQUIRE(offered.has_value());
    REQUIRE(copyOf(empty.writer, std::move(*offered), CopyDirection::Write).has_value());
    auto taken = makeGuestBuffer(store, site, none, CopyDirection::Read, 0, 5);
    REQUIRE(taken.has_value());
    REQUIRE(copyOf(empty.reader, std::move(*taken), CopyDirection::Read).has_value());
    CHECK(empty.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 3));
}

TEST_CASE("Streams.endBytesCoverAnEndAndItsPendingBuffer")
{
    // An end charges what it holds while it lives: itself, and the guest buffer a pending copy keeps.
    auto const largestEnd = std::max({ sizeof(ReadableStreamEnd),
                                       sizeof(WritableStreamEnd),
                                       sizeof(ReadableFutureEnd),
                                       sizeof(WritableFutureEnd) });
    auto const largestBuffer = std::max(sizeof(ReadableGuestBuffer), sizeof(WritableGuestBuffer));
    CHECK(EndBytes >= largestEnd + largestBuffer);
}

namespace
{

/// The four bytes of each of @p values, little-endian.
[[nodiscard]] std::vector<std::byte> u32Bytes(std::initializer_list<uint32_t> values)
{
    auto bytes = std::vector<std::byte> {};
    for (auto const value: values)
        for (auto const shift: { 0U, 8U, 16U, 24U })
            bytes.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
    return bytes;
}

/// A guest buffer of @p count elements of @p type at @p pointer of @p function's memory (REQUIREd).
[[nodiscard]] std::unique_ptr<GuestBuffer> guestBuffer(ComponentStore& store,
                                                       uint32_t instance,
                                                       LiftedFunction const& function,
                                                       ElementType const& type,
                                                       CopyDirection direction,
                                                       uint64_t pointer,
                                                       uint64_t count)
{
    auto const site =
        GuestBufferSite { .instance = instance, .side = function.side, .options = &function.options };
    auto made = makeGuestBuffer(store, site, type, direction, pointer, count);
    REQUIRE(made.has_value());
    return std::move(*made);
}

} // namespace

TEST_CASE("Streams.floatCopyCanonicalizesNaN")
{
    // A copy of f32 elements between two guest buffers lifts them, as every other lift does: a NaN arrives
    // as the canonical NaN, whatever its bits were.
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const f32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::F32) };
    auto const source = u32Bytes({ 0x7fc0'0001, 0xff80'0001, 0x3f80'0000 });
    std::ranges::copy(source, memoryBytes(store, grow, 0, 12).begin());

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, f32, instance, instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, instance, grow, f32, CopyDirection::Write, 0, 3),
                   CopyDirection::Write)
                .has_value());
    REQUIRE(copyOf(pair.reader,
                   guestBuffer(store, instance, grow, f32, CopyDirection::Read, 64, 3),
                   CopyDirection::Read)
                .has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 3));
    auto const landed = memoryBytes(store, grow, 64, 12);
    CHECK(std::vector<std::byte>(landed.begin(), landed.end())
          == u32Bytes({ 0x7fc0'0000, 0x7fc0'0000, 0x3f80'0000 }));
}

TEST_CASE("Streams.overlappingRunsPastAChunkKeepTheirBytes")
{
    // One instance's stream<u8> of 12 293 bytes, more than three 4 KiB chunks, the reader's run 3 bytes past
    // the writer's or 3 bytes before it in the same memory: either way the reader's bytes are the writer's as
    // they were before the copy.
    auto const shift = GENERATE(int64_t { 3 }, int64_t { -3 });
    constexpr auto Count = uint64_t { (3 * 4096) + 5 };
    constexpr auto From = uint64_t { 1000 };
    auto const to = static_cast<uint64_t>(static_cast<int64_t>(From) + shift);
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const u8 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U8) };
    auto source = std::vector<std::byte> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, Count))
        source.push_back(static_cast<std::byte>((index * 7) % 251));
    std::ranges::copy(source, memoryBytes(store, grow, From, Count).begin());

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, u8, instance, instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, instance, grow, u8, CopyDirection::Write, From, Count),
                   CopyDirection::Write)
                .has_value());
    REQUIRE(copyOf(pair.reader,
                   guestBuffer(store, instance, grow, u8, CopyDirection::Read, to, Count),
                   CopyDirection::Read)
                .has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, static_cast<uint32_t>(Count)));
    auto const landed = memoryBytes(store, grow, to, Count);
    CHECK(std::vector<std::byte>(landed.begin(), landed.end()) == source);
}

namespace
{

/// A component importing the host resource `r` and `make: func() -> own<r>`, over one module with a
/// one-page memory: its lifted export `keep` stores make's own handle at address 0. Its exports `own` and
/// `pair`, never called, are typed `func() -> own<r>` and `func() -> tuple<u8, u32>`, which puts those
/// element types in the instance's arena. Every lifted export's options name the memory and a `realloc`.
[[nodiscard]] std::vector<std::byte> handleComponent()
{
    auto builder = ComponentBuilder {};
    auto const resource =
        builder.import("r", ExternDesc { .sort = Sort::Type, .index = 0, .bound = TypeBound::SubResource });
    auto const own =
        builder.type(TypeDefinition { .type = DefinedValueType { OwnType { .resource = resource } } });
    auto const tuple = builder.type(
        TypeDefinition { .type = DefinedValueType { TupleType {
                             .elements = { PrimitiveValueType::U8, PrimitiveValueType::U32 } } } });
    auto const make = builder.import(
        "make",
        ExternDesc { .sort = Sort::Func, .index = functionType(builder, {}, TypeIndex { .index = own }) });
    auto const host = builder.coreInlineExports({ CoreInlineExport {
        .name = "make", .sort = CoreSort::Func, .index = builder.canonLower(make, {}) } });
    auto const module = builder.coreModule(coreModule(R"((module
      (import "host" "make" (func $make (result i32)))
      (memory (export "mem") 1)
      (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 0))
      (func (export "keep") (i32.store (i32.const 0) (call $make)))
      (func (export "zero") (result i32) (i32.const 0)))
    )"));
    auto const instance = builder.coreInstantiate(module, { { "host", host } });
    auto const lift = [&](std::string const& name,
                          std::string_view core,
                          std::optional<ValueTypeRef> result) {
        auto options = std::vector<CanonOption> {
            option(CanonOptionKind::Memory, builder.aliasCoreExport(instance, "mem", CoreSort::Memory)),
            option(CanonOptionKind::Realloc, builder.aliasCoreExport(instance, "realloc", CoreSort::Func)),
        };
        auto const type = functionType(builder, {}, result);
        auto const lifted =
            builder.canonLift(builder.aliasCoreExport(instance, std::string { core }, CoreSort::Func),
                              std::move(options),
                              type);
        std::ignore = builder.exportItem(name, Sort::Func, lifted);
    };
    lift("keep", "keep", std::nullopt);
    lift("own", "zero", TypeIndex { .index = own });
    lift("pair", "zero", TypeIndex { .index = tuple });
    return builder.build();
}

/// A harness of handleComponent(), instantiated with a host `r` whose destructor records what it destroys
/// and a `make` that returns r's of representation 5, 6, ….
struct HandleFixture
{
    Harness harness { handleComponent() };
    std::shared_ptr<HostResourceIdentity const> identity =
        std::make_shared<HostResourceIdentity const>(HostResourceIdentity { .name = "r" });
    std::shared_ptr<RecordingDestructor> destructor = std::make_shared<RecordingDestructor>();
    uint32_t next = 5;
    uint32_t instance = harness.instance(imports());

    /// The root's imports: r, then make.
    [[nodiscard]] ResolvedImports imports()
    {
        auto make = hostFunction([this](ComponentStore& store, Values const&, ValueBuilder& results)
                                     -> std::expected<void, isoline::api::HostFailure> {
            auto const type = store.hostResourceTypeOf(*identity);
            if (!type)
                return std::unexpected { embedderFailure() };
            results.resource(ResourceValue { .type = *type, .rep = next++ });
            return {};
        });
        auto resolved = ResolvedImports {};
        resolved.values.emplace_back(HostResourceImport { .identity = identity, .destructor = destructor });
        resolved.values.emplace_back(std::move(make));
        resolved.imports = { 0, 1 };
        return resolved;
    }

    /// The result type of the lifted export @p name: an element type of the instance.
    [[nodiscard]] ElementType resultOf(std::string_view name) const
    {
        auto const& function = liftedExport(*harness.store, instance, name);
        return ElementType { .arena = function.side.arena,
                             .element = (*function.side.arena)[function.type].result };
    }
};

/// A reader's host buffer whose every write fails.
class FailingWritable final: public IWritableBuffer
{
  public:
    [[nodiscard]] uint32_t remain() const noexcept override { return 1; }
    [[nodiscard]] uint32_t progress() const noexcept override { return 0; }
    [[nodiscard]] std::expected<void, Trap> write(Values const&, uint32_t) override
    {
        return std::unexpected { trapOf(TrapCode::StoreDeleted) };
    }
};

/// An instance number no instance has: an owner that makes a pair's two ends belong to two instances.
constexpr auto OtherOwner = uint32_t { 1000 };

} // namespace

TEST_CASE("Streams.failedWriteUndeliversLiftedOwns")
{
    // A writer's guest buffer offers make's own; the read lifts it out of the writer's table, then the
    // reader's write fails. The own is in no table: it goes back as a failed lowering's do, so the store's
    // end destroys its host resource.
    auto fixture = HandleFixture {};
    auto& store = *fixture.harness.store;
    REQUIRE(call(store, fixture.instance, "keep").result.has_value());
    {
        auto const own = fixture.resultOf("own");
        auto const& keep = liftedExport(store, fixture.instance, "keep");
        auto table = EndTable { *store.liveBytes() };
        auto pair = newPair(table, WaitableKind::ReadableStream, own, OtherOwner, fixture.instance);
        REQUIRE(copyOf(pair.writer,
                       guestBuffer(store, fixture.instance, keep, own, CopyDirection::Write, 0, 1),
                       CopyDirection::Write)
                    .has_value());
        CHECK(trapCodeIn(copyOf(pair.reader, std::make_unique<FailingWritable>(), CopyDirection::Read))
              == TrapCode::StoreDeleted);
    }
    CHECK(fixture.destructor->destroyed.empty());
    fixture.harness.store.reset();
    CHECK(fixture.destructor->destroyed == std::vector<uint32_t> { 5 });
}

TEST_CASE("Streams.guestCopyOfOwnsMovesTheHandle")
{
    // An own copied between two guest buffers leaves the writer's table and enters the reader's: the reader
    // finds a handle, and the store's end destroys the resource once.
    auto fixture = HandleFixture {};
    auto& store = *fixture.harness.store;
    REQUIRE(call(store, fixture.instance, "keep").result.has_value());
    auto const& keep = liftedExport(store, fixture.instance, "keep");
    {
        auto const own = fixture.resultOf("own");
        auto table = EndTable { *store.liveBytes() };
        auto pair = newPair(table, WaitableKind::ReadableStream, own, OtherOwner, fixture.instance);
        REQUIRE(copyOf(pair.writer,
                       guestBuffer(store, fixture.instance, keep, own, CopyDirection::Write, 0, 1),
                       CopyDirection::Write)
                    .has_value());
        REQUIRE(copyOf(pair.reader,
                       guestBuffer(store, fixture.instance, keep, own, CopyDirection::Read, 16, 1),
                       CopyDirection::Read)
                    .has_value());
        CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 1));
    }
    // The reader holds a handle, 0 being none's.
    auto const landed = memoryBytes(store, keep, 16, 4);
    CHECK(std::vector<std::byte>(landed.begin(), landed.end()) != u32Bytes({ 0 }));
    fixture.harness.store.reset();
    CHECK(fixture.destructor->destroyed == std::vector<uint32_t> { 5 });
}

TEST_CASE("Streams.guestCopyOfCompoundElementsKeepsTheirLayout")
{
    // tuple<u8, u32> elements, 8 bytes each with three of padding, copied between two guest buffers through
    // the lift and the lower: each field lands at its offset.
    auto fixture = HandleFixture {};
    auto& store = *fixture.harness.store;
    auto const& keep = liftedExport(store, fixture.instance, "keep");
    auto const tuple = fixture.resultOf("pair");
    auto const source = u32Bytes({ 0xaaaa'aa07, 0x0102'0304, 0xbbbb'bb09, 0x0506'0708 });
    std::ranges::copy(source, memoryBytes(store, keep, 32, 16).begin());
    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, tuple, OtherOwner, fixture.instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, fixture.instance, keep, tuple, CopyDirection::Write, 32, 2),
                   CopyDirection::Write)
                .has_value());
    REQUIRE(copyOf(pair.reader,
                   guestBuffer(store, fixture.instance, keep, tuple, CopyDirection::Read, 64, 2),
                   CopyDirection::Read)
                .has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
    auto const landed = memoryBytes(store, keep, 64, 16);
    CHECK(landed[0] == std::byte { 7 });
    CHECK(std::vector<std::byte>(landed.begin() + 4, landed.begin() + 8) == u32Bytes({ 0x0102'0304 }));
    CHECK(landed[8] == std::byte { 9 });
    CHECK(std::vector<std::byte>(landed.begin() + 12, landed.end()) == u32Bytes({ 0x0506'0708 }));
}

TEST_CASE("Futures.cancelReadReportsCancelled")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
    CHECK(pair.reader.takePendingEvent()
          == Event { EventCode::FutureRead, ReaderIndex, static_cast<uint32_t>(CopyResult::Cancelled) });
    CHECK(pair.reader.state() == EndState::Idle);
    // The value is still to come: the reader reads it now.
    REQUIRE(copyOf(pair.writer, ends.offering({ 3 }), CopyDirection::Write).has_value());
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(out == std::vector<uint32_t> { 3 });
}

TEST_CASE("Futures.writerToldReaderDropped")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 3 }), CopyDirection::Write).has_value());
    REQUIRE(pair.reader.dropEnd().has_value());
    CHECK(pair.writer.takePendingEvent()
          == Event { EventCode::FutureWrite, WriterIndex, static_cast<uint32_t>(CopyResult::Dropped) });
    CHECK(pair.writer.state() == EndState::Done);
    CHECK(trapCodeIn(copyOf(pair.writer, ends.offering({ 3 }), CopyDirection::Write))
          == TrapCode::WriteToDroppedFuture);
    // Done, the writable end may drop though it never wrote its value.
    CHECK(pair.writer.dropEnd().has_value());
    CHECK(ends.table.live() == 0);
}

TEST_CASE("Streams.cancelKeepsAPendingEvent")
{
    // The writer dropped while the reader copies: the reader's Dropped event is pending already, so the
    // cancel sets none, and the event the reader takes is that one.
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
    REQUIRE(pair.writer.dropEnd().has_value());
    REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
    CHECK(pair.reader.takePendingEvent()
          == Event { EventCode::StreamRead, ReaderIndex, packed(CopyResult::Dropped, 0) });
    CHECK(pair.reader.state() == EndState::Done);
}

TEST_CASE("Streams.cancelWithSyncWaiterTraps")
{
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
    {
        auto wait = pair.reader.beginSyncWait();
        REQUIRE(wait.has_value());
        CHECK(pair.reader.syncWaiter() == SyncWaiter::Waiting);
        CHECK(trapCodeIn(pair.reader.cancel(Asyncness::Async)) == TrapCode::ConcurrentFutureStreamOp);
        CHECK(pair.reader.state() == EndState::Copying);
    }
    REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Cancelled, 0));
}

TEST_CASE("Streams.builtinsCheckTheEndBeforeItsSet")
{
    // definitions.py's copy and cancel_copy check the end's state before its set: a synchronous write to a
    // Done end in a waitable set traps as a write to a dropped stream, one to an idle end there as a
    // synchronous use of a waitable in a set; a cancel likewise. A refused copy makes no buffer.
    auto ends = EndsFixture {};
    auto set = WaitableSet {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    pair.writer.join(&set);
    CHECK(trapCodeIn(copyOf(pair.writer, ends.offering({ 1 }), CopyDirection::Write, Asyncness::Sync))
          == TrapCode::WaitableSyncAndAsync);
    CHECK(trapCodeIn(pair.writer.cancel(Asyncness::Sync)) == TrapCode::CancelWithoutCopy);

    REQUIRE(copyOf(pair.writer, ends.offering({ 1 }), CopyDirection::Write).has_value());
    CHECK(trapCodeIn(copyOf(pair.writer, ends.offering({ 1 }), CopyDirection::Write, Asyncness::Sync))
          == TrapCode::ConcurrentFutureStreamOp);
    CHECK(trapCodeIn(pair.writer.cancel(Asyncness::Sync)) == TrapCode::WaitableSyncAndAsync);
    REQUIRE(pair.writer.cancel(Asyncness::Async).has_value());
    CHECK(pair.writer.takePendingEvent().p2 == packed(CopyResult::Cancelled, 0));

    REQUIRE(pair.reader.dropEnd().has_value());
    CHECK(pair.writer.takePendingEvent().p2 == packed(CopyResult::Dropped, 0));
    REQUIRE(pair.writer.state() == EndState::Done);
    auto made = 0;
    auto const refused = pair.writer.copy(Asyncness::Sync, CopyDirection::Write, [&] {
        ++made;
        return std::expected<std::unique_ptr<IElementBuffer>, Trap> { ends.offering({ 1 }) };
    });
    CHECK(trapCodeIn(refused) == TrapCode::WriteToDroppedStream);
    CHECK(made == 0);
}
