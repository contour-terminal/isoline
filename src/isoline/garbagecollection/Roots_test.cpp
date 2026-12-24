// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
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
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::binary::AbstractHeapType;
using isoline::garbagecollection::CollectionPacer;
using isoline::garbagecollection::CollectionPollItems;
using isoline::garbagecollection::CollectionStop;
using isoline::garbagecollection::Heap;
using isoline::garbagecollection::HeapOffset;
using isoline::garbagecollection::HostHeapMemory;
using isoline::garbagecollection::ICollectionPoll;
using isoline::garbagecollection::IRootSource;
using isoline::garbagecollection::IRootTracer;
using isoline::garbagecollection::LastRootEncoding;
using isoline::garbagecollection::MinimumHalfBytes;
using isoline::garbagecollection::RootCategory;
using isoline::garbagecollection::RootEncoding;
using isoline::garbagecollection::RootEncodingTable;
using isoline::garbagecollection::RootOrderTable;
using isoline::garbagecollection::RootSourceLink;
using isoline::garbagecollection::RootSourceLinkState;
using isoline::garbagecollection::RootSourceList;
using isoline::garbagecollection::RootSourceRegistration;
using isoline::garbagecollection::RootSources;
using isoline::garbagecollection::RootVisitor;
using isoline::garbagecollection::RootWalk;
using isoline::garbagecollection::Tracing;
using isoline::garbagecollection::TracingTable;
using isoline::garbagecollection::Unregistering;
using isoline::garbagecollection::ValueSpanRoots;
using isoline::runtime::I32;
using isoline::runtime::RawValue;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Value;

namespace
{

/// A reference to the struct at @p offset, in the any hierarchy's view.
[[nodiscard]] Ref structAt(HeapOffset offset) noexcept
{
    return Ref { .kind = RefKind::Struct, .heap = { .kind = AbstractHeapType::Any }, .address = offset };
}

/// The one-word form of @p reference, spelled out here rather than through the codec under test.
[[nodiscard]] uint64_t refWordOf(Ref const& reference) noexcept
{
    return uint64_t { std::to_underlying(reference.kind) }
           | (uint64_t { std::to_underlying(reference.heap.kind) } << 8U)
           | (uint64_t { reference.address } << 32U);
}

/// A code word for a two-word spill: it is shaped like a from-space struct's Ref word, so that a visitor
/// that read it would forward it.
constexpr auto CodeWord = uint64_t { 0x0000'0010'0000'0004 };

/// A table slot's dispatch row word, shaped like a from-space struct's Ref word too: a visitor that read it
/// as a reference would forward it.
constexpr auto RowWord = uint64_t { 0x0000'0020'0000'0004 };

/// A cell of every shape, each holding the reference it was made with.
struct Cells
{
    // The 16-byte-aligned RawValue first: after the 24-byte Value it would need 8 bytes of padding, which
    // MSVC's C4324 reports.
    RawValue raw;
    Value value;
    std::array<uint64_t, 2> slots;
    uint64_t word;
    std::array<uint64_t, 2> twoWords;
    Ref ref;
    std::array<uint64_t, 2> tableSlot; ///< A table slot: the reference's word, then a dispatch row's.

    /// Cells holding @p reference.
    explicit Cells(Ref const& reference):
        raw { isoline::runtime::encodeValue(reference) },
        value { reference },
        slots { raw.words },
        word { refWordOf(reference) },
        twoWords { refWordOf(reference), CodeWord },
        ref { reference },
        tableSlot { refWordOf(reference), RowWord }
    {
    }

    /// The cell of shape @p encoding. A switch, so that a new shape needs a cell here.
    [[nodiscard]] void* of(RootEncoding encoding) noexcept
    {
        switch (encoding)
        {
            case RootEncoding::ValueCell: return &value;
            case RootEncoding::RawValueCell: return &raw;
            case RootEncoding::SlotPair: return slots.data();
            case RootEncoding::ReferenceWord: return &word;
            case RootEncoding::TwoWordReference: return twoWords.data();
            case RootEncoding::RefCell: return &ref;
            case RootEncoding::TableSlot: return tableSlot.data();
        }
        return nullptr;
    }

    /// Whether the cell of shape @p encoding holds exactly what one made with @p reference holds.
    [[nodiscard]] bool holdsExactly(RootEncoding encoding, Ref const& reference) const
    {
        auto const expected = Cells { reference };
        switch (encoding)
        {
            case RootEncoding::ValueCell: return value == expected.value;
            case RootEncoding::RawValueCell: return raw == expected.raw;
            case RootEncoding::SlotPair: return slots == expected.slots;
            case RootEncoding::ReferenceWord: return word == expected.word;
            case RootEncoding::TwoWordReference: return twoWords == expected.twoWords;
            case RootEncoding::RefCell: return ref == expected.ref;
            case RootEncoding::TableSlot: return tableSlot == expected.tableSlot;
        }
        return false;
    }
};

/// The offset of a 16-byte object allocated in @p heap's active half, which grows to have room for it.
[[nodiscard]] HeapOffset allocate(Heap& heap)
{
    REQUIRE(heap.grow(16));
    return *heap.tryBump(16);
}

/// The offset of a 16-byte object in a to-space @p heap starts a collection with.
[[nodiscard]] HeapOffset beginCollection(Heap& heap)
{
    REQUIRE(heap.beginCollection(16));
    return *heap.tryBump(16);
}

/// A poll that counts its calls, and stops the collection at one of them if told which.
class ScriptedPoll final: public ICollectionPoll
{
  public:
    ScriptedPoll() = default;

    /// A poll whose call numbered @p stopAt (from 1) answers Interrupted, and every one before it nothing.
    explicit ScriptedPoll(uint64_t stopAt): _stopAt { stopAt } {}

    [[nodiscard]] std::expected<void, CollectionStop> poll() override
    {
        ++calls;
        if (calls == _stopAt)
            return std::unexpected { CollectionStop::Interrupted };
        return {};
    }

    uint64_t calls = 0; ///< How many polls ran.

  private:
    uint64_t _stopAt = 0; ///< The call that stops, from 1; none when 0.
};

/// A heap in a collection: one object allocated in from-space, and its copy's room in to-space; and the
/// collection's poll and pacer, which never stop it.
struct CollectingHeap
{
    HostHeapMemory memory;
    Heap heap { memory, 4 * MinimumHalfBytes };
    HeapOffset from = allocate(heap);
    HeapOffset to = beginCollection(heap);
    ScriptedPoll poll;
    CollectionPacer pacer { poll };
};

/// A tracer that forwards every from-space offset to one to-space offset, and records what it is handed.
class RecordingTracer final: public IRootTracer
{
  public:
    explicit RecordingTracer(HeapOffset to): _to { to } {}

    [[nodiscard]] HeapOffset forward(HeapOffset offset) noexcept override
    {
        forwarded.push_back(offset);
        return _to;
    }

    void reachException(uint32_t address) noexcept override { exceptions.push_back(address); }

    std::vector<HeapOffset> forwarded; ///< Every offset forward() was handed, in order.
    std::vector<uint32_t> exceptions;  ///< Every exception reached, in order.

  private:
    HeapOffset _to;
};

/// A root source that logs its name when visited, and visits one opaque root.
class NamedSource final: public IRootSource
{
  public:
    NamedSource(std::string name, std::vector<std::string>& log): _name { std::move(name) }, _log { &log } {}

    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override
    {
        _log->push_back(_name);
        return visitor.visitOpaque(1);
    }

  private:
    std::string _name;
    std::vector<std::string>* _log;
};

/// A source whose cells lie in the bytes it was given: what an interpreter frame answers for its slots.
class CellHolder final: public IRootSource
{
  public:
    explicit CellHolder(std::span<std::byte const> cells) noexcept: _cells { cells } {}

    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override { return visitor.visitOpaque(1); }

    [[nodiscard]] bool holdsCellIn(std::span<std::byte const> bytes) const noexcept override
    {
        return !_cells.empty() && _cells.data() >= bytes.data()
               && _cells.data() + _cells.size() <= bytes.data() + bytes.size();
    }

  private:
    std::span<std::byte const> _cells;
};

} // namespace

TEST_CASE("Roots.everyEncodingRoundTrips")
{
    // Each row reads the reference its cell shape holds and writes another in its place, the cell then
    // holding exactly what one made with the other holds: every kind's, a view's and a null's words included.
    auto const references = std::to_array<Ref>({
        structAt(8),
        Ref { .kind = RefKind::Array, .heap = { .kind = AbstractHeapType::Extern }, .address = 0x8000'0010 },
        Ref { .kind = RefKind::I31, .heap = { .kind = AbstractHeapType::Any }, .address = 0x7FFF'FFFF },
        Ref { .kind = RefKind::Exn, .heap = { .kind = AbstractHeapType::Exn }, .address = 3 },
        Ref { .kind = RefKind::Func, .heap = { .kind = AbstractHeapType::Func }, .address = 0xFFFF'FFFF },
        isoline::runtime::nullReference({ .kind = AbstractHeapType::Any }),
    });
    auto rows = std::size_t { 0 };
    for (auto const& row: RootEncodingTable)
    {
        ++rows;
        for (auto const& first: references)
        {
            for (auto const& second: references)
            {
                auto cells = Cells { first };
                CHECK(row.read(cells.of(row.encoding)) == first);
                row.write(cells.of(row.encoding), second);
                CHECK(cells.holdsExactly(row.encoding, second));
                CHECK(row.read(cells.of(row.encoding)) == second);
            }
        }
    }
    CHECK(rows == std::to_underlying(LastRootEncoding) + std::size_t { 1 });

    // A value cell that holds a number holds no reference: it reads as a null, and nothing traces it.
    auto number = Value { I32 { 7 } };
    auto const read = RootEncodingTable[std::to_underlying(RootEncoding::ValueCell)].read(&number);
    CHECK(read.kind == RefKind::Null);
    CHECK(TracingTable[std::to_underlying(read.kind)].tracing == Tracing::None);
}

TEST_CASE("Roots.twoWordReferenceForwardsOnlyTheHeapWord")
{
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };
    // In the externalized view, which the forwarding keeps: only the address changes.
    auto const from =
        Ref { .kind = RefKind::Struct, .heap = { .kind = AbstractHeapType::Extern }, .address = 0 };
    auto spill =
        std::array<uint64_t, 2> { refWordOf(Ref { from.kind, from.heap, collecting.from }), CodeWord };

    CHECK(visitor.visit(RootEncoding::TwoWordReference, spill.data()) == RootWalk::Continue);

    CHECK(tracer.forwarded == std::vector<HeapOffset> { collecting.from });
    CHECK(spill[0] == refWordOf(Ref { from.kind, from.heap, collecting.to }));
    CHECK(spill[1] == CodeWord);
    CHECK(visitor.logicalRoots() == 1);
}

TEST_CASE("Roots.visitCountsEveryLogicalRoot")
{
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };

    // One cell reported twice, as a Local operand and its local's slot are: counted twice, forwarded once,
    // since the second visit finds a to-space offset in it (D18).
    auto cell = Value { structAt(collecting.from) };
    CHECK(visitor.visit(RootEncoding::ValueCell, &cell) == RootWalk::Continue);
    CHECK(visitor.visit(RootEncoding::ValueCell, &cell) == RootWalk::Continue);
    CHECK(visitor.logicalRoots() == 2);
    CHECK(tracer.forwarded == std::vector<HeapOffset> { collecting.from });
    CHECK(cell == Value { structAt(collecting.to) });

    // Roots that refer to nothing that moves count all the same: a number, a null, a function, an i31 whose
    // payload looks like a from-space offset, and opaque ones. An exception is reached, never forwarded.
    auto number = Value { I32 { static_cast<uint32_t>(collecting.from) } };
    auto null =
        isoline::runtime::encodeValue(isoline::runtime::nullReference({ .kind = AbstractHeapType::Any }));
    auto function =
        refWordOf(Ref { .kind = RefKind::Func, .heap = { .kind = AbstractHeapType::Func }, .address = 8 });
    auto small =
        Value { Ref { .kind = RefKind::I31, .heap = { .kind = AbstractHeapType::Any }, .address = 8 } };
    auto exception = std::array<uint64_t, 2> {
        isoline::runtime::encodeValue(
            Ref { .kind = RefKind::Exn, .heap = { .kind = AbstractHeapType::Exn }, .address = 5 })
            .words
    };
    auto const before = std::tuple { number, null, function, small, exception };
    CHECK(visitor.visit(RootEncoding::ValueCell, &number) == RootWalk::Continue);
    CHECK(visitor.visit(RootEncoding::RawValueCell, &null) == RootWalk::Continue);
    CHECK(visitor.visit(RootEncoding::ReferenceWord, &function) == RootWalk::Continue);
    CHECK(visitor.visit(RootEncoding::ValueCell, &small) == RootWalk::Continue);
    CHECK(visitor.visit(RootEncoding::SlotPair, exception.data()) == RootWalk::Continue);
    CHECK(visitor.visitOpaque(3) == RootWalk::Continue);
    CHECK(visitor.logicalRoots() == 2 + 5 + 3);
    CHECK(tracer.forwarded.size() == 1);
    CHECK(tracer.exceptions == std::vector<uint32_t> { 5 });
    // Compared outside the assertion: Clang with libstdc++ 14 instantiates tuple_size on Catch's decomposer.
    auto const unchanged = std::tuple { number, null, function, small, exception } == before;
    CHECK(unchanged);

    // A span of pending values is one ValueCell root per value, its references forwarded in place.
    auto pending = std::to_array<Value>({ I32 { 1 }, structAt(collecting.from), structAt(collecting.to) });
    auto pendingRoots = ValueSpanRoots { pending };
    CHECK(pendingRoots.visitRoots(visitor) == RootWalk::Continue);
    CHECK(visitor.logicalRoots() == 10 + 3);
    CHECK(tracer.forwarded == std::vector<HeapOffset> { collecting.from, collecting.from });
    CHECK(pending[1] == Value { structAt(collecting.to) });
}

TEST_CASE("Roots.orderIsStoreThenRegistrationsThenHost")
{
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto log = std::vector<std::string> {};
    auto store = NamedSource { "store", log };
    auto host = NamedSource { "host", log };
    auto pending = NamedSource { "pending", log };
    auto registered = std::array<NamedSource, 4> {
        NamedSource { "first", log },
        NamedSource { "second", log },
        NamedSource { "third", log },
        NamedSource { "fourth", log },
    };
    auto list = RootSourceList {};
    auto const sources =
        RootSources { .store = store, .registrations = list, .host = host, .pending = pending };
    auto const visitAll = [&] {
        log.clear();
        auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };
        CHECK(isoline::garbagecollection::visitRoots(sources, visitor) == RootWalk::Continue);
        return visitor.logicalRoots();
    };

    // Registrations in registration order, whichever ends first; the categories in RootOrderTable's.
    auto registrations = std::array<std::optional<RootSourceRegistration>, 4> {};
    for (auto const index: { 0U, 1U, 2U, 3U })
        registrations.at(index).emplace(list, registered.at(index));
    CHECK(visitAll() == 7);
    CHECK(log
          == std::vector<std::string> { "store", "first", "second", "third", "fourth", "host", "pending" });

    registrations[1].reset(); // A middle one.
    registrations[0].reset(); // The first.
    CHECK(visitAll() == 5);
    CHECK(log == std::vector<std::string> { "store", "third", "fourth", "host", "pending" });

    registrations[3].reset(); // The last.
    registrations[0].emplace(list, registered[0]);
    CHECK(visitAll() == 5);
    CHECK(log == std::vector<std::string> { "store", "third", "first", "host", "pending" });

    registrations[2].reset();
    registrations[0].reset(); // The only one.
    CHECK(visitAll() == 3);
    CHECK(log == std::vector<std::string> { "store", "host", "pending" });

    // The table names the order, a category per row.
    auto names = std::vector<std::string_view> {};
    for (auto const& row: RootOrderTable)
        names.push_back(row.name);
    CHECK(names == std::vector<std::string_view> { "store", "registrations", "host", "pending" });
    CHECK(RootOrderTable.back().category == RootCategory::Pending);
}

TEST_CASE("Roots.leadIsVisitedBeforeTheRegistrationsMadeWhileItIsLinked")
{
    // The typed lane's registration (RootSourceList::linkAlone()): one store links it, it counts as a
    // registration, and the walk reaches it before every registration made while it is linked.
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto log = std::vector<std::string> {};
    auto lead = NamedSource { "lead", log };
    auto nested = NamedSource { "nested", log };
    auto list = RootSourceList {};
    auto const visitAll = [&] {
        log.clear();
        auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };
        CHECK(list.visitRoots(visitor) == RootWalk::Continue);
        return visitor.logicalRoots();
    };

    CHECK(list.empty());
    CHECK(list.emptyButForTheLead());
    CHECK(visitAll() == 0);

    list.linkAlone(lead);
    CHECK_FALSE(list.empty());
    CHECK(list.emptyButForTheLead()); // the lead alone: what the typed lane's admission reads
    CHECK(list.size() == 1);
    CHECK(visitAll() == 1);
    CHECK(log == std::vector<std::string> { "lead" });
    {
        auto const nestedRegistration = RootSourceRegistration { list, nested };
        CHECK(list.size() == 2);
        CHECK_FALSE(list.emptyButForTheLead());
        CHECK(visitAll() == 2);
        CHECK(log == std::vector<std::string> { "lead", "nested" });
    }
    CHECK(list.size() == 1);

    list.unlinkAlone(lead);
    CHECK(list.empty());
    CHECK(list.emptyButForTheLead());
    CHECK(visitAll() == 0);
    CHECK(log.empty());
}

TEST_CASE("Roots.everyTracingRowExercised")
{
    // Each kind traced as its row says, through a visitor: an object forwarded, an exception reached, the
    // rest left.
    for (auto const& row: TracingTable)
    {
        auto collecting = CollectingHeap {};
        auto tracer = RecordingTracer { collecting.to };
        auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };
        auto cell = Value { Ref {
            .kind = row.kind, .heap = { .kind = AbstractHeapType::Any }, .address = collecting.from } };
        CHECK(visitor.visit(RootEncoding::ValueCell, &cell) == RootWalk::Continue);
        CHECK(tracer.forwarded.size() == (row.tracing == Tracing::Object ? 1U : 0U));
        CHECK(tracer.exceptions.size() == (row.tracing == Tracing::Exception ? 1U : 0U));
    }
}

TEST_CASE("Roots.everyRootKindIsPolled")
{
    // A million cells that reach no object, each kind of them: i31s, nulls, numbers and to-space offsets,
    // and as many opaque roots. None reaches the tracer, yet each counts at the pacer, so a poll follows
    // every CollectionPollItems of them, before the next one; none precedes the first (D7).
    constexpr auto Cells = std::size_t { 1'000'000 };
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };
    auto table = std::vector<Value>(Cells);
    for (auto const index: std::views::iota(std::size_t { 0 }, Cells))
    {
        switch (index % 4)
        {
            case 0:
                table[index] =
                    Ref { .kind = RefKind::I31, .heap = { .kind = AbstractHeapType::Any }, .address = 8 };
                break;
            case 1: table[index] = isoline::runtime::nullReference({ .kind = AbstractHeapType::Any }); break;
            case 2: table[index] = I32 { 8 }; break;
            default: table[index] = structAt(collecting.to); break;
        }
    }
    auto roots = ValueSpanRoots { table };

    CHECK(roots.visitRoots(visitor) == RootWalk::Continue);
    CHECK(collecting.poll.calls == 244); // (Cells - 1) / CollectionPollItems
    CHECK(visitor.visitOpaque(Cells) == RootWalk::Continue);
    CHECK(collecting.poll.calls == 488); // ((2 * Cells) - 1) / CollectionPollItems
    CHECK(visitor.logicalRoots() == 2 * Cells);
    CHECK(collecting.pacer.units() == 2 * Cells);
    CHECK(tracer.forwarded.empty());
    CHECK(tracer.exceptions.empty());
}

TEST_CASE("Roots.stopMidWalkEndsTheWalk")
{
    // The first poll stops the collection: it precedes the root at index CollectionPollItems, which a span
    // of more objects than that holds. That root and every later one are left as they were, uncounted; the
    // span answers Stop, and no source after it is visited.
    constexpr auto Values = CollectionPollItems + 10;
    auto collecting = CollectingHeap {};
    auto poll = ScriptedPoll { 1 };
    auto pacer = CollectionPacer { poll };
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, pacer };
    auto values = std::vector<Value>(Values, Value { structAt(collecting.from) });
    auto span = ValueSpanRoots { values };
    auto log = std::vector<std::string> {};
    auto store = NamedSource { "store", log };
    auto host = NamedSource { "host", log };
    auto pending = NamedSource { "pending", log };
    auto list = RootSourceList {};
    auto const registration = RootSourceRegistration { list, span };
    auto const sources =
        RootSources { .store = store, .registrations = list, .host = host, .pending = pending };

    CHECK(isoline::garbagecollection::visitRoots(sources, visitor) == RootWalk::Stop);
    CHECK(log == std::vector<std::string> { "store" });
    CHECK(poll.calls == 1);
    CHECK(pacer.stop() == CollectionStop::Interrupted);
    CHECK(pacer.units() == CollectionPollItems);
    CHECK(visitor.logicalRoots() == CollectionPollItems);
    CHECK(tracer.forwarded.size() == CollectionPollItems - 1);
    CHECK(values[CollectionPollItems - 2] == Value { structAt(collecting.to) });
    for (auto const& value: std::span(values).subspan(CollectionPollItems - 1))
        CHECK(value == Value { structAt(collecting.from) });

    // A stopped walk stays stopped: a later visit polls no more, counts nothing and leaves its cell.
    auto cell = Value { structAt(collecting.from) };
    CHECK(visitor.visit(RootEncoding::ValueCell, &cell) == RootWalk::Stop);
    CHECK(visitor.visitOpaque(CollectionPollItems) == RootWalk::Stop);
    CHECK(cell == Value { structAt(collecting.from) });
    CHECK(poll.calls == 1);
    CHECK(visitor.logicalRoots() == CollectionPollItems);
}

TEST_CASE("Roots.stopInsideOpaqueRootsCountsThoseBefore")
{
    // Opaque roots poll as visits do: a range that spans three poll positions polls at each, and a stop at
    // the second counts the roots before its position only.
    auto collecting = CollectingHeap {};
    auto poll = ScriptedPoll { 2 };
    auto pacer = CollectionPacer { poll };
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, pacer };

    CHECK(visitor.visitOpaque(5) == RootWalk::Continue); // Before the first position: no poll.
    CHECK(poll.calls == 0);
    CHECK(visitor.visitOpaque(3 * CollectionPollItems) == RootWalk::Stop); // Polls at 4096, stops at 8192.
    CHECK(poll.calls == 2);
    CHECK(visitor.logicalRoots() == 2 * CollectionPollItems);
    CHECK(pacer.units() == 2 * CollectionPollItems);
}

TEST_CASE("Roots.resumedVisitorPassesWhatItVisitedBefore")
{
    // A visitor resuming a walk that visited 5 logical roots before: two exceptions, an opaque run of 2 and
    // the first of a run of 4 are passed, neither charged nor reached again; the rest are new work.
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer, 5 };
    auto cell = Value { structAt(collecting.from) };

    CHECK(visitor.visitException(1) == RootWalk::Continue);
    CHECK(visitor.visitException(2) == RootWalk::Continue);
    CHECK(visitor.visitOpaque(2) == RootWalk::Continue);
    CHECK(collecting.pacer.units() == 0);
    CHECK(visitor.visitOpaque(4) == RootWalk::Continue);
    CHECK(collecting.pacer.units() == 3);
    CHECK(visitor.visitException(3) == RootWalk::Continue);
    CHECK(visitor.visit(RootEncoding::ValueCell, &cell) == RootWalk::Continue);

    CHECK(tracer.exceptions == std::vector<uint32_t> { 3 });
    CHECK(cell == Value { structAt(collecting.to) });
    CHECK(collecting.pacer.units() == 5);
    CHECK(visitor.logicalRoots() == 10);
}

TEST_CASE("Roots.freshPacerAdvancesBeforeItsFirstPoll")
{
    // A resumed collection builds a fresh pacer (D7). Were it to poll before its first unit, an interrupt
    // arriving faster than slices start would pause every slice at unit 0, and the collection would never
    // finish. Each slice instead advances CollectionPollItems units before it polls, so it terminates: a
    // poll that stops at once still lets that many through, whether counted one by one or all at once.
    auto poll = ScriptedPoll { 1 };
    auto pacer = CollectionPacer { poll };
    auto advanced = uint64_t { 0 };
    while (pacer.advance(1))
        ++advanced;
    CHECK(advanced == CollectionPollItems);
    CHECK(pacer.units() == CollectionPollItems);
    CHECK(poll.calls == 1);
    CHECK(pacer.stop() == CollectionStop::Interrupted);

    auto bulkPoll = ScriptedPoll { 1 };
    auto bulk = CollectionPacer { bulkPoll };
    CHECK(bulk.advance(0).has_value()); // An empty count polls nowhere.
    CHECK(bulk.advance(CollectionPollItems).has_value());
    CHECK(bulkPoll.calls == 0);
    CHECK(bulk.advance(10 * CollectionPollItems) == std::unexpected { CollectionStop::Interrupted });
    CHECK(bulk.units() == CollectionPollItems);
    CHECK(bulkPoll.calls == 1);
}

TEST_CASE("Roots.leadOutlivesItsList")
{
    // A typed lane's roots are the lead for each of its calls alone, and need no registration to end: once
    // unlinked, the list may end first, so an executor may outlive the store it served (the differential
    // harness's order).
    auto log = std::vector<std::string> {};
    auto source = NamedSource { "source", log };
    auto list = std::make_unique<RootSourceList>();
    CHECK(list->empty());
    list->linkAlone(source);
    CHECK(list->holdsAlone(source));
    list->unlinkAlone(source);
    CHECK(list->empty());
    list.reset();
    CHECK(log.empty());
}

TEST_CASE("Roots.linkIsRegisteredLastForEachRunAndInOrderAmongRegistrations")
{
    // The re-entry lane's root slots (execution::LaneRootSlot): made once, unlinked, then linked last as each
    // call begins and unlinked as it ends, in the order a registration made and ended with each call keeps.
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto log = std::vector<std::string> {};
    auto outer = NamedSource { "outer", log };
    auto slot = NamedSource { "slot", log };
    auto inner = NamedSource { "inner", log };
    auto list = RootSourceList {};
    auto const visitAll = [&] {
        log.clear();
        auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };
        CHECK(list.visitRoots(visitor) == RootWalk::Continue);
        return visitor.logicalRoots();
    };

    auto link = RootSourceLink { slot };
    CHECK(link.state() == RootSourceLinkState::Unlinked);
    CHECK(list.empty());

    // Alone: its own list's first and last.
    link.link(list);
    CHECK(link.state() == RootSourceLinkState::Linked);
    CHECK(list.size() == 1);
    CHECK(visitAll() == 1);
    CHECK(log == std::vector<std::string> { "slot" });
    link.unlink(list);
    CHECK(link.state() == RootSourceLinkState::Unlinked);
    CHECK(list.empty());

    // After a registration, before one made while it is linked; linked again, each run, in the same place.
    {
        auto const outerRegistration = RootSourceRegistration { list, outer };
        for ([[maybe_unused]] auto const run: std::views::iota(0, 3))
        {
            link.link(list);
            {
                auto const innerRegistration = RootSourceRegistration { list, inner };
                CHECK(list.size() == 3);
                CHECK(visitAll() == 3);
                CHECK(log == std::vector<std::string> { "outer", "slot", "inner" });
            }
            CHECK(visitAll() == 2);
            CHECK(log == std::vector<std::string> { "outer", "slot" });
            link.unlink(list);
            CHECK(visitAll() == 1);
            CHECK(log == std::vector<std::string> { "outer" });
        }
    }
    CHECK(list.empty());

    // Not the tail while no collection is paused: another stack's registration, made while it was linked,
    // stays when it ends first (P12 item 13).
    auto other = std::optional<RootSourceRegistration> {};
    link.link(list);
    other.emplace(list, inner);
    link.unlink(list);
    CHECK(visitAll() == 1);
    CHECK(log == std::vector<std::string> { "inner" });
    other.reset();
    CHECK(list.empty());
}

TEST_CASE("Roots.linkAndRegistrationEndInAnyOrderBetweenEachOther")
{
    // A link and a registration share the list's nodes: either may be first, last or between, and each ends
    // with its neighbours joined.
    auto log = std::vector<std::string> {};
    auto first = NamedSource { "first", log };
    auto second = NamedSource { "second", log };
    auto third = NamedSource { "third", log };
    auto list = RootSourceList {};
    auto link = RootSourceLink { second };
    auto earlier = std::optional<RootSourceRegistration> {};
    auto later = std::optional<RootSourceRegistration> {};
    earlier.emplace(list, first);
    link.link(list);
    later.emplace(list, third);
    CHECK(list.size() == 3);
    earlier.reset(); // the first, before the link
    CHECK(list.size() == 2);
    link.unlink(list); // now the first, before a registration
    CHECK(list.size() == 1);
    link.link(list); // last again, after it
    later.reset();   // the first, before the link
    CHECK(list.size() == 1);
    link.unlink(list); // alone
    CHECK(list.empty());
}

TEST_CASE("Contract.Roots.linkEndsUnlinked", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto log = std::vector<std::string> {};
    auto source = NamedSource { "source", log };
    auto list = RootSourceList {};
    {
        auto link = RootSourceLink { source };
        link.link(list);
    }
    FAIL("SURVIVED: a root source link destroyed while linked");
}

TEST_CASE("Contract.Roots.onlyTheTailLinkEndsWhileACollectionIsPaused", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto log = std::vector<std::string> {};
    auto first = NamedSource { "first", log };
    auto second = NamedSource { "second", log };
    auto list = RootSourceList {};
    auto link = RootSourceLink { first };
    link.link(list);
    auto later = std::optional<RootSourceRegistration> {};
    later.emplace(list, second);
    list.setUnregistering(Unregistering::TailOnly);
    link.unlink(list);
    FAIL("SURVIVED: a link unlinked before a later registration while a collection is paused");
}

TEST_CASE("Contract.Roots.visitedCellHoldsAReference", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto collecting = CollectingHeap {};
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, collecting.pacer };
    // A raw cell whose kind byte names no RefKind: what a cell holding a number, or garbage, reads as.
    auto cell = std::array<uint64_t, 2> { 0xFF, collecting.from };
    std::ignore = visitor.visit(RootEncoding::RawValueCell, cell.data());
    FAIL("SURVIVED: a root cell whose kind byte names no reference kind");
}

TEST_CASE("Contract.Roots.referenceWordHasNoTypeIndex", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto word = uint64_t { 0 };
    RootEncodingTable[std::to_underlying(RootEncoding::ReferenceWord)].write(
        &word, Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeapType::Concrete, .typeIndex = 1 } });
    FAIL("SURVIVED: a type index written into a Ref word, which has no room for it");
}

TEST_CASE("Contract.Roots.listOutlivesItsRegistrations", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto log = std::vector<std::string> {};
    auto source = NamedSource { "source", log };
    auto list = std::make_unique<RootSourceList>();
    auto registration = std::optional<RootSourceRegistration> {};
    registration.emplace(*list, source);
    list.reset();
    FAIL("SURVIVED: a root source list destroyed under a live registration");
}

TEST_CASE("Roots.onlyTheTailEndsWhileACollectionIsPaused")
{
    // A paused walk resumes by count (RootVisitor::pass()), so while a collection is paused only the latest
    // registration ends, as an unwound frame's does; any may once none is paused.
    auto log = std::vector<std::string> {};
    auto first = NamedSource { "first", log };
    auto second = NamedSource { "second", log };
    auto list = RootSourceList {};
    auto earlier = std::optional<RootSourceRegistration> {};
    auto later = std::optional<RootSourceRegistration> {};
    earlier.emplace(list, first);
    later.emplace(list, second);
    list.setUnregistering(Unregistering::TailOnly);
    later.reset();
    later.emplace(list, second);
    list.setUnregistering(Unregistering::Any);
    earlier.reset();
    CHECK(list.size() == 1);
    later.reset();
    CHECK(list.empty());
}

TEST_CASE("Contract.Roots.onlyTheTailEndsWhileACollectionIsPaused", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    auto log = std::vector<std::string> {};
    auto first = NamedSource { "first", log };
    auto second = NamedSource { "second", log };
    auto list = RootSourceList {};
    auto earlier = std::optional<RootSourceRegistration> {};
    auto later = std::optional<RootSourceRegistration> {};
    earlier.emplace(list, first);
    later.emplace(list, second);
    list.setUnregistering(Unregistering::TailOnly);
    earlier.reset();
    FAIL("SURVIVED: a registration ended before a later one while a collection is paused");
}

TEST_CASE("Roots.leadStopsTheWalkAndAnswersForItsCells")
{
    // The typed lane's lead registration is a source like any other: its Stop ends the list's walk before
    // the registrations after it, and the list holds a cell within some bytes once the lead or a later
    // registration does. A source that says nothing of its cells holds none.
    auto collecting = CollectingHeap {};
    auto poll = ScriptedPoll { 1 };
    auto pacer = CollectionPacer { poll };
    auto tracer = RecordingTracer { collecting.to };
    auto visitor = RootVisitor { collecting.heap, tracer, pacer };
    auto values = std::vector<Value>(CollectionPollItems + 10, Value { structAt(collecting.from) });
    auto span = ValueSpanRoots { values };
    auto log = std::vector<std::string> {};
    auto later = NamedSource { "later", log };
    auto list = RootSourceList {};
    list.linkAlone(span);
    {
        auto const registration = RootSourceRegistration { list, later };
        CHECK(list.visitRoots(visitor) == RootWalk::Stop);
        CHECK(log.empty());
    }
    list.unlinkAlone(span);

    auto const bytes = std::array<std::byte, 8> {};
    CHECK_FALSE(later.holdsCellIn(bytes));
    auto holding = CellHolder { bytes };
    auto other = CellHolder { std::span<std::byte const> {} };
    list.linkAlone(holding);
    CHECK(list.holdsCellIn(bytes));
    CHECK(list.holdsAlone(holding));
    list.unlinkAlone(holding);
    list.linkAlone(other);
    CHECK_FALSE(list.holdsCellIn(bytes));
    CHECK_FALSE(list.holdsAlone(holding));
    {
        auto const after = RootSourceRegistration { list, later };
        CHECK_FALSE(list.holdsAlone(other));
    }
    list.unlinkAlone(other);
    {
        auto const only = RootSourceRegistration { list, later };
        CHECK_FALSE(list.empty());
    }
    {
        auto const first = RootSourceRegistration { list, other };
        auto const second = RootSourceRegistration { list, holding };
        CHECK(list.holdsCellIn(bytes));
    }
    {
        auto const only = RootSourceRegistration { list, other };
        CHECK_FALSE(list.holdsCellIn(bytes));
    }
}

TEST_CASE("Roots.valueSpanHoldsTheCellsItSpans")
{
    // A span of values holds a cell within some bytes when the two overlap, as addresses: not bytes wholly
    // before or after it; an empty span, or no bytes, never does.
    auto values = std::vector<Value>(8, Value { isoline::runtime::I32 {} });
    auto const middle = std::span { values }.subspan(2, 4);
    auto const span = ValueSpanRoots { middle };
    auto const all = std::as_bytes(std::span { values });
    auto const valueBytes = sizeof(Value);
    CHECK(span.holdsCellIn(all));
    CHECK(span.holdsCellIn(all.subspan(3 * valueBytes, valueBytes)));
    CHECK_FALSE(span.holdsCellIn(all.first(2 * valueBytes)));
    CHECK_FALSE(span.holdsCellIn(all.last(2 * valueBytes)));
    CHECK_FALSE(span.holdsCellIn({}));
    auto const empty = ValueSpanRoots { std::span<Value> {} };
    CHECK_FALSE(empty.holdsCellIn(all));
}
