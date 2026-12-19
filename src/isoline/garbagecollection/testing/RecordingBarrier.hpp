// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>

namespace isoline::garbagecollection::testing
{

/// One reference store a RecordingBarrier saw: the object stored into, and where in it.
struct RecordedStore
{
    HeapOffset object = 0;    ///< The object's offset.
    uint32_t fieldOffset = 0; ///< The stored field's or element's offset from the object's start.

    [[nodiscard]] bool operator==(RecordedStore const&) const = default;
};

/// Test-only: a decorator whose collector needs BarrierKind::Recording (D4), and which records every
/// reference store reported to it, in order. Engines report one at every reference store (struct.set,
/// array.set, array.fill, array.copy, array.init_elem) when their collector's barrier is not None, so a test
/// sees the hook fire at every such site in every engine, ahead of any collector that needs it.
class RecordingBarrier final: public ICollector
{
  public:
    /// A decorator of @p inner.
    /// @param inner The collector that collects.
    explicit RecordingBarrier(std::unique_ptr<ICollector> inner) noexcept: _inner { std::move(inner) } {}

    /// The inner collector's traits, needing the recording barrier.
    [[nodiscard]] CollectorTraits traits() const noexcept override
    {
        auto traits = _inner->traits();
        traits.barrier = BarrierKind::Recording;
        return traits;
    }

    [[nodiscard]] std::expected<void, CollectionStop> collect(CollectionCause cause,
                                                              CollectionContext& context) override
    {
        return _inner->collect(cause, context);
    }

    [[nodiscard]] bool isPaused() const noexcept override { return _inner->isPaused(); }

    [[nodiscard]] std::expected<void, CollectionStop> resumeCollection(CollectionContext& context,
                                                                       PollMode mode) override
    {
        return _inner->resumeCollection(context, mode);
    }

    /// Records a reference store into the field at @p fieldOffset of the object at @p object.
    /// @param object The object's offset.
    /// @param fieldOffset The field's or element's offset from the object's start.
    void recordStore(HeapOffset object, uint32_t fieldOffset) override
    {
        _stores.push_back({ .object = object, .fieldOffset = fieldOffset });
    }

    /// Every store recorded, in order.
    [[nodiscard]] std::span<RecordedStore const> stores() const noexcept { return _stores; }

  private:
    std::unique_ptr<ICollector> _inner;
    std::vector<RecordedStore> _stores;
};

} // namespace isoline::garbagecollection::testing
