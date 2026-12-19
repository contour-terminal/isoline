// SPDX-License-Identifier: Apache-2.0
#include <isoline/garbagecollection/testing/StressCollector.hpp>

#include <expected>
#include <memory>

namespace isoline::garbagecollection::testing
{

CollectorTraits StressCollector::traits() const noexcept
{
    auto traits = _inner->traits();
    traits.schedule = CollectionSchedule::EverySafepoint;
    return traits;
}

std::expected<void, CollectionStop> StressCollector::collect(CollectionCause cause,
                                                             CollectionContext& context)
{
    return _inner->collect(cause, context);
}

bool StressCollector::isPaused() const noexcept
{
    return _inner->isPaused();
}

std::expected<void, CollectionStop> StressCollector::resumeCollection(CollectionContext& context,
                                                                      PollMode mode)
{
    return _inner->resumeCollection(context, mode);
}

void StressCollector::recordStore(HeapOffset object, uint32_t fieldOffset)
{
    _inner->recordStore(object, fieldOffset);
}

std::unique_ptr<ICollector> makeStressCollector()
{
    return std::make_unique<StressCollector>(makeCopyingCollector(FromSpace::Poison));
}

} // namespace isoline::garbagecollection::testing
