// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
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
#include <isoline/component/runtime/ElementTypes.hpp>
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
using isoline::component::canonical::ResourceTypeIndex;
using isoline::component::canonical::ResourceValue;
using isoline::component::canonical::Trap;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::trapOf;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::runtime::BorrowScope;
using isoline::component::runtime::BufferMaxLength;
using isoline::component::runtime::ComponentStore;
using isoline::component::runtime::CopyChunkElements;
using isoline::component::runtime::CopyDirection;
using isoline::component::runtime::copyElements;
using isoline::component::runtime::CopyResult;
using isoline::component::runtime::elementsOf;
using isoline::component::runtime::ElementType;
using isoline::component::runtime::ElementTypeTable;
using isoline::component::runtime::End;
using isoline::component::runtime::EndBytes;
using isoline::component::runtime::EndRef;
using isoline::component::runtime::EndState;
using isoline::component::runtime::EndTable;
using isoline::component::runtime::Event;
using isoline::component::runtime::EventCode;
using isoline::component::runtime::GuestBuffer;
using isoline::component::runtime::GuestBufferSite;
using isoline::component::runtime::GuestImplementor;
using isoline::component::runtime::HandleTable;
using isoline::component::runtime::HostResourceIdentity;
using isoline::component::runtime::HostResourceImport;
using isoline::component::runtime::IElementBuffer;
using isoline::component::runtime::IReadableBuffer;
using isoline::component::runtime::IWritableBuffer;
using isoline::component::runtime::LiftedFunction;
using isoline::component::runtime::makeGuestBuffer;
using isoline::component::runtime::NoElement;
using isoline::component::runtime::ReadableFutureEnd;
using isoline::component::runtime::ReadableGuestBuffer;
using isoline::component::runtime::ReadableStreamEnd;
using isoline::component::runtime::ResolvedImports;
using isoline::component::runtime::ResourceBindings;
using isoline::component::runtime::ResourceHandle;
using isoline::component::runtime::ResourceOperations;
using isoline::component::runtime::ResourceStore;
using isoline::component::runtime::SyncWaiter;
using isoline::component::runtime::WaitableEntry;
using isoline::component::runtime::WaitableKind;
using isoline::component::runtime::WaitableSet;
using isoline::component::runtime::WaitableSetEntry;
using isoline::component::runtime::WritableFutureEnd;
using isoline::component::runtime::WritableGuestBuffer;
using isoline::component::runtime::WritableStreamEnd;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::coreModule;
using isoline::component::runtime::testing::CountingMeter;
using isoline::component::runtime::testing::embedderFailure;
using isoline::component::runtime::testing::functionType;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::hostFunction;
using isoline::component::runtime::testing::liftedExport;
using isoline::component::runtime::testing::option;
using isoline::component::runtime::testing::RecordingDestructor;
using isoline::component::types::ResourceTypeId;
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
        _counts.push_back(count);
        auto const types = std::vector<TypeId>(count, _arena->primitive(ValueKind::U32));
        auto builder = ValueBuilder { *_arena, types, _budget };
        for (auto const index: std::views::iota(_progress, _progress + count))
            builder.scalar(_elements[index]);
        _progress += count;
        auto values = builder.finish();
        REQUIRE(values.has_value());
        return std::move(*values);
    }

    /// The count of each read, in order.
    [[nodiscard]] std::vector<uint32_t> const& counts() const noexcept { return _counts; }

  private:
    TypeArena const* _arena;
    std::shared_ptr<LiveBytesBudget> _budget;
    std::vector<uint32_t> _elements;
    std::vector<uint32_t> _counts;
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
        _counts.push_back(count);
        for (auto const index: std::views::iota(std::size_t { 0 }, elements.rootCount()))
            _out->push_back(elements.root(index).scalar<uint32_t>());
        _progress += count;
        return {};
    }

    /// The count of each write, in order.
    [[nodiscard]] std::vector<uint32_t> const& counts() const noexcept { return _counts; }

  private:
    uint32_t _capacity;
    std::vector<uint32_t>* _out;
    std::vector<uint32_t> _counts;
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
    // A busy readable end's handle is removed, as a lift removes it; a writable one's dropped (Wasmtime 51's
    // handle_table.rs, drop-stream.wast:158-160).
    CHECK(trapCodeIn(pair.writer.dropEnd()) == TrapCode::DropBusyStream);
    auto out = std::vector<uint32_t> {};
    auto reading = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(copyOf(reading.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(trapCodeIn(reading.reader.dropEnd()) == TrapCode::RemoveBusyStream);
    auto future = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
    REQUIRE(copyOf(future.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(trapCodeIn(future.reader.dropEnd()) == TrapCode::RemoveBusyFuture);
    auto writing = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
    REQUIRE(copyOf(writing.writer, ends.offering({ 1 }), CopyDirection::Write).has_value());
    CHECK(trapCodeIn(writing.writer.dropEnd()) == TrapCode::DropBusyFuture);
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

/// A component of one module with a memory of @p pages pages: its lifted export `grow` (whose options name
/// the memory and a `realloc`) grows the memory by a page.
[[nodiscard]] std::vector<std::byte> memoryComponent(uint32_t pages = 1)
{
    auto builder = ComponentBuilder {};
    auto const module = builder.coreModule(coreModule(std::format(R"((module
      (memory (export "mem") {})
      (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 0))
      (func (export "grow") (drop (memory.grow (i32.const 1)))))
    )",
                                                                  pages)));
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
    // of a typed buffer, an empty one too (component-model 36b9b95).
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
    // An empty typed buffer is held to its alignment and to the memory's end; one of no payload is in range
    // wherever it points.
    CHECK(trapCodeIn(makeGuestBuffer(store, site, u32, CopyDirection::Read, 3, 0))
          == TrapCode::UnalignedPointer);
    CHECK(trapCodeIn(makeGuestBuffer(store, site, u32, CopyDirection::Read, 65'540, 0))
          == TrapCode::OutOfBounds);
    CHECK(makeGuestBuffer(store, site, u32, CopyDirection::Read, 65'536, 0).has_value());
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
/// two-page memory: its lifted export `keep` stores make's own handle at address 0, and `fill(n, stride)`
/// stores n new ones, @p stride bytes apart from address 0. Its exports `own`,
/// `pair`, `text` and `owned-text`, never called, are typed `func() -> own<r>`, `func() -> tuple<u8, u32>`,
/// `func() -> string` and `func() -> tuple<own<r>, string>`, which puts those element types in the
/// instance's arena. Every lifted export's options name the memory and a `realloc`: one that returns 0,
/// except `growing`'s, which grows the memory by a page and returns that page's address, `failing`'s, which
/// traps, and `counting`'s, which returns 120 000 for its first CopyChunkElements calls and traps after.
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
    auto const ownedText = builder.type(
        TypeDefinition { .type = DefinedValueType { TupleType {
                             .elements = { TypeIndex { .index = own }, PrimitiveValueType::String } } } });
    auto const make = builder.import(
        "make",
        ExternDesc { .sort = Sort::Func, .index = functionType(builder, {}, TypeIndex { .index = own }) });
    auto const host = builder.coreInlineExports({ CoreInlineExport {
        .name = "make", .sort = CoreSort::Func, .index = builder.canonLower(make, {}) } });
    auto const module = builder.coreModule(coreModule(R"((module
      (import "host" "make" (func $make (result i32)))
      (memory (export "mem") 2)
      (global $calls (mut i32) (i32.const 0))
      (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 0))
      (func (export "counting-realloc") (param i32 i32 i32 i32) (result i32)
        (global.set $calls (i32.add (global.get $calls) (i32.const 1)))
        (if (i32.gt_u (global.get $calls) (i32.const 4096)) (then unreachable))
        (i32.const 120000))
      (func (export "fill") (param $n i32) (param $stride i32) (local $at i32)
        (block $done
          (loop $next
            (br_if $done (i32.eqz (local.get $n)))
            (i32.store (local.get $at) (call $make))
            (local.set $at (i32.add (local.get $at) (local.get $stride)))
            (local.set $n (i32.sub (local.get $n) (i32.const 1)))
            (br $next))))
      (func (export "growing-realloc") (param i32 i32 i32 i32) (result i32)
        (i32.mul (memory.grow (i32.const 1)) (i32.const 65536)))
      (func (export "failing-realloc") (param i32 i32 i32 i32) (result i32) unreachable)
      (func (export "keep") (i32.store (i32.const 0) (call $make)))
      (func (export "zero") (result i32) (i32.const 0)))
    )"));
    auto const instance = builder.coreInstantiate(module, { { "host", host } });
    auto const lift = [&](std::string const& name,
                          std::string_view core,
                          std::optional<ValueTypeRef> result,
                          std::string const& realloc = "realloc",
                          std::vector<ValueTypeRef> const& params = {}) {
        auto options = std::vector<CanonOption> {
            option(CanonOptionKind::Memory, builder.aliasCoreExport(instance, "mem", CoreSort::Memory)),
            option(CanonOptionKind::Realloc, builder.aliasCoreExport(instance, realloc, CoreSort::Func)),
        };
        auto const type = functionType(builder, params, result);
        auto const lifted =
            builder.canonLift(builder.aliasCoreExport(instance, std::string { core }, CoreSort::Func),
                              std::move(options),
                              type);
        std::ignore = builder.exportItem(name, Sort::Func, lifted);
    };
    lift("keep", "keep", std::nullopt);
    lift("own", "zero", TypeIndex { .index = own });
    lift("pair", "zero", TypeIndex { .index = tuple });
    lift("text", "zero", PrimitiveValueType::String);
    lift("owned-text", "zero", TypeIndex { .index = ownedText });
    lift("growing", "keep", std::nullopt, "growing-realloc");
    lift("failing", "keep", std::nullopt, "failing-realloc");
    lift("counting", "keep", std::nullopt, "counting-realloc");
    lift("fill", "fill", std::nullopt, "realloc", { PrimitiveValueType::U32, PrimitiveValueType::U32 });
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

namespace
{

/// The four bytes of each of @p words, little-endian, stored from the start of @p bytes (REQUIREd to fit).
void storeWords(std::span<std::byte> bytes, std::span<uint32_t const> words)
{
    REQUIRE(bytes.size() >= words.size() * 4);
    for (auto const index: std::views::iota(std::size_t { 0 }, words.size()))
        for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
            bytes[(index * 4) + byte] = static_cast<std::byte>((words[index] >> (8 * byte)) & 0xffU);
}

/// The little-endian word at @p offset of @p bytes.
[[nodiscard]] uint32_t wordAt(std::span<std::byte const> bytes, std::size_t offset)
{
    auto word = uint32_t { 0 };
    for (auto const byte: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
        word |= static_cast<uint32_t>(bytes[offset + byte]) << (8 * byte);
    return word;
}

/// The bits of @p count f32 elements: index i is i, as a float.
[[nodiscard]] std::vector<uint32_t> floatWords(uint32_t count)
{
    auto words = std::vector<uint32_t> {};
    words.reserve(count);
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
        words.push_back(std::bit_cast<uint32_t>(static_cast<float>(index)));
    return words;
}

/// The bits of the canonical NaN.
constexpr auto CanonicalNaN = uint32_t { 0x7fc0'0000 };

} // namespace

TEST_CASE("Streams.largeFloatCopyStaysWithinTheBudget")
{
    // #245: a rendezvous of 2^23 f32 elements between two guest buffers of one instance trapped
    // LiveValueBytes under the default budget of 256 MiB, lifted all at once, a value node and its root's
    // bookkeeping each (some 32 bytes). Scaled down to run in seconds under the sanitizers: 2^18 elements
    // under 4 MiB, half the issue's ratio, so that the lift all at once (some 8 MiB) is well past the budget.
    // Lifted CopyChunkElements at a time, they arrive, each NaN as the canonical NaN.
    constexpr auto Count = uint32_t { 1 } << 18U;
    constexpr auto Bytes = uint64_t { Count } * 4;
    constexpr auto Budget = uint64_t { 4 } << 20U;
    static_assert(2 * Budget * (uint64_t { 1 } << 23U) == (uint64_t { 256 } << 20U) * Count);
    auto options = HarnessOptions {};
    options.limits.maxLiveValueBytes = Budget;
    auto harness = Harness { memoryComponent(static_cast<uint32_t>((2 * Bytes) / 65'536)), options };
    auto& store = *harness.store;
    REQUIRE(store.liveBytes()->limit() == Budget);
    // The copy polls, as a built-in does within the call that makes it.
    auto const invocation = store.coreStore().openInvocation();
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const f32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::F32) };
    auto words = floatWords(Count);
    words.front() = 0x7fc0'0001;
    words[Count / 2] = 0xff80'0001;
    words.back() = 0x7fff'ffff;
    storeWords(memoryBytes(store, grow, 0, Bytes), words);

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, f32, instance, instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, instance, grow, f32, CopyDirection::Write, 0, Count),
                   CopyDirection::Write)
                .has_value());
    REQUIRE(copyOf(pair.reader,
                   guestBuffer(store, instance, grow, f32, CopyDirection::Read, Bytes, Count),
                   CopyDirection::Read)
                .has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, Count));
    CHECK(pair.writer.takePendingEvent().p2 == packed(CopyResult::Completed, Count));
    words.front() = CanonicalNaN;
    words[Count / 2] = CanonicalNaN;
    words.back() = CanonicalNaN;
    auto expected = std::vector<std::byte>(Bytes);
    storeWords(expected, words);
    auto const landed = memoryBytes(store, grow, Bytes, Bytes);
    CHECK(std::ranges::equal(landed, expected));
}

TEST_CASE("Streams.overlappingGenericRunsPastAChunkKeepTheirValues")
{
    // One instance's stream<f32> of more than three chunks of the generic path, the reader's run 3 elements
    // past the writer's or 3 before it in the same memory: either way the reader's elements are the writer's
    // as they were before the copy.
    auto const shift = GENERATE(int64_t { 3 }, int64_t { -3 });
    constexpr auto Count = (3 * CopyChunkElements) + 5;
    constexpr auto From = uint64_t { 4000 };
    auto const to = static_cast<uint64_t>(static_cast<int64_t>(From) + (4 * shift));
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    // The copy polls, as a built-in does within the call that makes it.
    auto const invocation = store.coreStore().openInvocation();
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const f32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::F32) };
    auto const words = floatWords(Count);
    storeWords(memoryBytes(store, grow, From, uint64_t { Count } * 4), words);
    auto source = std::vector<std::byte>(uint64_t { Count } * 4);
    storeWords(source, words);

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, f32, instance, instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, instance, grow, f32, CopyDirection::Write, From, Count),
                   CopyDirection::Write)
                .has_value());
    REQUIRE(copyOf(pair.reader,
                   guestBuffer(store, instance, grow, f32, CopyDirection::Read, to, Count),
                   CopyDirection::Read)
                .has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, Count));
    CHECK(std::ranges::equal(memoryBytes(store, grow, to, uint64_t { Count } * 4), source));
}

TEST_CASE("Streams.chunkedGenericCopyPollsAsItGoes")
{
    // The generic path's chunks of f32 elements are each below a poll's granule of bytes; the copy still
    // counts them all, so an interrupted store's copy of five chunks ends Interrupted.
    constexpr auto Count = 5 * CopyChunkElements;
    auto harness = Harness { memoryComponent(4) };
    auto& store = *harness.store;
    // The copy polls, as a built-in does within the call that makes it.
    auto const invocation = store.coreStore().openInvocation();
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const f32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::F32) };
    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, f32, instance, instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, instance, grow, f32, CopyDirection::Write, 0, Count),
                   CopyDirection::Write)
                .has_value());
    store.coreStore().interrupter()->interrupt();
    CHECK(trapCodeIn(copyOf(pair.reader,
                            guestBuffer(store, instance, grow, f32, CopyDirection::Read, 131'072, Count),
                            CopyDirection::Read))
          == TrapCode::Interrupted);
}

TEST_CASE("Streams.byteCopyPollsAsItGoes")
{
    // As the generic path, the byte copy of a run longer than a poll's granule ends Interrupted.
    constexpr auto Count = uint64_t { 100'000 };
    auto harness = Harness { memoryComponent(4) };
    auto& store = *harness.store;
    auto const invocation = store.coreStore().openInvocation();
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const u8 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U8) };
    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, u8, instance, instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, instance, grow, u8, CopyDirection::Write, 0, Count),
                   CopyDirection::Write)
                .has_value());
    store.coreStore().interrupter()->interrupt();
    CHECK(trapCodeIn(copyOf(pair.reader,
                            guestBuffer(store, instance, grow, u8, CopyDirection::Read, 131'072, Count),
                            CopyDirection::Read))
          == TrapCode::Interrupted);
}

TEST_CASE("Streams.hostReadWithoutRoomTraps")
{
    // A host's read of a guest's elements lifts them, charged to the store's live bytes.
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const u32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U32) };
    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, u32, instance, instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, instance, grow, u32, CopyDirection::Write, 0, 64),
                   CopyDirection::Write)
                .has_value());
    auto out = std::vector<uint32_t> {};
    auto& budget = *store.liveBytes();
    auto const taken = budget.available() - 64;
    auto receiving = EndsFixture::receiving(64, out);
    REQUIRE(budget.charge(taken).has_value());
    auto const copied = copyOf(pair.reader, std::move(receiving), CopyDirection::Read);
    budget.release(taken);
    CHECK(trapCodeIn(copied) == TrapCode::LiveValueBytes);
    CHECK(out.empty());
}

TEST_CASE("Streams.buffersOfNoPayloadCarryOnlyACount")
{
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const none = ElementType { .arena = grow.side.arena, .element = std::nullopt };
    auto const buffer = guestBuffer(store, instance, grow, none, CopyDirection::Write, 0, 5);
    CHECK(buffer->directBytes().empty());
    auto* const readable = dynamic_cast<IReadableBuffer*>(buffer.get());
    REQUIRE(readable != nullptr);
    auto const read = readable->read(3);
    REQUIRE(read.has_value());
    CHECK(read->rootCount() == 0);
    CHECK(buffer->progress() == 3);
    CHECK(buffer->remain() == 2);
}

TEST_CASE("Streams.zeroLengthCopiesGiveWay")
{
    // definitions.py's End.copy: a zero-length copy pending on the other side is a readiness probe; a copy
    // with room completes it and waits in its place, and so does a zero-length read meeting a zero-length
    // write. A zero-length write meeting a pending zero-length read completes itself instead.
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto out = std::vector<uint32_t> {};

    SECTION("a write displaces a pending zero-length read")
    {
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(0, out), CopyDirection::Read).has_value());
        CHECK_FALSE(pair.reader.hasPendingEvent());
        REQUIRE(copyOf(pair.writer, ends.offering({ 1, 2, 3 }), CopyDirection::Write).has_value());
        CHECK(pair.reader.takePendingEvent() == Event { EventCode::StreamRead, ReaderIndex, 0 });
        CHECK(pair.writer.state() == EndState::Copying);
        CHECK_FALSE(pair.writer.hasPendingEvent());
        // The writer's buffer waits in the probe's place: the next read takes its elements.
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(3, out), CopyDirection::Read).has_value());
        CHECK(pair.writer.takePendingEvent().p2 == packed(CopyResult::Completed, 3));
        CHECK(out == std::vector<uint32_t> { 1, 2, 3 });
    }

    SECTION("a read displaces a pending zero-length write")
    {
        REQUIRE(copyOf(pair.writer, ends.offering({}), CopyDirection::Write).has_value());
        CHECK_FALSE(pair.writer.hasPendingEvent());
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
        CHECK(pair.writer.takePendingEvent() == Event { EventCode::StreamWrite, WriterIndex, 0 });
        CHECK(pair.reader.state() == EndState::Copying);
        CHECK_FALSE(pair.reader.hasPendingEvent());
        REQUIRE(copyOf(pair.writer, ends.offering({ 4, 5 }), CopyDirection::Write).has_value());
        CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
        CHECK(out == std::vector<uint32_t> { 4, 5 });
    }

    SECTION("a zero-length read displaces a pending zero-length write")
    {
        REQUIRE(copyOf(pair.writer, ends.offering({}), CopyDirection::Write).has_value());
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(0, out), CopyDirection::Read).has_value());
        CHECK(pair.writer.takePendingEvent() == Event { EventCode::StreamWrite, WriterIndex, 0 });
        CHECK(pair.reader.state() == EndState::Copying);
        CHECK_FALSE(pair.reader.hasPendingEvent());
    }

    SECTION("a zero-length write leaves a pending zero-length read waiting")
    {
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(0, out), CopyDirection::Read).has_value());
        REQUIRE(copyOf(pair.writer, ends.offering({}), CopyDirection::Write).has_value());
        CHECK(pair.writer.takePendingEvent() == Event { EventCode::StreamWrite, WriterIndex, 0 });
        CHECK(pair.reader.state() == EndState::Copying);
        CHECK_FALSE(pair.reader.hasPendingEvent());
    }
}

TEST_CASE("Streams.progressAccumulatesWhileAnEventIsPending")
{
    // The writer offers five; the reader reads two, then two more while the writer's first event is still
    // pending: the writer's event, taken once, reports the four its buffer moved, and drops the fifth.
    auto ends = EndsFixture {};
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 1, 2, 3, 4, 5 }), CopyDirection::Write).has_value());
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
    REQUIRE(pair.writer.hasPendingEvent());
    CHECK(pair.writer.state() == EndState::Copying);

    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
    CHECK(pair.writer.takePendingEvent()
          == Event { EventCode::StreamWrite, WriterIndex, packed(CopyResult::Completed, 4) });
    CHECK(pair.writer.state() == EndState::Idle);
    CHECK(out == std::vector<uint32_t> { 1, 2, 3, 4 });
    // The event took the writer's buffer: the next read waits for a new write.
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
    CHECK_FALSE(pair.reader.hasPendingEvent());
}

TEST_CASE("Streams.cancelReportsWhatMoved")
{
    auto ends = EndsFixture {};
    auto out = std::vector<uint32_t> {};

    SECTION("after partial progress")
    {
        // The writer's event for two of four is pending when it cancels: it reports them, cancelled.
        auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
        REQUIRE(copyOf(pair.writer, ends.offering({ 1, 2, 3, 4 }), CopyDirection::Write).has_value());
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
        REQUIRE(pair.writer.cancel(Asyncness::Async).has_value());
        CHECK(pair.writer.takePendingEvent()
              == Event { EventCode::StreamWrite, WriterIndex, packed(CopyResult::Cancelled, 2) });
        CHECK(pair.writer.state() == EndState::Idle);
    }

    SECTION("a copy that lands while cancelling")
    {
        // The reader cancels; before it takes its event, a write fills its buffer still pending: the event
        // reports those elements, cancelled.
        auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
        REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
        REQUIRE(copyOf(pair.writer, ends.offering({ 1, 2, 3 }), CopyDirection::Write).has_value());
        CHECK(pair.writer.takePendingEvent().p2 == packed(CopyResult::Completed, 3));
        CHECK(pair.reader.takePendingEvent()
              == Event { EventCode::StreamRead, ReaderIndex, packed(CopyResult::Cancelled, 3) });
        CHECK(out == std::vector<uint32_t> { 1, 2, 3 });
    }

    SECTION("after a future's value moved")
    {
        // The value moved before either end took its event: each cancel finds the copy complete.
        auto pair = newPair(ends.table, WaitableKind::ReadableFuture, ends.u32());
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
        REQUIRE(copyOf(pair.writer, ends.offering({ 7 }), CopyDirection::Write).has_value());
        REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
        REQUIRE(pair.writer.cancel(Asyncness::Async).has_value());
        auto const completed = static_cast<uint32_t>(CopyResult::Completed);
        CHECK(pair.reader.takePendingEvent() == Event { EventCode::FutureRead, ReaderIndex, completed });
        CHECK(pair.writer.takePendingEvent() == Event { EventCode::FutureWrite, WriterIndex, completed });
        CHECK(pair.reader.state() == EndState::Done);
        CHECK(pair.writer.state() == EndState::Done);
        CHECK(out == std::vector<uint32_t> { 7 });
    }

    SECTION("copy, cancel and drop while cancelling")
    {
        // Until its event is taken, a cancelling end is busy: a copy, a second cancel and a drop trap.
        auto pair = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
        REQUIRE(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read).has_value());
        REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
        CHECK(pair.reader.state() == EndState::CancellingCopy);
        CHECK(trapCodeIn(copyOf(pair.reader, EndsFixture::receiving(4, out), CopyDirection::Read))
              == TrapCode::ConcurrentFutureStreamOp);
        CHECK(trapCodeIn(pair.reader.cancel(Asyncness::Async)) == TrapCode::CancelWithoutCopy);
        CHECK(trapCodeIn(pair.reader.dropEnd()) == TrapCode::RemoveBusyStream);
        CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Cancelled, 0));
        CHECK(pair.reader.dropEnd().has_value());
    }
}

TEST_CASE("Streams.forwardCases")
{
    auto ends = EndsFixture {};
    auto first = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto second = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto out = std::vector<uint32_t> {};

    SECTION("a peer already dropped")
    {
        // The forwarded reader's writer is gone: both forwarded ends drop, which tells the second reader.
        REQUIRE(first.writer.dropEnd().has_value());
        REQUIRE(End::forward(first.reader, second.writer).has_value());
        CHECK(ends.table.find(first.readerRef) == nullptr);
        CHECK(ends.table.find(second.writerRef) == nullptr);
        CHECK(ends.table.live() == 1);
        CHECK(second.reader.takePendingEvent()
              == Event { EventCode::StreamRead, ReaderIndex, packed(CopyResult::Dropped, 0) });
    }

    SECTION("the reader's buffer is the smaller")
    {
        // Three of five move, and the writer's buffer keeps the other two.
        REQUIRE(copyOf(first.writer, ends.offering({ 1, 2, 3, 4, 5 }), CopyDirection::Write).has_value());
        REQUIRE(copyOf(second.reader, EndsFixture::receiving(3, out), CopyDirection::Read).has_value());
        REQUIRE(End::forward(first.reader, second.writer).has_value());
        CHECK(second.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 3));
        CHECK(out == std::vector<uint32_t> { 1, 2, 3 });
        REQUIRE(copyOf(second.reader, EndsFixture::receiving(3, out), CopyDirection::Read).has_value());
        CHECK(second.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
        CHECK(first.writer.takePendingEvent().p2 == packed(CopyResult::Completed, 5));
        CHECK(out == std::vector<uint32_t> { 1, 2, 3, 4, 5 });
    }

    SECTION("only the writer pending")
    {
        REQUIRE(copyOf(first.writer, ends.offering({ 1, 2 }), CopyDirection::Write).has_value());
        REQUIRE(End::forward(first.reader, second.writer).has_value());
        CHECK_FALSE(first.writer.hasPendingEvent());
        REQUIRE(copyOf(second.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
        CHECK(first.writer.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
        CHECK(out == std::vector<uint32_t> { 1, 2 });
    }

    SECTION("only the reader pending")
    {
        REQUIRE(copyOf(second.reader, EndsFixture::receiving(2, out), CopyDirection::Read).has_value());
        REQUIRE(End::forward(first.reader, second.writer).has_value());
        CHECK_FALSE(second.reader.hasPendingEvent());
        REQUIRE(copyOf(first.writer, ends.offering({ 1, 2 }), CopyDirection::Write).has_value());
        CHECK(second.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 2));
        CHECK(out == std::vector<uint32_t> { 1, 2 });
    }
}

TEST_CASE("Streams.failedGuestCopiesGiveOwnsBack")
{
    // A copy between two guest buffers that traps part of the way leaves each own it took in exactly one
    // place: the store's end destroys the host resource once.
    auto fixture = HandleFixture {};
    auto& store = *fixture.harness.store;
    REQUIRE(call(store, fixture.instance, "keep").result.has_value());
    auto const& keep = liftedExport(store, fixture.instance, "keep");

    SECTION("a lift that fails")
    {
        // The writer offers make's own, then handle 0, which no table holds: the read lifts the first out of
        // the writer's table and traps on the second, so the first goes back.
        auto const own = fixture.resultOf("own");
        auto table = EndTable { *store.liveBytes() };
        auto pair = newPair(table, WaitableKind::ReadableStream, own, OtherOwner, fixture.instance);
        REQUIRE(copyOf(pair.writer,
                       guestBuffer(store, fixture.instance, keep, own, CopyDirection::Write, 0, 2),
                       CopyDirection::Write)
                    .has_value());
        CHECK(trapCodeIn(copyOf(pair.reader,
                                guestBuffer(store, fixture.instance, keep, own, CopyDirection::Read, 16, 2),
                                CopyDirection::Read))
              == TrapCode::UnknownHandle);
    }

    SECTION("a lowering that fails")
    {
        // A tuple<own<r>, string>: the own is lowered into the reader's table, then the string's `realloc`
        // traps, so the own leaves that table again and goes back.
        auto const ownedText = fixture.resultOf("owned-text");
        auto const& failing = liftedExport(store, fixture.instance, "failing");
        auto const memory = memoryBytes(store, keep, 0, 128);
        storeWords(memory.subspan(4), std::vector<uint32_t> { 100, 3 });
        std::ranges::copy(bytesOf({ 'a', 'b', 'c' }), memory.begin() + 100);
        auto table = EndTable { *store.liveBytes() };
        auto pair = newPair(table, WaitableKind::ReadableStream, ownedText, OtherOwner, fixture.instance);
        REQUIRE(copyOf(pair.writer,
                       guestBuffer(store, fixture.instance, keep, ownedText, CopyDirection::Write, 0, 1),
                       CopyDirection::Write)
                    .has_value());
        CHECK(trapCodeIn(
                  copyOf(pair.reader,
                         guestBuffer(store, fixture.instance, failing, ownedText, CopyDirection::Read, 32, 1),
                         CopyDirection::Read))
              == TrapCode::Core);
    }

    CHECK(fixture.destructor->destroyed.empty());
    fixture.harness.store.reset();
    CHECK(fixture.destructor->destroyed == std::vector<uint32_t> { 5 });
}

TEST_CASE("Streams.memoryGrowsDuringALowering")
{
    // A stream<string> between two guest buffers of one memory, whose reader's `realloc` grows the memory by
    // a page for each string: every string lands in its new page, the memory looked up afresh after each.
    auto fixture = HandleFixture {};
    auto& store = *fixture.harness.store;
    auto const& keep = liftedExport(store, fixture.instance, "keep");
    auto const& growing = liftedExport(store, fixture.instance, "growing");
    auto const text = fixture.resultOf("text");
    auto const strings = std::vector<std::string> { "hello", "abc", "stream" };
    auto const memory = memoryBytes(store, keep, 0, 512);
    auto pairs = std::vector<uint32_t> {};
    auto at = uint32_t { 300 };
    for (auto const& string: strings)
    {
        pairs.push_back(at);
        pairs.push_back(static_cast<uint32_t>(string.size()));
        std::ranges::copy(std::as_bytes(std::span { string }), memory.begin() + at);
        at += 16;
    }
    storeWords(memory.subspan(200), pairs);

    auto table = EndTable { *store.liveBytes() };
    auto pair = newPair(table, WaitableKind::ReadableStream, text, OtherOwner, fixture.instance);
    REQUIRE(copyOf(pair.writer,
                   guestBuffer(store, fixture.instance, keep, text, CopyDirection::Write, 200, 3),
                   CopyDirection::Write)
                .has_value());
    REQUIRE(copyOf(pair.reader,
                   guestBuffer(store, fixture.instance, growing, text, CopyDirection::Read, 400, 3),
                   CopyDirection::Read)
                .has_value());
    CHECK(pair.reader.takePendingEvent().p2 == packed(CopyResult::Completed, 3));
    auto const landed = memoryBytes(store, keep, 400, 24);
    for (auto const index: std::views::iota(std::size_t { 0 }, strings.size()))
    {
        auto const pointer = wordAt(landed, index * 8);
        auto const length = wordAt(landed, (index * 8) + 4);
        CHECK(pointer == (index + 2) * 65'536);
        REQUIRE(length == strings[index].size());
        auto const bytes = memoryBytes(store, keep, pointer, length);
        CHECK(std::ranges::equal(bytes, std::as_bytes(std::span { strings[index] })));
    }
}

TEST_CASE("Streams.hostCopiesPastAChunkGoInChunks")
{
    // A copy between a host buffer and a guest one of two chunks and three elements moves them
    // CopyChunkElements at a time, front to back, in either direction.
    constexpr auto Count = (2 * CopyChunkElements) + 3;
    auto harness = Harness { memoryComponent() };
    auto& store = *harness.store;
    auto const invocation = store.coreStore().openInvocation();
    auto const instance = harness.instance();
    auto const& grow = liftedExport(store, instance, "grow");
    auto const u32 =
        ElementType { .arena = grow.side.arena, .element = grow.side.arena->primitive(ValueKind::U32) };
    auto elements = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, Count))
        elements.push_back((index * 7) + 1);
    auto const chunks = std::vector<uint32_t> { CopyChunkElements, CopyChunkElements, 3 };

    SECTION("host to guest")
    {
        auto from = FakeReadable { *grow.side.arena, store.liveBytes(), elements };
        auto to = guestBuffer(store, instance, grow, u32, CopyDirection::Read, 0, Count);
        auto& writable = dynamic_cast<WritableGuestBuffer&>(*to);
        REQUIRE(copyElements(from, writable, Count).has_value());
        CHECK(from.counts() == chunks);
        CHECK(writable.progress() == Count);
        auto expected = std::vector<std::byte>(uint64_t { Count } * 4);
        storeWords(expected, elements);
        CHECK(std::ranges::equal(memoryBytes(store, grow, 0, uint64_t { Count } * 4), expected));
    }

    SECTION("guest to host")
    {
        storeWords(memoryBytes(store, grow, 0, uint64_t { Count } * 4), elements);
        auto from = guestBuffer(store, instance, grow, u32, CopyDirection::Write, 0, Count);
        auto& readable = dynamic_cast<ReadableGuestBuffer&>(*from);
        auto out = std::vector<uint32_t> {};
        auto to = FakeWritable { Count, out };
        REQUIRE(copyElements(readable, to, Count).has_value());
        CHECK(to.counts() == chunks);
        CHECK(readable.progress() == Count);
        CHECK(out == elements);
    }
}

TEST_CASE("Streams.ownsOfAFailedSecondChunkGoBack")
{
    // A copy of owns between two guest buffers whose second chunk traps: the first chunk's owns moved into
    // the reader's table, the second's go back, so the store's end destroys every resource exactly once.
    auto fixture = HandleFixture {};
    auto& store = *fixture.harness.store;
    auto const& keep = liftedExport(store, fixture.instance, "keep");
    auto resources = uint32_t { 0 };

    SECTION("its lift fails")
    {
        // CopyChunkElements + 1 owns, then handle 0: the second chunk lifts one own, then traps.
        resources = CopyChunkElements + 1;
        REQUIRE(call(store, fixture.instance, "fill", [&](ValueBuilder& arguments) {
                    arguments.scalar(resources);
                    arguments.scalar(uint32_t { 4 });
                }).result.has_value());
        auto const own = fixture.resultOf("own");
        auto table = EndTable { *store.liveBytes() };
        auto pair = newPair(table, WaitableKind::ReadableStream, own, OtherOwner, fixture.instance);
        REQUIRE(
            copyOf(pair.writer,
                   guestBuffer(store, fixture.instance, keep, own, CopyDirection::Write, 0, resources + 1),
                   CopyDirection::Write)
                .has_value());
        CHECK(trapCodeIn(copyOf(
                  pair.reader,
                  guestBuffer(store, fixture.instance, keep, own, CopyDirection::Read, 65'536, resources + 1),
                  CopyDirection::Read))
              == TrapCode::UnknownHandle);
        // The first chunk landed.
        CHECK(wordAt(memoryBytes(store, keep, 65'536, 4), 0) != 0);
    }

    SECTION("its lowering fails")
    {
        // CopyChunkElements + 2 tuple<own<r>, string>: the reader's `realloc` traps at the second chunk's
        // first string, its own lowered already, which leaves the reader's table again.
        resources = CopyChunkElements + 2;
        REQUIRE(call(store, fixture.instance, "fill", [&](ValueBuilder& arguments) {
                    arguments.scalar(resources);
                    arguments.scalar(uint32_t { 12 });
                }).result.has_value());
        auto const memory = memoryBytes(store, keep, 0, 65'536);
        for (auto const index: std::views::iota(uint32_t { 0 }, resources))
            storeWords(memory.subspan((uint64_t { index } * 12) + 4), std::vector<uint32_t> { 60'000, 3 });
        std::ranges::copy(bytesOf({ 'a', 'b', 'c' }), memory.begin() + 60'000);
        auto const ownedText = fixture.resultOf("owned-text");
        auto const& counting = liftedExport(store, fixture.instance, "counting");
        auto table = EndTable { *store.liveBytes() };
        auto pair = newPair(table, WaitableKind::ReadableStream, ownedText, OtherOwner, fixture.instance);
        REQUIRE(
            copyOf(pair.writer,
                   guestBuffer(store, fixture.instance, keep, ownedText, CopyDirection::Write, 0, resources),
                   CopyDirection::Write)
                .has_value());
        CHECK(trapCodeIn(copyOf(
                  pair.reader,
                  guestBuffer(
                      store, fixture.instance, counting, ownedText, CopyDirection::Read, 65'536, resources),
                  CopyDirection::Read))
              == TrapCode::Core);
        // The first chunk landed.
        auto const landed = memoryBytes(store, keep, 65'536, 12);
        CHECK(wordAt(landed, 0) != 0);
        CHECK(wordAt(landed, 4) == 120'000);
    }

    CHECK(fixture.destructor->destroyed.empty());
    fixture.harness.store.reset();
    auto destroyed = fixture.destructor->destroyed;
    std::ranges::sort(destroyed);
    auto expected = std::vector<uint32_t> {};
    for (auto const rep: std::views::iota(uint32_t { 5 }, 5 + resources))
        expected.push_back(rep);
    CHECK(destroyed == expected);
}

namespace
{

/// An end table, two instances, and the types stream<u32> and future<u32> of one arena: what lifting and
/// lowering an end takes.
struct TransferFixture
{
    EndsFixture ends {};
    ResourceStore resources;
    uint32_t from = resources.instances().add();
    uint32_t to = resources.instances().add();
    ElementTypeTable identities { *ends.budget };
    ResourceBindings bindings {};
    TypeId streamOfU32 = wrap(ValueKind::Stream, ends.arena.primitive(ValueKind::U32));
    TypeId futureOfU32 = wrap(ValueKind::Future, ends.arena.primitive(ValueKind::U32));

    explicit TransferFixture(ComponentLimits const& limits = {}): resources { limits } {}

    /// @p kind of @p element.
    [[nodiscard]] TypeId wrap(ValueKind kind, std::optional<TypeId> element)
    {
        auto children = std::vector<std::optional<TypeId>> {};
        if (element)
            children.emplace_back(element);
        auto const id = ends.arena.intern({ .kind = kind, .children = std::move(children) });
        REQUIRE(id.has_value());
        auto meter = CountingMeter {};
        REQUIRE(identities.identify(ends.arena, *id, bindings, meter).has_value());
        return *id;
    }

    /// What the ends of @ref streamOfU32 and @ref futureOfU32 carry.
    [[nodiscard]] ElementType u32() const { return elementsOf(ends.arena, streamOfU32, bindings); }

    /// The handle operations of @p instance's side.
    [[nodiscard]] ResourceOperations side(uint32_t instance)
    {
        return ResourceOperations { resources, ends.table, instance, bindings, BorrowScope {} };
    }

    /// @p instance's table.
    [[nodiscard]] HandleTable& table(uint32_t instance) { return resources.instances()[instance].handles; }

    /// Gives @p end to @p instance, as one of @p type.
    /// @return Its handle index.
    uint32_t give(End& end, uint32_t instance, ElementType const& type)
    {
        auto const index = table(instance).add(WaitableEntry { .kind = end.kind(), .waitable = &end });
        REQUIRE(index.has_value());
        end.rekey(instance, *index, type);
        return *index;
    }

    /// Gives @p end, of u32s, to @p instance.
    /// @return Its handle index.
    uint32_t give(End& end, uint32_t instance) { return give(end, instance, u32()); }

    /// The trap lifting @p index of @ref from as @p type ends in, after which the handle is still there when
    /// it was.
    [[nodiscard]] TrapCode refusedLift(TypeId type, uint32_t index)
    {
        auto const held = table(from).get(index).has_value();
        auto lifting = side(from);
        auto const code = trapCodeIn(lifting.liftEnd(ends.arena, type, index));
        CHECK(table(from).get(index).has_value() == held);
        return code;
    }

    /// The trap lowering @p value into @ref to as @p type ends in, which adds no handle.
    [[nodiscard]] TrapCode refusedLowering(TypeId type, EndRef value)
    {
        auto const held = resources.budget().used();
        auto lowering = side(to);
        auto const code = trapCodeIn(lowering.lowerEnd(ends.arena, type, value));
        CHECK(resources.budget().used() == held);
        return code;
    }
};

} // namespace

TEST_CASE("Streams.endMovesBetweenInstances")
{
    // lift_async_value then lower_async_value: the handle leaves one table, the end has no holder while it
    // passes, and the other instance holds it at an index of its own, which its events report.
    auto fixture = TransferFixture {};
    auto& ends = fixture.ends;
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, fixture.u32());
    auto const index = fixture.give(pair.reader, fixture.from);
    auto lifting = fixture.side(fixture.from);
    auto const value = lifting.liftEnd(ends.arena, fixture.streamOfU32, index);
    REQUIRE(value.has_value());
    CHECK(*value == pair.readerRef);
    CHECK(trapCodeIn(fixture.table(fixture.from).get(index)) == TrapCode::UnknownHandle);
    CHECK_FALSE(pair.reader.owner().has_value());

    // A writer that drops while the end passes tells it; the end is Idle until that event is taken.
    REQUIRE(pair.writer.dropEnd().has_value());
    std::ignore = fixture.table(fixture.to).add(WaitableEntry {}); // another index than it had
    auto lowering = fixture.side(fixture.to);
    auto const lowered = lowering.lowerEnd(ends.arena, fixture.streamOfU32, *value);
    REQUIRE(lowered.has_value());
    CHECK(*lowered != index);
    CHECK(pair.reader.owner() == fixture.to);
    CHECK(pair.reader.index() == *lowered);
    auto const entry = fixture.table(fixture.to).get(*lowered);
    REQUIRE(entry.has_value());
    CHECK(std::get<WaitableEntry>(entry->get())
          == WaitableEntry { .kind = WaitableKind::ReadableStream, .waitable = &pair.reader });
    CHECK(pair.reader.takePendingEvent()
          == Event { EventCode::StreamRead, *lowered, packed(CopyResult::Dropped, 0) });
}

TEST_CASE("Streams.liftEndsTheHostsHold")
{
    // The host held the end by a hold, which a guest's taking it suspends; the guest's lift hands it on,
    // and the hold is over whoever holds it next: it neither comes back nor counts.
    auto fixture = TransferFixture {};
    auto& ends = fixture.ends;
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, fixture.u32());
    pair.reader.release(); // the host's, as a host function's result is before the guest takes it
    pair.reader.holdForHost(7);
    CHECK(ends.table.hostHeld() == 1);
    auto const index = fixture.give(pair.reader, fixture.from);
    CHECK(ends.table.hostHeld() == 0);
    auto lifting = fixture.side(fixture.from);
    REQUIRE(lifting.liftEnd(ends.arena, fixture.streamOfU32, index).has_value());
    CHECK_FALSE(pair.reader.hostHold().has_value());
    CHECK(ends.table.hostHeld() == 0);
}

TEST_CASE("Streams.liftChecksTheHandleThenTheEnd")
{
    // lift_async_value's traps, in its order: the handle, its kind, the elements, the state, the set.
    auto fixture = TransferFixture {};
    auto& ends = fixture.ends;
    auto const stream = fixture.streamOfU32;
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, fixture.u32());
    auto const reader = fixture.give(pair.reader, fixture.from);
    auto const writer = fixture.give(pair.writer, fixture.from);

    for (auto const index: { 0U, writer + 1, 0xffff'ffffU })
        CHECK(fixture.refusedLift(stream, index) == TrapCode::UnknownHandle);
    // The wrong direction, the wrong family, and handles that are no end.
    CHECK(fixture.refusedLift(stream, writer) == TrapCode::WrongHandleType);
    CHECK(fixture.refusedLift(fixture.futureOfU32, reader) == TrapCode::WrongHandleType);
    auto set = WaitableSet {};
    auto const setIndex = fixture.table(fixture.from).add(WaitableSetEntry { .set = &set });
    auto const type = fixture.resources.types().create(GuestImplementor { .componentInstance = fixture.to });
    REQUIRE(setIndex.has_value());
    REQUIRE(type.has_value());
    auto const resource = fixture.table(fixture.from).add(ResourceHandle { .type = *type });
    REQUIRE(resource.has_value());
    CHECK(fixture.refusedLift(stream, *setIndex) == TrapCode::WrongHandleType);
    CHECK(fixture.refusedLift(stream, *resource) == TrapCode::WrongHandleType);

    // The elements are checked before the state, the state before the set.
    auto const ofU8 = fixture.wrap(ValueKind::Stream, ends.arena.primitive(ValueKind::U8));
    auto const ofNone = fixture.wrap(ValueKind::Stream, std::nullopt);
    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    pair.reader.join(&set);
    CHECK(fixture.refusedLift(ofU8, reader) == TrapCode::WrongHandleType);
    CHECK(fixture.refusedLift(ofNone, reader) == TrapCode::WrongHandleType);
    CHECK(fixture.refusedLift(stream, reader) == TrapCode::RemoveBusyStream);
    REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
    CHECK(pair.reader.state() == EndState::CancellingCopy);
    CHECK(fixture.refusedLift(stream, reader) == TrapCode::RemoveBusyStream);
    std::ignore = pair.reader.takePendingEvent();
    CHECK(fixture.refusedLift(stream, reader) == TrapCode::LiftInWaitableSet);

    // Told that the writer dropped, it is Done.
    REQUIRE(pair.writer.dropEnd().has_value());
    CHECK(fixture.refusedLift(stream, reader) == TrapCode::LiftInWaitableSet);
    std::ignore = pair.reader.takePendingEvent();
    CHECK(fixture.refusedLift(stream, reader) == TrapCode::LiftDroppedStream);
    pair.reader.join(nullptr);
    CHECK(fixture.refusedLift(stream, reader) == TrapCode::LiftDroppedStream);
    CHECK(pair.reader.owner() == fixture.from);
}

TEST_CASE("Futures.liftChecksTheEnd")
{
    // The future's rows of the same checks: busy, already read, in a set.
    auto fixture = TransferFixture {};
    auto& ends = fixture.ends;
    auto const future = fixture.futureOfU32;
    auto pair = newPair(ends.table, WaitableKind::ReadableFuture, fixture.u32());
    auto const reader = fixture.give(pair.reader, fixture.from);
    auto const writer = fixture.give(pair.writer, fixture.from);
    CHECK(fixture.refusedLift(future, writer) == TrapCode::WrongHandleType);
    CHECK(fixture.refusedLift(fixture.streamOfU32, reader) == TrapCode::WrongHandleType);
    auto set = WaitableSet {};
    pair.reader.join(&set);
    CHECK(fixture.refusedLift(future, reader) == TrapCode::LiftInWaitableSet);
    pair.reader.join(nullptr);

    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(fixture.refusedLift(future, reader) == TrapCode::RemoveBusyFuture);
    pair.writer.rekey(fixture.to, writer, fixture.u32());
    REQUIRE(copyOf(pair.writer, ends.offering({ 9 }), CopyDirection::Write).has_value());
    std::ignore = pair.reader.takePendingEvent();
    CHECK(out == std::vector<uint32_t> { 9 });
    CHECK(fixture.refusedLift(future, reader) == TrapCode::LiftDoneFuture);
}

TEST_CASE("Streams.lowerRefusesAnEndThatIsNotPassing")
{
    // What lower_async_value asserts of a value, which a host can hand in wrong: no end there any more or
    // ever, a writable end, another family, other elements, an end an instance holds, or one that copies.
    auto fixture = TransferFixture {};
    auto& ends = fixture.ends;
    auto const stream = fixture.streamOfU32;
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, fixture.u32());
    CHECK(fixture.refusedLowering(stream, pair.readerRef) == TrapCode::LowerWrongEnd); // held
    pair.reader.release();
    pair.writer.release();
    CHECK(fixture.refusedLowering(stream, EndRef {}) == TrapCode::LowerWrongEnd);
    CHECK(fixture.refusedLowering(stream, { .slot = 99, .generation = 1 }) == TrapCode::LowerWrongEnd);
    auto stale = pair.readerRef;
    ++stale.generation;
    CHECK(fixture.refusedLowering(stream, stale) == TrapCode::LowerWrongEnd);
    CHECK(fixture.refusedLowering(stream, pair.writerRef) == TrapCode::LowerWrongEnd);
    CHECK(fixture.refusedLowering(fixture.futureOfU32, pair.readerRef) == TrapCode::LowerWrongEnd);
    auto const ofU8 = fixture.wrap(ValueKind::Stream, ends.arena.primitive(ValueKind::U8));
    CHECK(fixture.refusedLowering(ofU8, pair.readerRef) == TrapCode::LowerWrongEnd);

    auto out = std::vector<uint32_t> {};
    REQUIRE(copyOf(pair.reader, EndsFixture::receiving(1, out), CopyDirection::Read).has_value());
    CHECK(fixture.refusedLowering(stream, pair.readerRef) == TrapCode::LowerWrongEnd);
    REQUIRE(pair.reader.cancel(Asyncness::Async).has_value());
    std::ignore = pair.reader.takePendingEvent();

    // One value passed twice: the first lowering takes the end.
    auto lowering = fixture.side(fixture.to);
    REQUIRE(lowering.lowerEnd(ends.arena, stream, pair.readerRef).has_value());
    CHECK(fixture.refusedLowering(stream, pair.readerRef) == TrapCode::LowerWrongEnd);
}

TEST_CASE("Streams.failedLoweringGivesEndsBack")
{
    // The second end finds no room: the first one's handle goes again, and no instance holds either.
    auto limits = ComponentLimits {};
    limits.maxHandles = 1;
    auto fixture = TransferFixture { limits };
    auto& ends = fixture.ends;
    auto first = newPair(ends.table, WaitableKind::ReadableStream, fixture.u32());
    auto second = newPair(ends.table, WaitableKind::ReadableStream, fixture.u32());
    first.reader.release();
    second.reader.release();
    auto lowering = fixture.side(fixture.to);
    auto const index = lowering.lowerEnd(ends.arena, fixture.streamOfU32, first.readerRef);
    REQUIRE(index.has_value());
    CHECK(trapCodeIn(lowering.lowerEnd(ends.arena, fixture.streamOfU32, second.readerRef))
          == TrapCode::Handles);
    CHECK_FALSE(second.reader.owner().has_value());
    lowering.rollBackLoweredOwns();
    CHECK_FALSE(fixture.table(fixture.to).get(*index).has_value());
    CHECK_FALSE(first.reader.owner().has_value());
    // It can pass again, into the slot it gave back.
    CHECK(lowering.lowerEnd(ends.arena, fixture.streamOfU32, first.readerRef) == *index);
}

TEST_CASE("Streams.ownElementsCrossArenas")
{
    // stream<own r> from one component to another, whose own arena names the resource otherwise: the runtime
    // type each instance binds it to decides. Lowered, the end is of its new holder's type, which its next
    // lift reads its elements by.
    auto fixture = TransferFixture {};
    auto& ends = fixture.ends;
    auto other = TypeArena { ComponentLimits {} };
    auto const resourceOf = [](TypeArena& arena, ResourceBindings& bindings, uint32_t bound) {
        auto const resource = arena.newResource({});
        REQUIRE(resource.has_value());
        bindings.bind(*resource, ResourceTypeIndex { bound });
        return *resource;
    };
    auto const streamOf = [&](TypeArena& arena, ResourceBindings& bindings, ResourceTypeId resource) {
        auto const own = arena.intern({ .kind = ValueKind::Own, .resource = resource });
        REQUIRE(own.has_value());
        auto const stream = arena.intern({ .kind = ValueKind::Stream, .children = { *own } });
        REQUIRE(stream.has_value());
        auto meter = CountingMeter {};
        REQUIRE(fixture.identities.identify(arena, *stream, bindings, meter).has_value());
        return *stream;
    };
    constexpr auto Ours = uint32_t { 1 };
    constexpr auto Theirs = uint32_t { 2 };
    auto const streamOfR =
        streamOf(ends.arena, fixture.bindings, resourceOf(ends.arena, fixture.bindings, Ours));
    auto otherBindings = ResourceBindings {};
    std::ignore = resourceOf(other, otherBindings, Theirs);
    auto const bound = GENERATE(1U, 2U); // ours, theirs
    auto const streamOfT = streamOf(other, otherBindings, resourceOf(other, otherBindings, bound));
    auto const ofR = elementsOf(ends.arena, streamOfR, fixture.bindings);
    auto const ofT = elementsOf(other, streamOfT, otherBindings);
    REQUIRE(ofR.element.has_value());
    REQUIRE(ofT.element.has_value());
    REQUIRE((ends.arena)[*ofR.element].resource != other[*ofT.element].resource);
    auto const isOf = [](End const& end, ElementType const& type) {
        auto const& held = end.elementType();
        return held.arena == type.arena && held.element == type.element && held.identity == type.identity;
    };
    auto receiving = [&] {
        return ResourceOperations {
            fixture.resources, ends.table, fixture.to, otherBindings, BorrowScope {}
        };
    };

    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ofR);
    auto const index = fixture.give(pair.reader, fixture.from, ofR);
    auto lifting = fixture.side(fixture.from);
    auto const value = lifting.liftEnd(ends.arena, streamOfR, index);
    REQUIRE(value.has_value());
    auto lowering = receiving();
    auto const lowered = lowering.lowerEnd(other, streamOfT, *value);
    REQUIRE(lowered.has_value() == (bound == Ours));
    if (!lowered)
    {
        CHECK(lowered.error().code == TrapCode::LowerWrongEnd);
        CHECK(isOf(pair.reader, ofR));
        CHECK_FALSE(pair.reader.owner().has_value());
        // Nor does it lift, held by the instance but of the other's type.
        auto foreign = newPair(ends.table, WaitableKind::ReadableStream, ofT);
        CHECK(fixture.refusedLift(streamOfR, fixture.give(foreign.reader, fixture.from, ofT))
              == TrapCode::WrongHandleType);
        return;
    }
    CHECK(isOf(pair.reader, ofT));
    CHECK(pair.reader.owner() == fixture.to);

    // And back.
    auto returning = receiving();
    auto const again = returning.liftEnd(other, streamOfT, *lowered);
    REQUIRE(again.has_value());
    auto back = fixture.side(fixture.from);
    REQUIRE(back.lowerEnd(ends.arena, streamOfR, *again).has_value());
    CHECK(isOf(pair.reader, ofR));
}

TEST_CASE("Streams.unidentifiedElementsNeverCross")
{
    // An element type no store identified equals none, the absent payload's included.
    auto fixture = TransferFixture {};
    auto& ends = fixture.ends;
    auto const ofNone = fixture.wrap(ValueKind::Stream, std::nullopt);
    auto const none = elementsOf(ends.arena, ofNone, fixture.bindings);
    CHECK_FALSE(none.element.has_value());
    CHECK(none.identity == NoElement);
    auto pair = newPair(ends.table, WaitableKind::ReadableStream, ElementType { .arena = &ends.arena });
    auto const index = fixture.give(pair.reader, fixture.from, ElementType { .arena = &ends.arena });
    CHECK(fixture.refusedLift(ofNone, index) == TrapCode::WrongHandleType);
    pair.reader.rekey(fixture.from, index, none);
    auto lifting = fixture.side(fixture.from);
    CHECK(lifting.liftEnd(ends.arena, ofNone, index).has_value());
}

TEST_CASE("Streams.aReleasedTableReusesNoReference")
{
    // Ends made after every end was destroyed are in slots of the same numbers, but of later generations.
    auto ends = EndsFixture {};
    auto const first = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    auto const other = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    ends.table.destroyAll();
    CHECK(ends.table.storageBytes() == 0);
    CHECK(ends.budget->live() == 0);
    auto const second = newPair(ends.table, WaitableKind::ReadableStream, ends.u32());
    CHECK(second.readerRef.slot == first.readerRef.slot);
    for (auto const& pair: { first, other })
    {
        CHECK(ends.table.find(pair.readerRef) == nullptr);
        CHECK(ends.table.find(pair.writerRef) == nullptr);
    }
}
