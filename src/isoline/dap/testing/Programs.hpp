// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <string_view>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/json/Value.hpp>

/// @file
/// The guests of the session's tests, core modules and components, and a launcher that knows them by name.
/// They run on the real engine. Nothing here uses the test framework's checks: it runs on the guest's thread,
/// where a failure is thrown, and the client is told.

namespace isoline::dap::testing
{

/// What wakes a guest that waits for the host.
class Wakeup
{
  public:
    /// Ends the wait in progress, or the next.
    void ring() noexcept;

    /// Waits for ring().
    void wait();

  private:
    /// Whether it was rung since the last wait.
    enum class State : uint8_t
    {
        Quiet,
        Rung,
    };

    std::mutex _mutex;                ///< Guards _state.
    std::condition_variable _changed; ///< Notified by ring().
    State _state = State::Quiet;
};

/// Loads the guests of Programs.cpp: the launch's `program` is one's name.
class ProgramLauncher final: public ILauncher
{
  public:
    [[nodiscard]] std::expected<Loaded, LaunchError> load(json::Value const& arguments,
                                                          debug::Debugger& debugger,
                                                          IOutputSink& output) override;

    /// Called on the guest's thread as it begins to load, where set.
    std::function<void()> whileLoading {};
};

} // namespace isoline::dap::testing
