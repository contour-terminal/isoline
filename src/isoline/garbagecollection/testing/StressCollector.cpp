// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/testing/StressCollector.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>

namespace isoline::garbagecollection::testing
{

namespace
{

    /// Forwards each poll to the collection's own and counts them: what a stress collection's work is
    /// measured by (StressBudget).
    class CountingPoll final: public ICollectionPoll
    {
      public:
        explicit CountingPoll(ICollectionPoll& inner) noexcept: _inner { &inner } {}

        [[nodiscard]] std::expected<void, CollectionStop> poll() override
        {
            ++_polls;
            return _inner->poll();
        }

        /// The polls forwarded so far.
        [[nodiscard]] uint64_t polls() const noexcept { return _polls; }

      private:
        ICollectionPoll* _inner;
        uint64_t _polls = 0;
    };

} // namespace

CollectorTraits StressCollector::traits() const noexcept
{
    auto traits = _inner->traits();
    if (!isSpent())
        traits.schedule = CollectionSchedule::EverySafepoint;
    return traits;
}

template <typename Collection>
std::expected<void, CollectionStop> StressCollector::charged(CollectionCause cause,
                                                             CollectionContext& context,
                                                             Collection&& collection)
{
    if (cause != CollectionCause::Stress)
        return std::invoke(std::forward<Collection>(collection), context);
    auto poll = CountingPoll { context.poll.get() };
    auto counted = context;
    counted.poll = poll;
    auto const collected = std::invoke(std::forward<Collection>(collection), counted);
    _spent += std::min(poll.polls(), (_budget.units - _spent) / CollectionPollItems) * CollectionPollItems;
    return collected;
}

std::expected<void, CollectionStop> StressCollector::collect(CollectionCause cause,
                                                             CollectionContext& context)
{
    if (cause == CollectionCause::Stress)
    {
        // A spent budget: the safepoint is a plain run's, which collects nothing there.
        if (isSpent())
            return {};
        _spent += CollectionPollItems;
    }
    auto const collected = charged(cause, context, [this, cause](CollectionContext& counted) {
        return _inner->collect(cause, counted);
    });
    if (!collected && _inner->isPaused())
        _pausedCause = cause;
    return collected;
}

bool StressCollector::isPaused() const noexcept
{
    return _inner->isPaused();
}

std::expected<void, CollectionStop> StressCollector::resumeCollection(CollectionContext& context,
                                                                      PollMode mode)
{
    return charged(_pausedCause, context, [this, mode](CollectionContext& counted) {
        return _inner->resumeCollection(counted, mode);
    });
}

void StressCollector::recordStore(HeapOffset object, uint32_t fieldOffset)
{
    _inner->recordStore(object, fieldOffset);
}

std::unique_ptr<ICollector> makeStressCollector()
{
    return makeStressCollectorWithin(StressBudget {});
}

std::unique_ptr<ICollector> makeStressCollectorWithin(StressBudget budget)
{
    return std::make_unique<StressCollector>(makeCopyingCollector(FromSpace::Poison), budget);
}

} // namespace isoline::garbagecollection::testing
