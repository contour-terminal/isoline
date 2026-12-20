// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <ranges>
#include <vector>

#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::garbagecollection
{

namespace
{
    /// A collector that never reclaims an object (makeNullCollector()): its collection only marks the
    /// exceptions something reaches, and reclaims the rest of the arena.
    class NullCollector final: public ICollector
    {
      public:
        [[nodiscard]] CollectorTraits traits() const noexcept override
        {
            return { .moves = MovesObjects::No,
                     .barrier = BarrierKind::None,
                     .schedule = CollectionSchedule::Trigger };
        }

        [[nodiscard]] std::expected<void, CollectionStop> collect(CollectionCause /*cause*/,
                                                                  CollectionContext& context) override
        {
            _reached.clear();
            // Its worklist's room for every exception it may reach, so that the walk allocates nothing.
            _reached.reserve(context.exceptions.get().slotCount());
            auto pacer = CollectionPacer { context.poll.get() };
            auto tracer = Tracer { *this, context.exceptions.get() };
            auto visitor = RootVisitor { context.heap.get(), tracer, pacer };
            auto& exceptions = context.exceptions.get();
            auto walk = exceptions.reachEscaped(visitor);
            if (walk == RootWalk::Continue)
                walk = visitRoots(context.roots, visitor);
            if (walk == RootWalk::Continue)
                walk = visitObjects(context, visitor);
            for (auto next = std::size_t { 0 }; walk == RootWalk::Continue && next < _reached.size(); ++next)
                walk = exceptions.visitPayload(_reached[next], visitor);
            if (walk == RootWalk::Stop)
            {
                // Abandoned, as P3's sweep was: nothing reclaimed, nothing left paused.
                exceptions.forgetReached();
                return std::unexpected { pacer.stop().value_or(CollectionStop::Interrupted) };
            }
            exceptions.reclaimUnreached();
            return {};
        }

        [[nodiscard]] bool isPaused() const noexcept override { return false; }

        [[nodiscard]] std::expected<void, CollectionStop> resumeCollection(CollectionContext& /*context*/,
                                                                           PollMode /*mode*/) override
        {
            return {};
        }

      private:
        /// Queues each exception the walk reaches for the first time; forwards nothing, as nothing moves.
        class Tracer final: public IRootTracer
        {
          public:
            Tracer(NullCollector& collector, IExceptionSpace& exceptions) noexcept:
                _collector { &collector }, _exceptions { &exceptions }
            {
            }

            // uncovered-begin(null-collector-forward)
            [[nodiscard]] HeapOffset forward(HeapOffset offset) noexcept override
            {
                // Every object is in the active half while the heap allocates: traceCell() forwards none.
                ISOLINE_INVARIANT(false);
                return offset;
            }
            // uncovered-end(null-collector-forward)

            void reachException(uint32_t address) override
            {
                if (_exceptions->reach(address) == ExceptionReach::First)
                    _collector->_reached.push_back(address);
            }

          private:
            NullCollector* _collector;
            IExceptionSpace* _exceptions;
        };

        /// Visits the reference fields of every object of the heap, each one logical root: none is reclaimed,
        /// so what each refers to is reached.
        [[nodiscard]] static RootWalk visitObjects(CollectionContext& context, RootVisitor& visitor)
        {
            auto& heap = context.heap.get();
            auto const& layouts = context.layouts.get();
            auto object = static_cast<HeapOffset>(heap.activeHalfStart() + heap.gapBytes());
            while (object < heap.bumpOffset())
            {
                auto* const bytes = heap.at(object);
                auto typeId = uint32_t { 0 };
                std::memcpy(&typeId, bytes + ObjectTypeIdOffset, sizeof(typeId));
                auto const& layout = layouts.layoutOf(typeId);
                if (visitFields(layout, bytes, visitor) == RootWalk::Stop)
                    return RootWalk::Stop;
                object += static_cast<HeapOffset>(objectBytes(layout, bytes));
            }
            return RootWalk::Continue;
        }

        /// Visits the reference fields of the object at @p bytes, whose layout is @p layout.
        [[nodiscard]] static RootWalk visitFields(ObjectLayout const& layout,
                                                  std::byte* bytes,
                                                  RootVisitor& visitor)
        {
            if (layout.elementBytes == 0)
            {
                for (auto const offset: layout.referenceFieldOffsets)
                {
                    if (visitor.visit(RootEncoding::ReferenceWord, bytes + offset) == RootWalk::Stop)
                        return RootWalk::Stop;
                }
                return RootWalk::Continue;
            }
            if (layout.elementKind != StorageKind::Ref)
                return RootWalk::Continue;
            auto length = uint32_t { 0 };
            std::memcpy(&length, bytes + ArrayLengthOffset, sizeof(length));
            for (auto const element: std::views::iota(uint64_t { 0 }, uint64_t { length }))
            {
                auto* const cell = bytes + layout.fixedBytes + (element * layout.elementBytes);
                if (visitor.visit(RootEncoding::ReferenceWord, cell) == RootWalk::Stop)
                    return RootWalk::Stop;
            }
            return RootWalk::Continue;
        }

        std::vector<uint32_t> _reached; ///< The exceptions reached, in order; their payloads traced in it.
    };
} // namespace

std::unique_ptr<ICollector> makeNullCollector()
{
    return std::make_unique<NullCollector>();
}

} // namespace isoline::garbagecollection
