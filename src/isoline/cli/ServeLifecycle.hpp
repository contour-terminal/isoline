// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/http/HttpServer.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IListener.hpp>
#include <core/net/NetError.hpp>
#include <core/net/TerminationRequests.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>

#include <isoline/cli/VerbArguments.hpp>

// `isoline serve`'s lifecycle (P14b D9, Task 15): connections served until the operator asks the process to
// end, then a drain. Apart from the verb, so that it is tested in-process over a loopback listener, a handler
// of the test's and injected termination requests.
namespace isoline::cli
{

/// How serve holds and ends its connections, fixed when it starts.
struct ServeLifecycleOptions
{
    /// The connections served at once: a further one waits in the listener's backlog, unaccepted, until one
    /// of them closes. At least 1.
    uint32_t maxConnections = 1024;
    /// How long in-flight requests may take to finish once termination was asked; past it, every connection
    /// still open is closed.
    std::chrono::milliseconds drainTimeout { 10'000 };
    /// How each connection is served (its timeouts and limits). Its admission is not used: maxConnections
    /// bounds the connections, by not accepting.
    core::http::HttpServerOptions http {};
    /// What the drain timeout does beside closing the connections still open: `serve` interrupts every live
    /// store (Task 16). Returns how many it interrupted; none: nothing.
    std::function<std::size_t()> onDrainOverrun {};
};

/// Where serve listens (`--listen`): a host's address literal and a port, 0 for one the system picks.
struct ListenAddress
{
    std::string host;  ///< The address, without brackets (`127.0.0.1`, `::1`).
    uint16_t port = 0; ///< The port.
};

/// Parses `--listen`'s value: `ADDRESS:PORT`, an IPv6 address in brackets (`[::1]:8080`).
/// @param text The value.
/// @return The address; or what is wrong with it.
[[nodiscard]] std::expected<ListenAddress, std::string> parseListenAddress(std::string_view text);

/// Parses a size in bytes: a count and its unit, `B`, `KiB`, `MiB` or `GiB` (`64MiB`, `4GiB`).
/// @param text The value.
/// @return The bytes; or what is wrong with it.
[[nodiscard]] std::expected<uint64_t, std::string> parseByteSize(std::string_view text);

/// Parses a duration: a count and its unit, `ms`, `s` or `m` (`500ms`, `10s`, `1m`).
/// @param text The value.
/// @return The duration; or what is wrong with it.
[[nodiscard]] std::expected<std::chrono::milliseconds, std::string> parseDuration(std::string_view text);

/// The lifecycle `serve`'s command line asks for: `--max-connections` and `--drain-timeout` (D9).
/// @param arguments The command line.
/// @return The options; or a sentence naming the flag and what is wrong with its value.
[[nodiscard]] std::expected<ServeLifecycleOptions, std::string> serveLifecycleOptionsFrom(
    VerbArguments const& arguments);

/// How a serve ended.
struct ServeEnd
{
    core::net::TerminationRequest request = core::net::TerminationRequest::Interrupt; ///< What ended it.
    std::size_t closedIdle = 0;      ///< Idle keep-alive connections closed at once, when it was asked.
    std::size_t closedAtTimeout = 0; ///< Connections still busy at the drain timeout, closed then.
    std::size_t interrupted = 0;     ///< Stores ServeLifecycleOptions::onDrainOverrun interrupted then.
    /// Requests whose handler had not returned when the serve gave up waiting for them after the drain
    /// timeout (Task 16 interrupts them).
    std::size_t abandoned = 0;
};

/// Serves @p listener's connections with @p handler until @p termination answers (D9): then it stops
/// accepting (the listener is closed), closes the idle keep-alive connections at once, lets the requests in
/// flight finish within the drain timeout, each connection closed once its response is written, and closes
/// what remains at the timeout. A failed wait for a termination request ends the serve as an Interrupt would.
/// Runs on @p loop's thread; every argument outlives the task.
/// @param loop The loop every connection runs on.
/// @param listener The bound listener; closed by the serve once termination is asked.
/// @param handler Answers each request.
/// @param termination The operator's requests to end the process.
/// @param options The bounds.
/// @return How it ended.
[[nodiscard]] core::async::Task<ServeEnd> serveUntilTerminated(core::net::EventLoop* loop,
                                                               core::net::IListener* listener,
                                                               core::http::IHttpHandler* handler,
                                                               core::net::ITerminationRequests* termination,
                                                               ServeLifecycleOptions options);

} // namespace isoline::cli
