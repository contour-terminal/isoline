// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/HostEnds.hpp>

#include <core/Assert.hpp>

#include <expected>
#include <memory>
#include <utility>

#include <isoline/component/runtime/CallSides.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/Streams.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

namespace
{
    /// makeHostWake()'s work.
    class HostWake final: public ICompletionWork
    {
      public:
        explicit HostWake(canonical::EndValue end) noexcept: _end { end } {}

        [[nodiscard]] std::expected<void, CallError> complete(ComponentStore& store) noexcept override
        {
            auto* const end = store.ends().find(_end);
            if (end == nullptr)
                return {};
            // A trap's message is the one allocation on the way: out of host memory, the documented
            // terminate of a completion's work applies.
            auto woken = end->wakeHost();
            if (!woken)
                return std::unexpected { CallError { std::move(woken.error()) } };
            return {};
        }

      private:
        canonical::EndValue _end;
    };
} // namespace

HostPeer::HostPeer(std::shared_ptr<IHostEndpoint> endpoint, CompletionHandle record) noexcept:
    _endpoint { std::move(endpoint) }, _record { std::move(record) }
{
    ISOLINE_PRECONDITION(_endpoint != nullptr);
}

HostPeer::~HostPeer()
{
    _record.release();
}

std::shared_ptr<ICompletionWork> makeHostWake(canonical::EndValue end)
{
    return std::make_shared<HostWake>(end);
}

} // namespace isoline::component::runtime
