// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Heap.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>

namespace isoline::garbagecollection
{

/// The shape of a cell a root source reports: how a reference is read from it and written back in place.
/// Every shape but ValueCell holds a reference, never a number: a cell's words are read as one, whose kind
/// must be a RefKind (RootVisitor::visit() checks it).
enum class RootEncoding : uint8_t
{
    ValueCell,        ///< A runtime::Value; one that holds no reference is counted and left.
    RawValueCell,     ///< A runtime::RawValue: the tag word, then the address word (runtime::encodeWords()).
    SlotPair,         ///< Two interpreter slots, as a RawValue's words: the tag word, then the address.
    ReferenceWord,    ///< One 64-bit word, P5's Ref word (runtime::referenceWord()).
    TwoWordReference, ///< P5b's two-word spill form: the Ref word, then a code word that is never read.
    RefCell,          ///< A runtime::Ref: an element segment's item.
    /// A table's slot (runtime::RefSlot): the reference's one word first, then its function's dispatch row,
    /// which only a function's reference has and which a collection, moving no function, never writes.
    TableSlot,
};

/// The last RootEncoding enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRootEncoding = RootEncoding::TableSlot;

/// One row of RootEncodingTable: a cell shape and how a reference is read from it and written into it.
struct RootEncodingRow
{
    RootEncoding encoding; ///< The shape; equal to the row's index.
    /// The reference @p cell holds; a null one when it holds no reference (a ValueCell's number).
    runtime::Ref (*read)(void const* cell) noexcept;
    /// Writes @p reference into @p cell, in place, leaving whatever else the cell holds as it is. A
    /// ReferenceWord's form has no type index: @p reference must name none (checked).
    void (*write)(void* cell, runtime::Ref const& reference) noexcept;
};

namespace detail
{
    [[nodiscard]] runtime::Ref readValueCell(void const* cell) noexcept;
    void writeValueCell(void* cell, runtime::Ref const& reference) noexcept;
    [[nodiscard]] runtime::Ref readWordPair(void const* cell) noexcept;
    void writeWordPair(void* cell, runtime::Ref const& reference) noexcept;
    /// A reference word's codec, inline: a collection reads and writes every reference field of every object
    /// it scans through it.
    [[nodiscard]] inline runtime::Ref readReferenceWord(void const* cell) noexcept
    {
        auto word = uint64_t { 0 };
        std::memcpy(&word, cell, sizeof(word));
        return runtime::referenceOfWord(word);
    }

    inline void writeReferenceWord(void* cell, runtime::Ref const& reference) noexcept
    {
        Require(reference.heap.typeIndex == 0);
        auto const word = runtime::referenceWord(reference);
        std::memcpy(cell, &word, sizeof(word));
    }

    [[nodiscard]] runtime::Ref readRefCell(void const* cell) noexcept;
    void writeRefCell(void* cell, runtime::Ref const& reference) noexcept;
} // namespace detail

/// Every cell shape, one row each, in RootEncoding order. A RawValue and a slot pair hold the same two words,
/// and a two-word spill and a table slot begin with the one Ref word, so they share their codecs; each is a
/// row of its own, since a root source names the shape it has, not the codec.
inline constexpr auto RootEncodingTable = std::to_array<RootEncodingRow>({
    { .encoding = RootEncoding::ValueCell, .read = detail::readValueCell, .write = detail::writeValueCell },
    { .encoding = RootEncoding::RawValueCell, .read = detail::readWordPair, .write = detail::writeWordPair },
    { .encoding = RootEncoding::SlotPair, .read = detail::readWordPair, .write = detail::writeWordPair },
    { .encoding = RootEncoding::ReferenceWord,
      .read = detail::readReferenceWord,
      .write = detail::writeReferenceWord },
    { .encoding = RootEncoding::TwoWordReference,
      .read = detail::readReferenceWord,
      .write = detail::writeReferenceWord },
    { .encoding = RootEncoding::RefCell, .read = detail::readRefCell, .write = detail::writeRefCell },
    { .encoding = RootEncoding::TableSlot,
      .read = detail::readReferenceWord,
      .write = detail::writeReferenceWord },
});

static_assert(meta::firstMisplacedRow<LastRootEncoding>(RootEncodingTable, &RootEncodingRow::encoding)
                  == meta::NoMisplacedRow,
              "RootEncodingTable must hold one row per RootEncoding, at the index of its enumerator");

/// What a collection does with a reference of some kind that a root holds.
enum class Tracing : uint8_t
{
    None,   ///< Nothing: it refers to no object (a null, an i31), or to one that never moves nor dies here.
    Object, ///< Forwards it: a GC object, which moves to to-space.
    Exception, ///< Reaches it: an exception, which never moves (D8) but keeps what its payload refers to.
};

/// The last Tracing enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastTracing = Tracing::Exception;

/// One row of TracingTable: a reference kind and what a collection does with it.
struct TracingRow
{
    runtime::RefKind kind; ///< The reference kind; equal to the row's index.
    Tracing tracing;       ///< What a collection does with a reference of it.
};

/// Every reference kind, one row each, in RefKind order. A function lives as long as its store and a host
/// object is the embedder's, so neither is traced.
inline constexpr auto TracingTable = std::to_array<TracingRow>({
    { .kind = runtime::RefKind::Null, .tracing = Tracing::None },
    { .kind = runtime::RefKind::Func, .tracing = Tracing::None },
    { .kind = runtime::RefKind::Extern, .tracing = Tracing::None },
    { .kind = runtime::RefKind::Exn, .tracing = Tracing::Exception },
    { .kind = runtime::RefKind::Struct, .tracing = Tracing::Object },
    { .kind = runtime::RefKind::Array, .tracing = Tracing::Object },
    { .kind = runtime::RefKind::I31, .tracing = Tracing::None },
});

static_assert(meta::firstMisplacedRow<runtime::LastRefKind>(TracingTable, &TracingRow::kind)
                  == meta::NoMisplacedRow,
              "TracingTable must hold one row per RefKind, at the index of its enumerator");

/// The collector's side of a RootVisitor: what it does with each object and exception a root reaches.
class IRootTracer
{
  public:
    virtual ~IRootTracer();

    /// The to-space offset of the object at from-space offset @p offset, copied there first if it is not yet.
    /// @param offset A from-space object's offset.
    /// @return Its to-space offset.
    [[nodiscard]] virtual HeapOffset forward(HeapOffset offset) noexcept = 0;

    /// Reaches the exception at @p address: it, and what its payload refers to, survive the collection.
    /// @param address The exception's store address (runtime::ExnAddr).
    virtual void reachException(uint32_t address) = 0;
};

/// Traces the reference in @p cell by its kind (TracingTable), uncounted: an object's cell is forwarded only
/// if it holds a from-space offset (D18), and rewritten in place; an exception is reached. What a visit does
/// once it counted its root, and what a collection does with each reference field of an object it scans.
///
/// Precondition (checked): the reference's kind is a RefKind, as it is in a cell that holds a reference.
/// @param heap The heap being collected.
/// @param tracer The collector's side.
/// @param encoding The cell's shape.
/// @param cell The cell; written in place when its object moves.
void traceCell(Heap const& heap, IRootTracer& tracer, RootEncoding encoding, void* cell);

/// traceCell() through a tracer whose type is known here: a collector that passes its own final tracer has
/// its forward() called directly, and inlined with the codec of a constant @p encoding, where traceCell()
/// dispatches both. What a collector's scan of an object does with each of its reference fields.
///
/// Precondition (checked): the reference's kind is a RefKind, as it is in a cell that holds a reference.
/// @param heap The heap being collected.
/// @param tracer The collector's side.
/// @param encoding The cell's shape.
/// @param cell The cell; written in place when its object moves.
template <std::derived_from<IRootTracer> TracerType>
void traceCellWith(Heap const& heap, TracerType& tracer, RootEncoding encoding, void* cell)
{
    auto const& row = RootEncodingTable[std::to_underlying(encoding)];
    auto reference = row.read(cell);
    // A cell that holds no reference, or a corrupt one, would index past TracingTable.
    Require(reference.kind <= runtime::LastRefKind);
    // Tests rather than a switch, whose hidden default no kind takes: the assert names the cases instead. It
    // counts the enumerators up to LastTracing, so a new one fails here once LastTracing names it, as its
    // declaration asks of whoever appends one.
    static_assert(std::to_underlying(LastTracing) == 2,
                  "traceCellWith() traces None, Object and Exception: no other");
    auto const tracing = TracingTable[std::to_underlying(reference.kind)].tracing;
    if (tracing == Tracing::Exception)
        tracer.reachException(reference.address);
    // One compare decides an object's (D18): a cell already forwarded holds a to-space offset and is left.
    else if (tracing == Tracing::Object && !heap.isInToSpace(reference.address))
    {
        reference.address = tracer.forward(reference.address);
        row.write(cell, reference);
    }
}

/// Whether a walk of the roots goes on: what a visit tells the source that made it.
enum class RootWalk : uint8_t
{
    Continue, ///< It goes on: the source reports its next root.
    Stop,     ///< A poll stopped the collection (D7): the source reports no more roots and returns.
};

/// Visits the roots of one collection: counts every logical root and updates each physical cell once (D18).
///
/// A cell may be reported more than once in a collection: a fast-interpreter Local operand is its local's
/// slot, and a spill slot can back two operands. Every visit counts one unit, so a collection's poll
/// positions follow the logical root set; a cell is forwarded only while it holds a from-space offset, so its
/// object moves and the cell is written once.
///
/// A walk a collection resumes (D7) passes the roots an earlier slice visited: they are counted here, left
/// untouched and not counted at the pacer, so the slice's polls follow work no slice did before.
///
/// Every root counts at its pacer, whatever it holds: an i31, a null, an opaque one and a to-space offset
/// poll as an object does, so a huge table of them cannot run unpolled. A poll that stops the collection
/// ends the walk: that root and every later one are left untouched and uncounted, and each visit answers
/// RootWalk::Stop, which the source returns on.
class RootVisitor
{
  public:
    /// A visitor for a collection of @p heap that hands what roots reach to @p tracer and counts them at
    /// @p pacer.
    ///
    /// @p heap may be in either phase: Collecting, so that to-space is known, or Allocating, for a
    /// collection that moves nothing (the null collector's): every object is in the active half then, so
    /// none is forwarded.
    /// @param heap The heap being collected; it outlives the visitor.
    /// @param tracer The collector's side; it outlives the visitor.
    /// @param pacer The collection's pacer, which polls (D7); it outlives the visitor.
    RootVisitor(Heap const& heap, IRootTracer& tracer, CollectionPacer& pacer) noexcept;

    /// A visitor that resumes a walk: as the one above, but it passes the first @p visitedBefore roots.
    /// @param heap The heap being collected; it outlives the visitor.
    /// @param tracer The collector's side; it outlives the visitor.
    /// @param pacer The collection's pacer, which polls (D7); it outlives the visitor.
    /// @param visitedBefore The roots of this walk an earlier slice visited (logicalRoots() when it stopped).
    RootVisitor(Heap const& heap,
                IRootTracer& tracer,
                CollectionPacer& pacer,
                uint64_t visitedBefore) noexcept;

    /// Counts one logical root, the reference in @p cell, polling first when its count is due (D7), and
    /// traces it by its kind (TracingTable): an object's cell is forwarded only if it holds a from-space
    /// offset (D18), so a cell reported twice is updated once; an exception is reached.
    ///
    /// Precondition (checked): the reference's kind is a RefKind, as it is in a cell that holds a reference.
    /// @param encoding The cell's shape.
    /// @param cell The cell; written in place when its object moves.
    /// @return Stop once a poll stopped the collection, now or before: then the cell is left untouched.
    [[nodiscard]] RootWalk visit(RootEncoding encoding, void* cell);

    /// Counts one logical root, the exception at @p address, polling first when its count is due (D7), and
    /// reaches it: an exception the store holds by its address rather than in a cell, as an escaped one.
    /// @param address The exception's store address (runtime::ExnAddr).
    /// @return Stop once a poll stopped the collection, now or before: then the exception is not reached.
    [[nodiscard]] RootWalk visitException(uint32_t address);

    /// Counts @p count roots that are visited unread: values of types that hold no reference (P3's opaque
    /// items), and a fast interpreter's Constant operands, which are no cells. They poll as visits do.
    /// @param count How many.
    /// @return Stop once a poll stopped the collection, now or before: the roots before it are counted.
    [[nodiscard]] RootWalk visitOpaque(uint64_t count);

    /// Visits each of @p cells, of shape @p encoding, as visit() does, up to a stopping poll: how a source
    /// holding many roots, as a table, reports them, so that a resumed walk passes those an earlier slice
    /// visited at once rather than one by one.
    /// @param encoding The cells' shape.
    /// @param cells The cells, contiguous; each written in place when its object moves.
    /// @return Stop once a poll stopped the collection, now or before: the cells from it on left untouched.
    template <typename Cell>
    [[nodiscard]] RootWalk visitCells(RootEncoding encoding, std::span<Cell> cells)
    {
        for (auto& cell: cells.subspan(static_cast<std::size_t>(pass(cells.size()))))
        {
            if (visit(encoding, &cell) == RootWalk::Stop)
                return RootWalk::Stop;
        }
        return RootWalk::Continue;
    }

    /// The logical roots visited so far, each visit and each opaque one counted, up to a stopping poll; those
    /// passed as visited before included.
    [[nodiscard]] uint64_t logicalRoots() const noexcept { return _logicalRoots; }

  private:
    /// Passes as many of the next @p count roots as an earlier slice visited, counting them here only.
    /// @return How many it passed.
    [[nodiscard]] uint64_t pass(uint64_t count) noexcept;

    /// Counts @p units roots at the pacer and here, as far as a stopping poll lets them.
    [[nodiscard]] RootWalk advance(uint64_t units);

    Heap const* _heap;
    IRootTracer* _tracer;
    CollectionPacer* _pacer;
    uint64_t _visitedBefore;
    uint64_t _logicalRoots = 0;
};

/// What holds roots: an executor's stacks, the store's entities, the host's handles. Its roots are mutable
/// cells (D8): a moving collector rewrites them in place.
class IRootSource
{
  public:
    virtual ~IRootSource() = default;

    /// Reports every root it holds to @p visitor, each cell with its shape (RootVisitor::visit()), and counts
    /// what it visits unread (RootVisitor::visitOpaque()), returning as soon as a visit answers Stop. The
    /// cells must stay where they are until the collection ends, which no guest code runs during.
    ///
    /// A collection that paused walks the source again from its start, and the visitor passes the roots an
    /// earlier slice visited: so its roots keep their order between slices, and only those at its end may go
    /// (an unwound frame's). A source holding many roots reports them as a span (RootVisitor::visitCells()),
    /// which the visitor passes at once.
    /// @param visitor Receives them.
    /// @return Stop once a visit answered Stop; Continue when every root was reported.
    [[nodiscard]] virtual RootWalk visitRoots(RootVisitor& visitor) = 0;

    /// Whether a cell it reports lies within @p bytes: what an allocation checks its pending values against
    /// (runtime::Store::allocateStruct()), which must alias no registered source's cell (D18), or a
    /// collection would forward the cell once and write the other report's stale view of it. A source whose
    /// cells no engine hands an allocation (the store's entities, a test's) answers false, as this does.
    /// @param bytes A run of memory.
    /// @return Whether one of its cells overlaps it.
    [[nodiscard]] virtual bool holdsCellIn(std::span<std::byte const> bytes) const noexcept;
};

/// Whether the memory @p cells covers overlaps @p bytes: what a source holding its cells contiguously answers
/// IRootSource::holdsCellIn() with.
/// @param cells The source's cells.
/// @param bytes A run of memory.
/// @return Whether they overlap.
template <typename Cell>
[[nodiscard]] bool overlaps(std::span<Cell const> cells, std::span<std::byte const> bytes) noexcept
{
    auto const held = std::as_bytes(cells);
    if (held.empty() || bytes.empty())
        return false;
    // Compared as addresses, since the two runs need not lie in one array.
    auto const less = std::less<std::byte const*> {};
    return less(bytes.data(), held.data() + held.size()) && less(held.data(), bytes.data() + bytes.size());
}

/// A span of values as roots, each a ValueCell: the pending values of an allocation (a struct's fields, an
/// array's elements) and a constant expression's operands, which the caller owns and no other source reports.
class ValueSpanRoots final: public IRootSource
{
  public:
    /// The roots @p values hold.
    /// @param values The values; they outlive the source.
    explicit ValueSpanRoots(std::span<runtime::Value> values) noexcept: _values { values } {}

    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override;

    [[nodiscard]] bool holdsCellIn(std::span<std::byte const> bytes) const noexcept override
    {
        return overlaps(std::span<runtime::Value const> { _values }, bytes);
    }

  private:
    std::span<runtime::Value> _values;
};

/// A growing vector as roots, each cell of shape @p Encoding, read where it lies at each walk: a constant
/// expression's operand stack (runtime::ValueCell) and an element segment's items while instantiation
/// evaluates them (RefCell), which the caller owns and no other source reports. The vector may grow between
/// collections, never during one.
template <typename Cell, RootEncoding Encoding>
class VectorRoots final: public IRootSource
{
  public:
    /// The roots @p cells holds.
    /// @param cells The vector; it outlives the source.
    explicit VectorRoots(std::vector<Cell>& cells) noexcept: _cells { cells } {}

    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override
    {
        return visitor.visitCells(Encoding, std::span { _cells });
    }

    [[nodiscard]] bool holdsCellIn(std::span<std::byte const> bytes) const noexcept override
    {
        return overlaps(std::span<Cell const> { _cells }, bytes);
    }

  private:
    std::vector<Cell>& _cells; ///< The cells.
};

class RootSourceList;

/// A source's place in a RootSourceList, in registration order: the node of the list's intrusive links. The
/// base of RootSourceRegistration, linked for as long as it lives, and of RootSourceLink, linked for each run
/// of its holder; the list visits both alike.
class RootSourceNode
{
  public:
    RootSourceNode(RootSourceNode const&) = delete;
    RootSourceNode(RootSourceNode&&) = delete;
    RootSourceNode& operator=(RootSourceNode const&) = delete;
    RootSourceNode& operator=(RootSourceNode&&) = delete;

  protected:
    /// A node of @p source, linked in no list.
    /// @param source The source; it outlives the node.
    explicit RootSourceNode(IRootSource& source) noexcept: _source { &source } {}
    ~RootSourceNode() = default;

    /// Links it into @p list, after every node linked before. A few stores, inline: every invocation of every
    /// engine registers on entry.
    /// @param list The list; it outlives the link.
    void linkLast(RootSourceList& list) noexcept;

    /// Unlinks it from @p list, which it is linked into. Precondition (checked): it is the latest, while a
    /// collection is paused (Unregistering::TailOnly).
    /// @param list The list.
    void unlinkFrom(RootSourceList& list) noexcept;

  private:
    friend class RootSourceList;

    IRootSource* _source;                ///< The source.
    RootSourceNode* _previous = nullptr; ///< The node before it; non-owning.
    RootSourceNode* _next = nullptr;     ///< The node after it; non-owning.
};

/// Which registrations of a RootSourceList may end (RootSourceList::setUnregistering()).
enum class Unregistering : uint8_t
{
    Any,      ///< Any of them: no collection is paused.
    TailOnly, ///< The latest alone, and the lead only with none left: a collection is paused (D7).
};

/// The root sources registered for as long as each lives (RootSourceRegistration), in registration order:
/// the executors' invocations and every other holder of roots the store cannot see. As a root source itself,
/// it visits each registered one in that order. It is a store's, and used by one thread at a time.
class RootSourceList final: public IRootSource
{
  public:
    RootSourceList() noexcept = default;
    ~RootSourceList() override;

    RootSourceList(RootSourceList const&) = delete;
    RootSourceList(RootSourceList&&) = delete;
    RootSourceList& operator=(RootSourceList const&) = delete;
    RootSourceList& operator=(RootSourceList&&) = delete;

    /// Visits every registered source, the earliest registered first, up to one that answers Stop.
    [[nodiscard]] RootWalk visitRoots(RootVisitor& visitor) override;

    /// Whether a registered source holds a cell within @p bytes.
    [[nodiscard]] bool holdsCellIn(std::span<std::byte const> bytes) const noexcept override;

    /// Whether no source is registered.
    [[nodiscard]] bool empty() const noexcept { return _lead == nullptr && _first == nullptr; }

    /// Whether no source is registered but, perhaps, the lead (linkAlone()): one load where empty() takes
    /// two. The typed lane's admission asks this alone (execution::TypedLane::admits()): its lead is linked
    /// only while one of its calls is in progress, which the thread context's invocation depth already shows.
    [[nodiscard]] bool emptyButForTheLead() const noexcept { return _first == nullptr; }

    /// How many sources are registered.
    /// @return Their count.
    [[nodiscard]] std::size_t size() const noexcept;

    /// Links @p source as the list's lead, visited before every registration: the typed lane's fast path,
    /// which registers its one invocation's roots with one store rather than a registration of its own. Its
    /// invocation is the outermost, so every registration made while it is linked is a later one.
    /// Precondition: the list is empty, which its caller checked on the way in (execution::TypedLane::
    /// admits()). Nothing is left to end with the source: the lead is unlinked between its holder's runs, so
    /// the holder may outlive the list, as an executor and its typed lane may outlive the store they served.
    /// @param source The source; it stays alive until unlinkAlone().
    void linkAlone(IRootSource& source) noexcept { _lead = &source; }

    /// Unlinks @p source, which linkAlone() linked. Precondition (checked): it is the lead, and, while a
    /// collection is paused, no registration is left after it (Unregistering::TailOnly).
    /// @param source The source.
    void unlinkAlone(IRootSource const& source) noexcept
    {
        Require(_lead == &source);
        Require(_first == nullptr || _unregistering == Unregistering::Any);
        _lead = nullptr;
    }

    /// Sets which registrations may end: TailOnly while a collection of the list's store is paused, Any once
    /// none is. A paused walk resumes by count (RootVisitor::pass()): it passes as many roots as the slices
    /// before visited, so only roots at the end of the list may go meanwhile, an unwound frame's. A
    /// registration ending before a later one would shift the later one's roots under the count, which the
    /// resume would pass unvisited, left holding from-space offsets.
    /// @param unregistering Which may end.
    void setUnregistering(Unregistering unregistering) noexcept { _unregistering = unregistering; }

    /// Which registrations may end now (setUnregistering()).
    [[nodiscard]] Unregistering unregistering() const noexcept { return _unregistering; }

    /// Whether @p source is the list's only one: linked by linkAlone(), with no registration made.
    /// @param source A source.
    /// @return Whether it is.
    [[nodiscard]] bool holdsAlone(IRootSource const& source) const noexcept
    {
        return _lead == &source && _first == nullptr;
    }

  private:
    friend class RootSourceNode;

    /// The source linkAlone() linked, visited first; none where it is not linked. Non-owning.
    IRootSource* _lead = nullptr;
    RootSourceNode* _first = nullptr;                  ///< The earliest node linked; non-owning.
    RootSourceNode* _last = nullptr;                   ///< The latest node linked; non-owning.
    Unregistering _unregistering = Unregistering::Any; ///< Which registrations may end now.
};

/// Selects RootSourceRegistration's inline constructor (InlineLink): for an engine's invocation entry only.
struct InlineLinkTag
{
    explicit InlineLinkTag() = default;
};

/// The one InlineLinkTag.
inline constexpr auto InlineLink = InlineLinkTag {};

inline void RootSourceNode::linkLast(RootSourceList& list) noexcept
{
    auto* const previous = list._last;
    _previous = previous;
    _next = nullptr;
    (previous != nullptr ? previous->_next : list._first) = this;
    list._last = this;
}

inline void RootSourceNode::unlinkFrom(RootSourceList& list) noexcept
{
    // Both neighbours read before either is written, so that neither is read again after a store the
    // compiler cannot tell from one to this node.
    auto* const previous = _previous;
    auto* const next = _next;
    Require(next == nullptr || list._unregistering == Unregistering::Any);
    (previous != nullptr ? previous->_next : list._first) = next;
    (next != nullptr ? next->_previous : list._last) = previous;
}

/// Registers a root source with a RootSourceList for as long as it lives, last in its order. An intrusive
/// list node: registering allocates nothing, since every invocation of every engine registers on entry.
class RootSourceRegistration final: private RootSourceNode
{
  public:
    /// Registers @p source with @p list, after every source registered before: the inline constructor's link,
    /// out of line. Every registration but an engine's invocation entry takes it. Out of line, the caller's
    /// compiler sees a call rather than the store of a local's address into the longer-lived list, which GCC
    /// 14's -Wdangling-pointer reports where it cannot prove the destructor's unlink undoes it (as in
    /// runtime::evaluateConstantExpression()): the registration is a local by design, and its destructor
    /// unlinks it.
    /// @param list The list; it outlives the registration.
    /// @param source The source; it outlives the registration.
    RootSourceRegistration(RootSourceList& list, IRootSource& source) noexcept;

    /// Registers @p source with @p list, after every source registered before. Inline, as the link is a few
    /// stores: every invocation of every engine registers on entry, and a call was a host-to-guest call's
    /// cost. The engines' entries alone take it (interpreter::Interpreter's invocation, execution::
    /// CompiledExecutor's), which GCC 14 and 16 compile without that report; a new caller takes the other.
    /// @param list The list; it outlives the registration.
    /// @param source The source; it outlives the registration.
    RootSourceRegistration(RootSourceList& list, IRootSource& source, InlineLinkTag /*tag*/) noexcept:
        RootSourceNode { source }, _list { &list }
    {
        linkLast(list);
    }

    /// Unregisters it. Inline, as the inline constructor is. Precondition (checked): it is the latest, while
    /// a collection is paused (Unregistering::TailOnly).
    ~RootSourceRegistration() { unlinkFrom(*_list); }

    RootSourceRegistration(RootSourceRegistration const&) = delete;
    RootSourceRegistration(RootSourceRegistration&&) = delete;
    RootSourceRegistration& operator=(RootSourceRegistration const&) = delete;
    RootSourceRegistration& operator=(RootSourceRegistration&&) = delete;

  private:
    RootSourceList* _list; ///< The list it is registered with.
};

/// Whether a RootSourceLink is linked into a list now.
enum class RootSourceLinkState : uint8_t
{
    Unlinked, ///< In no list: between its holder's runs.
    Linked,   ///< Last but for later registrations, while its holder runs.
};

/// Registers a root source with a RootSourceList for each run of its holder, rather than for as long as it
/// lives: made once, unlinked, with the source, then linked last as a run begins and unlinked as it ends, as
/// a RootSourceRegistration made and ended with each run would be, but with its source written once and no
/// object begun or ended each time. The re-entry lane's root slots hold one per depth of a stack
/// (execution::LaneRootSlot), whose calls back are many and short.
class RootSourceLink final: private RootSourceNode
{
  public:
    /// An unlinked registration of @p source.
    /// @param source The source; it outlives the link.
    explicit RootSourceLink(IRootSource& source) noexcept: RootSourceNode { source } {}

    /// Requires (checked) that it is unlinked: its holder's last run ended.
    ~RootSourceLink() { Require(_state == RootSourceLinkState::Unlinked); }

    RootSourceLink(RootSourceLink const&) = delete;
    RootSourceLink(RootSourceLink&&) = delete;
    RootSourceLink& operator=(RootSourceLink const&) = delete;
    RootSourceLink& operator=(RootSourceLink&&) = delete;

    /// Registers the source with @p list, after every source registered before, as a run begins.
    /// Precondition: it is unlinked.
    /// @param list The list; it outlives the run.
    void link(RootSourceList& list) noexcept
    {
        linkLast(list);
        _state = RootSourceLinkState::Linked;
    }

    /// Unregisters the source from @p list, which link() registered it with, as the run ends. Precondition
    /// (checked): it is the latest, while a collection is paused (Unregistering::TailOnly).
    /// @param list The list.
    void unlink(RootSourceList& list) noexcept
    {
        unlinkFrom(list);
        _state = RootSourceLinkState::Unlinked;
    }

    /// Whether it is linked now.
    [[nodiscard]] RootSourceLinkState state() const noexcept { return _state; }

  private:
    RootSourceLinkState _state = RootSourceLinkState::Unlinked; ///< state().
};

/// The kinds of root sources of a collection, in the order it visits them: copy order is root order, so the
/// order is part of what makes the heap after a collection the same on every engine (D4).
enum class RootCategory : uint8_t
{
    /// The store's entities: globals, tables, element segments. Not the escaped exceptions, which
    /// IExceptionSpace::reachEscaped() reaches, their one owner, so that none is reached twice.
    Store,
    Registrations, ///< The registered sources (RootSourceList), in registration order.
    Host,          ///< The host's handles (D9).
    Pending,       ///< The values of the allocation that collects, not yet in an object.
};

/// The last RootCategory enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRootCategory = RootCategory::Pending;

/// The root sources of one collection, one of each category, named so that none is passed for another.
struct RootSources
{
    std::reference_wrapper<IRootSource> store;         ///< RootCategory::Store.
    std::reference_wrapper<IRootSource> registrations; ///< RootCategory::Registrations.
    std::reference_wrapper<IRootSource> host;          ///< RootCategory::Host.
    std::reference_wrapper<IRootSource> pending;       ///< RootCategory::Pending.
};

/// One row of RootOrderTable: a category and which source of a RootSources it is.
struct RootOrderRow
{
    RootCategory category;                                     ///< The category; equal to the row's index.
    std::string_view name;                                     ///< How it reads.
    std::reference_wrapper<IRootSource> RootSources::* source; ///< Its source.
};

/// Every category, one row each, in RootCategory order, which is the order a collection visits them in.
inline constexpr auto RootOrderTable = std::to_array<RootOrderRow>({
    { .category = RootCategory::Store, .name = "store", .source = &RootSources::store },
    { .category = RootCategory::Registrations,
      .name = "registrations",
      .source = &RootSources::registrations },
    { .category = RootCategory::Host, .name = "host", .source = &RootSources::host },
    { .category = RootCategory::Pending, .name = "pending", .source = &RootSources::pending },
});

static_assert(meta::firstMisplacedRow<LastRootCategory>(RootOrderTable, &RootOrderRow::category)
                  == meta::NoMisplacedRow,
              "RootOrderTable must hold one row per RootCategory, at the index of its enumerator");

/// Visits every source of @p sources, in RootOrderTable's order, up to one that answers Stop.
/// @param sources The sources.
/// @param visitor Receives their roots.
/// @return Stop once a source answered Stop; Continue when every root was reported.
[[nodiscard]] RootWalk visitRoots(RootSources const& sources, RootVisitor& visitor);

} // namespace isoline::garbagecollection
