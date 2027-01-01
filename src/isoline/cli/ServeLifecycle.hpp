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
#include <string>
#include <string_view>

#include <isoline/cli/VerbArguments.hpp>

// `isoline serve`'s lifecycle (P14b D9, Task 15): connections served until the operator asks the process to
// end, then a drain. Apart from the verb, so that it is tested in-process over a loopback listener, a handler
// of the test's and injected termination requests.
namespace isoline::cli
{

/// The requests' stores, as the drain ends them. A request counts from the moment it asks for a store until
/// nothing of that store is left, whatever became of its connection: waiting for one, its store being made,
/// running, or in its grace. On the loop's thread.
class IServedStores
{
  public:
    IServedStores() = default;
    virtual ~IServedStores() = default;
    IServedStores(IServedStores const&) = delete;
    IServedStores& operator=(IServedStores const&) = delete;
    IServedStores(IServedStores&&) = delete;
    IServedStores& operator=(IServedStores&&) = delete;

    /// The drain began: past @p timeout from now no request gets a store, and a guest that holds the loop's
    /// thread is interrupted, whatever deadline it had, since end() cannot be called meanwhile. Every other
    /// request and store is left to end().
    /// @param timeout The drain timeout.
    virtual void drainWithin(std::chrono::milliseconds timeout) = 0;

    /// The drain ran out: refuses every request that waits for a store or asks for one from now on, and
    /// interrupts every store. count() falls to 0 on the loop's next turns.
    virtual void end() = 0;

    /// The requests that wait for a store or hold one.
    [[nodiscard]] virtual std::size_t count() const = 0;

    /// The stores the drain's end interrupted.
    [[nodiscard]] virtual std::size_t interrupted() const = 0;
};

/// How serve holds and ends its connections, fixed when it starts.
struct ServeLifecycleOptions
{
    /// The connections served at once: a further one waits in the listener's backlog, unaccepted, until one
    /// of them closes. At least 1.
    uint32_t maxConnections = 1024;
    /// How long in-flight requests, and the stores that outlive them, may take to finish once termination was
    /// asked; past it, every connection still open is closed and every store ended.
    std::chrono::milliseconds drainTimeout { 10'000 };
    /// How each connection is served (its timeouts and limits). Its admission is not used: maxConnections
    /// bounds the connections, by not accepting.
    core::http::HttpServerOptions http {};
    /// The requests' stores, which the drain waits for and ends beside the connections: a store may run on
    /// once its response ended and its connection closed. Outlives the serve; null: there are none.
    IServedStores* stores = nullptr;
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
    std::size_t interrupted = 0;     ///< Stores interrupted then (IServedStores::interrupted()).
};

/// Serves @p listener's connections with @p handler until @p termination answers (D9): then it stops
/// accepting (the listener is closed), closes the idle keep-alive connections at once, lets the requests in
/// flight and the stores that outlive them finish within the drain timeout, each connection closed once its
/// response is written, and closes what remains at the timeout. A failed wait for a termination request ends
/// the serve as an Interrupt would. Runs on @p loop's thread; every argument outlives the task.
///
/// It returns once no connection, no call of @p handler and no store is left, and not before, so that
/// nothing uses what the caller lent it afterwards. Past the drain timeout only what a closed connection and
/// an interrupted store leave to do is waited for: a handler must return, and the body of a response it
/// returned must end, once their connection is closed and their store ended.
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
