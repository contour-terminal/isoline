// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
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

/// Loads the guests of Programs.cpp: the launch's `program` is one's name. One that ends in `.wasm` is of
/// tests/debug-guests/, or several, as `one+other.wasm`, that run one behind the other; the launch's
/// `sourceMap` has a directory for each of the debug information that the client has elsewhere, and its
/// `formatters` the text of each rule file by its path.
class ProgramLauncher final: public ILauncher
{
  public:
    [[nodiscard]] std::expected<Loaded, LaunchError> load(json::Value const& arguments,
                                                          debug::Debugger& debugger,
                                                          IOutputSink& output) override;

    /// Called on the guest's thread as it begins to load, where set.
    std::function<void()> whileLoading {};

    /// Whether the guest `works.wat` still works.
    std::atomic<bool> isAtWork { true };

    /// Whether the clock of a component goes on by a second at its next turn. It stands still otherwise.
    std::atomic<bool> isSleepOver { false };
};

} // namespace isoline::dap::testing
