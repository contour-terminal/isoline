// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/policy/PolicedResolver.hpp>

#include <core/async/Cancellation.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/NetError.hpp>
#include <core/net/detail/ParkedCall.hpp>

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace isoline::wasi::policy
{

namespace
{
    /// What a waiter at the gate is handed: its slot.
    enum class SlotGrant : uint8_t
    {
        Granted, ///< The slot is the waiter's.
    };
} // namespace

/// One lookup waiting at the gate: the rendezvous that hands it its slot, or tells it that its flow was
/// stopped (core-cpp's ParkedCall: whoever takes the waiter first decides, under one lock).
struct LookupGate::Waiter
{
    explicit Waiter(core::async::IExecutor* executor) noexcept: call { executor } {}

    core::net::detail::ParkedCall<SlotGrant> call; ///< Settled with the slot; resumes the waiter on its loop.
};

LookupSlot::~LookupSlot()
{
    if (_gate != nullptr)
        _gate->leave();
}

LookupSlot::LookupSlot(LookupSlot&& other) noexcept: _gate { std::exchange(other._gate, nullptr) }
{
}

LookupGate::LookupGate(uint32_t capacity) noexcept: _capacity { std::max(capacity, uint32_t { 1 }) }
{
}

core::async::Task<LookupSlot> LookupGate::enter(core::async::IExecutor* executor)
{
    auto waiter = std::shared_ptr<Waiter> {};
    {
        auto const guard = std::scoped_lock { _mutex };
        if (_inFlight < _capacity)
            ++_inFlight;
        else
        {
            waiter = std::make_shared<Waiter>(executor);
            _waiters.push_back(waiter);
        }
    }
    if (!waiter)
        co_return LookupSlot { this };

    try
    {
        std::ignore = co_await decltype(waiter->call)::wait(
            std::shared_ptr<decltype(waiter->call)> { waiter, &waiter->call });
    }
    catch (core::async::OperationCancelled const&)
    {
        // Stopped while waiting: out of the queue; or, if leave() had already handed it the slot, the slot
        // goes on (once: whichever of the two takes the late grant passes it).
        if (!forget(waiter.get()) && waiter->call.takeLateAnswer())
            leave(); // uncovered(late-grant)
        throw;
    }
    co_return LookupSlot { this };
}

uint32_t LookupGate::inFlight() const
{
    auto const guard = std::scoped_lock { _mutex };
    return _inFlight;
}

std::size_t LookupGate::waiting() const
{
    auto const guard = std::scoped_lock { _mutex };
    return _waiters.size();
}

void LookupGate::leave() noexcept
{
    // The slot changes hands without being given back. A waiter whose flow was stopped first keeps the grant
    // as a late answer, which is taken back here (or by the waiter itself) and passed on.
    while (auto const next = nextWaiter())
    {
        next->call.settle(SlotGrant::Granted);
        if (!next->call.takeLateAnswer())
            return;
    }
}

std::shared_ptr<LookupGate::Waiter> LookupGate::nextWaiter() noexcept
{
    auto const guard = std::scoped_lock { _mutex };
    if (_waiters.empty())
    {
        --_inFlight;
        return nullptr;
    }
    auto next = std::move(_waiters.front());
    _waiters.pop_front();
    return next;
}

bool LookupGate::forget(Waiter const* waiter) noexcept
{
    auto const guard = std::scoped_lock { _mutex };
    auto const found = std::ranges::find_if(
        _waiters, [waiter](std::shared_ptr<Waiter> const& queued) { return queued.get() == waiter; });
    if (found == _waiters.end())
        return false; // uncovered(late-grant)
    _waiters.erase(found);
    return true;
}

namespace
{
    /// The policed resolver (D3).
    class PolicedResolver final: public core::net::IAsyncAddressResolver
    {
      public:
        PolicedResolver(core::net::IAsyncAddressResolver& inner, NetworkPolicy policy, LookupGate& gate):
            _inner { &inner }, _policy { std::move(policy) }, _gate { &gate }
        {
        }

        [[nodiscard]] core::async::Task<core::net::ResolveResult> resolve(std::string host,
                                                                          std::uint16_t port,
                                                                          core::net::EventLoop* loop) override
        {
            // A literal is no lookup: its address is checked where it is used.
            if (parseIpAddress(host))
                co_return co_await _inner->resolve(std::move(host), port, loop);

            if (!_policy.permitsLookup(host))
                co_return std::unexpected { core::net::makeNetError(
                    core::net::NetErrorCode::PermissionDenied,
                    0,
                    std::format("the network policy does not allow to look up '{}'", host)) };

            auto slot = std::optional<LookupSlot> {};
            if (loop != nullptr)
                slot.emplace(co_await _gate->enter(loop));
            auto answer = co_await _inner->resolve(host, port, loop);
            if (!answer)
                co_return answer;

            // A lookup never returns an IPv4-mapped address (D2).
            std::erase_if(*answer, [](core::net::ResolvedEndpoint const& endpoint) {
                auto const address = core::net::toIpSocketAddress(endpoint);
                return address && isIpv4Mapped(*address);
            });
            if (answer->empty())
                co_return std::unexpected { core::net::makeNetError(
                    core::net::NetErrorCode::NameNotFound,
                    0,
                    std::format("'{}' has no address but IPv4-mapped ones", host)) };
            co_return answer;
        }

      private:
        core::net::IAsyncAddressResolver* _inner;
        NetworkPolicy _policy;
        LookupGate* _gate;
    };
} // namespace

std::unique_ptr<core::net::IAsyncAddressResolver> makePolicedResolver(core::net::IAsyncAddressResolver& inner,
                                                                      NetworkPolicy policy,
                                                                      LookupGate& gate)
{
    return std::make_unique<PolicedResolver>(inner, std::move(policy), gate);
}

} // namespace isoline::wasi::policy
