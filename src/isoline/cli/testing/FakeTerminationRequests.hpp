// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/NetError.hpp>
#include <core/net/TerminationRequests.hpp>

#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>

// The operator's requests to end the process, made by a test: never a signal to its own process.
namespace isoline::cli::testing
{

/// Termination requests the test makes: what `waitForRequest` answers once asked.
class FakeTerminationRequests final: public core::net::ITerminationRequests
{
  public:
    explicit FakeTerminationRequests(core::net::EventLoop& loop) noexcept: _loop { &loop } {}

    /// Makes @p request.
    void ask(core::net::TerminationRequest request) { _requests.push_back(request); }

    /// Whether every request made was heard: what waited for it has run on.
    [[nodiscard]] bool isHeard() const noexcept { return _requests.empty(); }

    [[nodiscard]] core::async::Task<std::expected<core::net::TerminationRequest, core::net::NetError>>
    waitForRequest() override
    {
        while (_requests.empty())
            co_await _loop->delay(std::chrono::milliseconds { 1 });
        auto const request = _requests.front();
        _requests.pop_front();
        co_return request;
    }

    void acknowledge() noexcept override { ++acknowledged; }

    std::size_t acknowledged = 0; ///< acknowledge()'s calls.

  private:
    core::net::EventLoop* _loop;
    std::deque<core::net::TerminationRequest> _requests;
};

} // namespace isoline::cli::testing
