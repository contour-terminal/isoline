// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/Session.hpp>
#include <isoline/dap/testing/ManualWaitClock.hpp>
#include <isoline/dap/testing/MemoryStream.hpp>
#include <isoline/dap/testing/Programs.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/FormatterRules.hpp>
#include <isoline/testing/JoiningThread.hpp>

namespace isoline::dap::testing
{

/// The client of a session in this process, and the session with its three threads. It waits for what it
/// expects, never for a time: a message that does not come fails the test.
class Editor
{
  public:
    /// What of a session a test sets.
    struct Options
    {
        std::size_t capacity = std::numeric_limits<std::size_t>::max(); ///< MemoryStream's.
        Limits limits {};                                               ///< The session's.
        std::function<void()> whileLoading {};                          ///< ProgramLauncher's.
        json::Object client {}; ///< More for `initialize`: what the client can do.
        std::vector<symbols::FormatterRules> embedderRules {}; ///< SessionOptions::embedderRules.
        std::function<void()>
            beforeRun {}; ///< Called on the guest's thread before Session::run(), where set.
    };

    Editor(): Editor { Options {} } {}
    explicit Editor(Options options);

    Editor(Editor const&) = delete;
    Editor(Editor&&) = delete;
    Editor& operator=(Editor const&) = delete;
    Editor& operator=(Editor&&) = delete;

    /// Hangs up, where the test has not, and waits for the threads.
    ~Editor();

    /// Sends a request.
    /// @return Its number.
    int64_t send(std::string_view command, json::Value arguments = json::Object {});

    /// Waits for the next message for which @p isIt holds, and leaves the others for later.
    /// @param what What it is, for a test that fails.
    [[nodiscard]] json::Value await(std::string_view what,
                                    std::function<bool(json::Value const&)> const& isIt);

    /// Waits for the response to the request @p seq.
    [[nodiscard]] json::Value response(int64_t seq);

    /// Sends a request and waits for its response.
    [[nodiscard]] json::Value ask(std::string_view command, json::Value arguments = json::Object {});

    /// Waits for the next event @p name, and gives its body.
    [[nodiscard]] json::Value event(std::string_view name);

    /// Waits for output of the program, or the console's, until it holds @p text.
    void awaitOutput(std::string_view category, std::string_view text);

    /// Whether an event @p name has come that no call took.
    [[nodiscard]] bool hasEvent(std::string_view name);

    /// Every message that has come and no call took.
    [[nodiscard]] std::vector<json::Value> rest();

    /// Launches @p program and waits until it can be configured.
    void launch(std::string_view program, json::Object arguments = {});

    /// Launches @p program and lets it run.
    void run(std::string_view program, json::Object arguments = {});

    /// Lets the guest `works.wat` finish its work.
    void finishWork() noexcept { _launcher.isAtWork = false; }

    /// Has the clock of a component go on by a second at its next turn, which ends the sleep of `command
    /// sleep`.
    void endSleep() noexcept { _launcher.isSleepOver = true; }

    /// The client sends no more, and reads on.
    void hangUp() { stream.finish(); }

    /// Whether Session::run() has returned.
    [[nodiscard]] bool isRunOver() const noexcept { return _isRunOver; }

    /// Waits until the session's threads are gone.
    /// @return Why it ended.
    [[nodiscard]] SessionEnd join();

    /// What SessionOutcome::reason said, after join().
    [[nodiscard]] std::string const& reason() const noexcept { return _end.reason; }

    MemoryStream stream;      ///< Between the client and the session.
    ManualWaitClock clock {}; ///< The session's time.

  private:
    /// Takes the messages that came into _unread.
    /// @param most How long to wait for one.
    void take(std::chrono::seconds most);

    json::Object _client; ///< Options::client.
    ProgramLauncher _launcher {};
    Session _session;
    SessionOutcome _end {};
    std::atomic<bool> _isRunOver { false };
    std::string _received {};           ///< Read, and no whole message yet.
    std::deque<json::Value> _unread {}; ///< Those that came and no call took.
    int64_t _sent = 0;
    std::vector<isoline::testing::JoiningThread> _threads {};
};

/// The arguments of a request about the thread 1.
[[nodiscard]] json::Object threadOne();

/// Whether @p message is a response that says yes.
[[nodiscard]] bool isSuccess(json::Value const& message);

/// The text of the member at the end of @p path in @p value; "?" where there is none.
[[nodiscard]] std::string textAt(json::Value const& value, std::vector<std::string_view> const& path);

} // namespace isoline::dap::testing
