// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/json/Value.hpp>

namespace isoline::cli::testing
{

/// An editor's side of a debug session, for the tests of `isoline debug`: it sends requests and waits for the
/// messages it expects. One that does not come throws, which fails the case.
class DebugClient
{
  public:
    /// The wire to the server.
    struct Wire
    {
        std::function<void(std::string_view)> send; ///< Sends bytes.
        /// Waits for bytes, and takes them; empty where none came in time, or none will.
        std::function<std::string()> receive;
    };

    /// @param wire The wire.
    explicit DebugClient(Wire wire): _wire { std::move(wire) } {}

    /// Sends a request.
    /// @return Its number.
    int64_t send(std::string_view command, json::Value arguments = json::Object {});

    /// Waits for the response to the request @p seq.
    [[nodiscard]] json::Value response(int64_t seq);

    /// Sends a request and waits for its response.
    [[nodiscard]] json::Value ask(std::string_view command, json::Value arguments = json::Object {});

    /// Sends a request and waits for its response.
    /// @return Whether it says yes.
    [[nodiscard]] bool asks(std::string_view command, json::Value arguments = json::Object {});

    /// Waits for the program to stop.
    /// @return Why it did.
    [[nodiscard]] std::string stopReason();

    /// Waits for the program's end.
    /// @return Its exit code; -1 where the event has none.
    [[nodiscard]] int64_t exitCode();

    /// Waits for the next event @p name.
    /// @return Its body.
    [[nodiscard]] json::Value event(std::string_view name);

    /// Begins the session, as every client does; what the server says to it is not looked at.
    void initialize();

    /// Initializes the session, launches a program and waits until it can be configured.
    /// @param arguments The launch's.
    /// @return The launch's number, whose response comes with configurationDone.
    int64_t launch(json::Object arguments);

    /// Initializes the session, launches a program and waits until it can be configured, or is refused.
    /// @param arguments The launch's.
    /// @return The refusal; none where it can be configured.
    [[nodiscard]] std::optional<json::Value> refusalOf(json::Object arguments);

    /// What the program ended with.
    struct End
    {
        int64_t exitCode = -1;  ///< `exited`'s.
        std::string output {};  ///< Every `stdout` of the program.
        std::string error {};   ///< Every `stderr`.
        std::string console {}; ///< Every note of the server.
    };

    /// Lets the program run, waits for its end and leaves.
    [[nodiscard]] End runToEnd();

    /// The output that came until now, by category, in the order it came.
    [[nodiscard]] std::string outputOf(std::string_view category) const;

  private:
    /// Waits for the next message for which @p isIt holds; the others are kept. @param what For a failure.
    [[nodiscard]] json::Value await(std::string_view what,
                                    std::function<bool(json::Value const&)> const& isIt);

    /// Takes what came into _unread.
    void take(std::string_view what);

    Wire _wire;
    std::string _received {};             ///< Read, and no whole message yet.
    std::deque<json::Value> _unread {};   ///< Messages no call took.
    std::vector<json::Value> _outputs {}; ///< The bodies of every `output` event.
    int64_t _sent = 0;
};

} // namespace isoline::cli::testing
