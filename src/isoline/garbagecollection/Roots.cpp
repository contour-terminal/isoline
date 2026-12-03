// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/Roots.hpp>

#include <core/Assert.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <variant>

#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>

namespace isoline::garbagecollection
{

namespace detail
{
    // The cells are read and written through memcpy: a root source reports a cell by its address alone, and
    // the shape it names says what lies there.

    runtime::Ref readValueCell(void const* cell) noexcept
    {
        auto const* const reference = std::get_if<runtime::Ref>(static_cast<runtime::Value const*>(cell));
        return reference != nullptr ? *reference : runtime::Ref {};
    }

    void writeValueCell(void* cell, runtime::Ref const& reference) noexcept
    {
        *static_cast<runtime::Value*>(cell) = reference;
    }

    runtime::Ref readWordPair(void const* cell) noexcept
    {
        auto words = std::array<uint64_t, 2> {};
        std::memcpy(words.data(), cell, sizeof(words));
        return runtime::referenceOfWords(words[0], words[1]);
    }

    void writeWordPair(void* cell, runtime::Ref const& reference) noexcept
    {
        auto const words =
            std::array<uint64_t, 2> { runtime::referenceTagWord(reference), reference.address };
        std::memcpy(cell, words.data(), sizeof(words));
    }

    runtime::Ref readReferenceWord(void const* cell) noexcept
    {
        auto word = uint64_t { 0 };
        std::memcpy(&word, cell, sizeof(word));
        return runtime::referenceOfWord(word);
    }

    void writeReferenceWord(void* cell, runtime::Ref const& reference) noexcept
    {
        ISOLINE_PRECONDITION(reference.heap.typeIndex == 0);
        auto const word = runtime::referenceWord(reference);
        std::memcpy(cell, &word, sizeof(word));
    }
} // namespace detail

IRootTracer::~IRootTracer() = default;

IRootSource::~IRootSource() = default;

RootVisitor::RootVisitor(Heap const& heap, IRootTracer& tracer, CollectionPacer& pacer) noexcept:
    _heap { &heap }, _tracer { &tracer }, _pacer { &pacer }
{
    ISOLINE_PRECONDITION(heap.phase() == HeapPhase::Collecting);
}

RootWalk RootVisitor::advance(uint64_t units)
{
    auto const before = _pacer->units();
    auto const advanced = _pacer->advance(units);
    _logicalRoots += _pacer->units() - before;
    return advanced ? RootWalk::Continue : RootWalk::Stop;
}

RootWalk RootVisitor::visit(RootEncoding encoding, void* cell)
{
    if (advance(1) == RootWalk::Stop)
        return RootWalk::Stop;
    auto const& row = RootEncodingTable[std::to_underlying(encoding)];
    auto reference = row.read(cell);
    // A cell that holds no reference, or a corrupt one, would index past TracingTable.
    Require(reference.kind <= runtime::LastRefKind);
    // Tests rather than a switch, whose hidden default no kind takes: the assert names the cases instead.
    // Counts the enumerators, so one added anywhere fails here until it is handled below.
    static_assert(std::to_underlying(LastTracing) == 2,
                  "visit() traces None, Object and Exception: no other");
    auto const tracing = TracingTable[std::to_underlying(reference.kind)].tracing;
    if (tracing == Tracing::Exception)
        _tracer->reachException(reference.address);
    // One compare decides an object's (D18): a cell already forwarded holds a to-space offset and is left.
    else if (tracing == Tracing::Object && !_heap->isInToSpace(reference.address))
    {
        reference.address = _tracer->forward(reference.address);
        row.write(cell, reference);
    }
    return RootWalk::Continue;
}

RootWalk RootVisitor::visitOpaque(uint64_t count)
{
    return advance(count);
}

RootWalk ValueSpanRoots::visitRoots(RootVisitor& visitor)
{
    for (auto& value: _values)
    {
        if (visitor.visit(RootEncoding::ValueCell, &value) == RootWalk::Stop)
            return RootWalk::Stop;
    }
    return RootWalk::Continue;
}

RootSourceList::~RootSourceList()
{
    // A registration outliving its list would unlink from freed memory.
    ISOLINE_INVARIANT(_first == nullptr);
}

RootWalk RootSourceList::visitRoots(RootVisitor& visitor)
{
    for (auto const* registration = _first; registration != nullptr; registration = registration->_next)
    {
        if (registration->_source->visitRoots(visitor) == RootWalk::Stop)
            return RootWalk::Stop;
    }
    return RootWalk::Continue;
}

RootSourceRegistration::RootSourceRegistration(RootSourceList& list, IRootSource& source) noexcept:
    _list { &list }, _source { &source }, _previous { list._last }
{
    if (_previous != nullptr)
        _previous->_next = this;
    else
        list._first = this;
    list._last = this;
}

RootSourceRegistration::~RootSourceRegistration()
{
    if (_previous != nullptr)
        _previous->_next = _next;
    else
        _list->_first = _next;
    if (_next != nullptr)
        _next->_previous = _previous;
    else
        _list->_last = _previous;
}

RootWalk visitRoots(RootSources const& sources, RootVisitor& visitor)
{
    for (auto const& row: RootOrderTable)
    {
        if ((sources.*row.source).get().visitRoots(visitor) == RootWalk::Stop)
            return RootWalk::Stop;
    }
    return RootWalk::Continue;
}

} // namespace isoline::garbagecollection
