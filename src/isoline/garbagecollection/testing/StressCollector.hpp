// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <memory>

#include <isoline/garbagecollection/CollectionPoll.hpp>
#include <isoline/garbagecollection/Collector.hpp>

namespace isoline::garbagecollection::testing
{

/// Test-only: a decorator that has its collector asked to collect at every safepoint (D5), with
/// CollectionCause::Stress, as well as whenever the store would ask it anyway. A stress collection leaves the
/// trigger alone (CollectionCauseTable), so a stress run reaches the same real collections as a plain one;
/// over a copying collector that poisons from-space (makeStressCollector()), every safepoint moves every
/// object, and a stale offset reads FromSpacePoison, or aborts under ASan; one held across two safepoints
/// reads it too, since each to-space's survivors start past every offset its half held before.
class StressCollector final: public ICollector
{
  public:
    /// A decorator of @p inner.
    /// @param inner The collector that collects.
    explicit StressCollector(std::unique_ptr<ICollector> inner) noexcept: _inner { std::move(inner) } {}

    /// The inner collector's traits, collecting at every safepoint.
    [[nodiscard]] CollectorTraits traits() const noexcept override;

    [[nodiscard]] std::expected<void, CollectionStop> collect(CollectionCause cause,
                                                              CollectionContext& context) override;

    [[nodiscard]] bool isPaused() const noexcept override;

    [[nodiscard]] std::expected<void, CollectionStop> resumeCollection(CollectionContext& context,
                                                                       PollMode mode) override;

    /// Tells the inner collector's barrier.
    void recordStore(HeapOffset object, uint32_t fieldOffset) override;

  private:
    std::unique_ptr<ICollector> _inner;
};

/// What the stress lanes run: a StressCollector over a copying collector that poisons from-space.
/// @return A new one.
[[nodiscard]] std::unique_ptr<ICollector> makeStressCollector();

} // namespace isoline::garbagecollection::testing
