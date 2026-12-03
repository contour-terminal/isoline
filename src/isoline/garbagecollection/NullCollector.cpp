// SPDX-License-Identifier: Apache-2.0
#include <expected>
#include <memory>

#include <isoline/garbagecollection/Collector.hpp>

namespace isoline::garbagecollection
{

namespace
{
    /// A collector that never reclaims (makeNullCollector()): every collection is complete as it starts.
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
                                                                  CollectionContext& /*context*/) override
        {
            return {};
        }

        [[nodiscard]] bool isPaused() const noexcept override { return false; }

        [[nodiscard]] std::expected<void, CollectionStop> resume(CollectionContext& /*context*/,
                                                                 PollMode /*mode*/) override
        {
            return {};
        }
    };
} // namespace

std::unique_ptr<ICollector> makeNullCollector()
{
    return std::make_unique<NullCollector>();
}

} // namespace isoline::garbagecollection
