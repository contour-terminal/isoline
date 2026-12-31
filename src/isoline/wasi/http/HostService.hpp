// SPDX-License-Identifier: Apache-2.0
#pragma once
// The wasi:http service and middleware worlds (P14b D9, Task 14). A core::http handler serves each request
// with a fresh store of the service component: the request handed to the guest's `wasi:http/handler#handle`
// export as an immutable request (scheme http, authority from `Host`, body read on demand), the response it
// returns streamed back as the guest writes it. A trap before the response head is a 500 for that store
// only; one after it aborts the connection, never a 500. A middleware's imported `handler#handle` is the
// client's `send`, under the WasiHost's policy. The store's end of life after the response (grace,
// lockdown) is `serve`'s (Task 16).

#include <core/async/Task.hpp>
#include <core/http/HttpServer.hpp>
#include <core/http/Message.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/generated/http/handler.hpp>
#include <isoline/wasi/http/ErrorMapping.hpp>
#include <isoline/wasi/http/HostClient.hpp>
#include <isoline/wasi/http/HostMessages.hpp>

namespace isoline::wasi::http
{

class WasiHttp;

/// Who ends a store's grace after its response (ServiceOptions::postResponseGrace).
enum class GraceEnd : uint8_t
{
    ByLoop = 0, ///< The handler lets the store go once the grace has passed by the loop's clock.
    ByLease,    ///< The lease interrupts the store when its grace is over; the handler keeps it until then.
};

/// What an embedder ties to the life of a request's store (`serve`'s admission slot and deadline, Task 16):
/// destroyed after the store.
class IRequestLease
{
  public:
    IRequestLease() = default;
    virtual ~IRequestLease() = default;
    IRequestLease(IRequestLease const&) = delete;
    IRequestLease& operator=(IRequestLease const&) = delete;
    IRequestLease(IRequestLease&&) = delete;
    IRequestLease& operator=(IRequestLease&&) = delete;

    /// The response's body was sent to its end (or cut off): the store runs on for at most @p grace, then
    /// goes. Called on the loop's thread, once at most.
    /// @param grace How long the store may still run (ServiceOptions::postResponseGrace).
    virtual void responseEnded(std::chrono::milliseconds grace) noexcept = 0;

    /// Who ends the store's grace. A lease that answers ByLease must interrupt the store
    /// (ComponentStore::interrupter()) at some time after responseEnded(): nothing else ends a store whose
    /// threads never do. `serve`'s does, since it counts only the time the store could run.
    [[nodiscard]] virtual GraceEnd graceEnd() const noexcept { return GraceEnd::ByLoop; }

    /// A turn of the store begins: a call into it that runs its guest (`handle`'s start, a tick), holding the
    /// loop's thread until turnEnded(). No other store runs meanwhile, so `serve` stops their deadlines (a
    /// guest spinning in its turn holds the thread until its own deadline). Called on the loop's thread.
    virtual void turnStarted() noexcept = 0;

    /// The turn turnStarted() began ended. Called on the loop's thread, once per turnStarted().
    virtual void turnEnded() noexcept = 0;
};

/// One request's store and the service component's instance in it (D9).
struct RequestStore
{
    std::shared_ptr<IRequestLease> lease {}; ///< Ends after the store (declared first); none: nothing tied.
    std::unique_ptr<component::api::ComponentStore> store; ///< The store, its WasiContext the embedder's.
    component::api::ComponentInstance instance;            ///< The instance, of a linker with wasi:http.
};

/// Why a request got no store: the status it is answered with (503 when `serve` has no room), and why.
struct StoreRefusal
{
    uint16_t status = 500; ///< The response's status.
    std::string reason {}; ///< What went wrong, for a diagnostic.
};

/// How a service's requests are served (D9).
struct ServiceOptions
{
    /// How long a store may run on after its response's body ended, for the guest's tasks that outlive
    /// `handle`; then it goes, whatever still runs in it. Zero: at once.
    std::chrono::milliseconds postResponseGrace { 0 };
};

/// Makes the store each request is served by (D9: a fresh one per request).
class IRequestStoreFactory
{
  public:
    IRequestStoreFactory() = default;
    virtual ~IRequestStoreFactory() = default;
    IRequestStoreFactory(IRequestStoreFactory const&) = delete;
    IRequestStoreFactory& operator=(IRequestStoreFactory const&) = delete;
    IRequestStoreFactory(IRequestStoreFactory&&) = delete;
    IRequestStoreFactory& operator=(IRequestStoreFactory&&) = delete;

    /// A new store with the service component instantiated in it. Called on the loop's thread.
    /// @return It; or why not, and the status the request is answered with.
    [[nodiscard]] virtual core::async::Task<std::expected<RequestStore, StoreRefusal>> create() = 0;
};

/// One `error-code` case a guest's `handle` may return, and the status it is answered with.
struct ResponseStatusRow
{
    std::string_view label; ///< The case's label.
    uint16_t status = 500;  ///< The status.
};

/// The cases answered other than 500 (D9): a destination or connection that failed is a bad gateway, a
/// timeout a gateway timeout.
inline constexpr auto ResponseStatusRows = std::to_array<ResponseStatusRow>({
    { .label = "DNS-timeout", .status = 504 },
    { .label = "DNS-error", .status = 502 },
    { .label = "destination-not-found", .status = 502 },
    { .label = "destination-unavailable", .status = 502 },
    { .label = "destination-IP-prohibited", .status = 502 },
    { .label = "destination-IP-unroutable", .status = 502 },
    { .label = "connection-refused", .status = 502 },
    { .label = "connection-terminated", .status = 502 },
    { .label = "connection-timeout", .status = 504 },
    { .label = "connection-read-timeout", .status = 504 },
    { .label = "connection-write-timeout", .status = 504 },
    { .label = "connection-limit-reached", .status = 502 },
    { .label = "HTTP-response-timeout", .status = 504 },
});
static_assert(std::ranges::all_of(ResponseStatusRows,
                                  [](ResponseStatusRow const& row) {
                                      return caseIndexOf<ErrorCode>(row.label)
                                             < std::variant_size_v<ErrorCode>;
                                  }),
              "every ResponseStatusRows row must name an error-code case");

/// The status a guest's `err(error)` is answered with: its ResponseStatusRows row's, else 500.
[[nodiscard]] uint16_t responseStatusOf(ErrorCode const& error) noexcept;

/// The guest's request of an incoming @p head (D9): its method (MethodRows, else `other`), its target as the
/// path with query, scheme `http`, and the `Host` field as the authority (none without one).
[[nodiscard]] RequestLine requestLineOf(core::http::RequestHead const& head);

/// A core::http handler serving each request with a fresh store and the guest's `wasi:http/handler#handle`
/// export (D9); the WasiHost's recorder sees the export reached, once per request.
class ComponentHttpHandler final: public core::http::IHttpHandler
{
  public:
    /// @param http The wasi:http host every store's linker was defined with (outlives it).
    /// @param stores Makes each request's store (outlives it).
    /// @param options How the requests are served.
    ComponentHttpHandler(WasiHttp const& http,
                         IRequestStoreFactory& stores,
                         ServiceOptions options = {}) noexcept;

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::OutgoingResponse>> handle(
        core::http::IncomingRequest request) override;

  private:
    WasiHttp const* _http;
    IRequestStoreFactory* _stores;
    ServiceOptions _options;
};

/// The middleware's imported `wasi:http/handler#handle` (D9): the request sent by the client, under the
/// WasiHost's policy.
class ForwardingHandler final: public generated::http::handler::IHost
{
  public:
    /// @param client The WasiHost's client.
    explicit ForwardingHandler(std::shared_ptr<HostClient> client) noexcept: _client { std::move(client) } {}

    [[nodiscard]] core::async::Task<
        typed::HostResult<std::expected<typed::Own<generated::http::types::IResponse>, ErrorCode>>>
    handle(typed::HostCall call, typed::Own<generated::http::types::IRequest> request) override;

  private:
    std::shared_ptr<HostClient> _client;
};

} // namespace isoline::wasi::http
