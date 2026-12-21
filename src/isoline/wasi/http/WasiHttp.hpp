// SPDX-License-Identifier: Apache-2.0
#pragma once
// The wasi:http host (P14b, isoline_wasi_http): `wasi:http/types` over core::http, beside a WasiHost whose
// services, limits and resource types it shares. The only WASI target that links core::http (and, under
// ISOLINE_WITH_TLS, core::net_tls).

#include <core/http/Framing.hpp>

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/generated/http/types.hpp>
#include <isoline/wasi/http/Bodies.hpp>
#include <isoline/wasi/http/HostClient.hpp>
#include <isoline/wasi/http/HostMessages.hpp>

namespace isoline::wasi::http
{

/// What the wasi:http host is built over, beside the WasiHost's services. Each reference outlives the host.
struct WasiHttpServices
{
    core::net::IConnector& connector;      ///< The policed connector the client dials through (D3).
    policy::DialRefusals& refusals;        ///< Where that connector records a denied destination.
    core::net::ITlsContext* tls = nullptr; ///< The client TLS context (makeClientTls()); null: `https` fails.
    core::http::HttpClientOptions
        client {};                    ///< The client's pool and default deadlines; its limits are @c limits.
    core::http::HttpLimits limits {}; ///< The bounds of every message and fields (D5).
};

/// The implementation of `wasi:http/types`' constructors and static functions.
class HostHttpTypes final: public generated::http::types::IHost
{
  public:
    /// @param host The WasiHost whose services, limits and resource types it uses (outlives it).
    /// @param http The wasi:http services.
    HostHttpTypes(WasiHost const& host, WasiHttpServices http);

    [[nodiscard]] typed::HostResult<std::unique_ptr<generated::http::types::IFields>> makeFields(
        typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<std::expected<typed::Own<generated::http::types::IFields>, HeaderError>>
    fieldsFromList(typed::HostCall& call,
                   std::vector<std::tuple<FieldName, FieldValue>> entries) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::tuple<typed::Own<generated::http::types::IRequest>,
                   component::api::HostFuture<std::expected<typed::Unit, ErrorCode>>>>
    requestNew(typed::HostCall& call,
               typed::Own<generated::http::types::IFields> headers,
               std::optional<typed::PassedStream<uint8_t>> contents,
               typed::PassedFuture<std::expected<std::optional<typed::Own<generated::http::types::IFields>>,
                                                 ErrorCode>> trailers,
               std::optional<typed::Own<generated::http::types::IRequestOptions>> options) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::tuple<component::api::HostStream<uint8_t>,
                   component::api::HostFuture<
                       std::expected<std::optional<typed::Own<generated::http::types::IFields>>, ErrorCode>>>>
    requestConsumeBody(typed::HostCall& call,
                       typed::Own<generated::http::types::IRequest> thisParameter,
                       typed::PassedFuture<std::expected<typed::Unit, ErrorCode>> res) noexcept override;
    [[nodiscard]] typed::HostResult<std::unique_ptr<generated::http::types::IRequestOptions>>
    makeRequestOptions(typed::HostCall& call) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::tuple<typed::Own<generated::http::types::IResponse>,
                   component::api::HostFuture<std::expected<typed::Unit, ErrorCode>>>>
    responseNew(typed::HostCall& call,
                typed::Own<generated::http::types::IFields> headers,
                std::optional<typed::PassedStream<uint8_t>> contents,
                typed::PassedFuture<std::expected<std::optional<typed::Own<generated::http::types::IFields>>,
                                                  ErrorCode>> trailers) noexcept override;
    [[nodiscard]] typed::HostResult<
        std::tuple<component::api::HostStream<uint8_t>,
                   component::api::HostFuture<
                       std::expected<std::optional<typed::Own<generated::http::types::IFields>>, ErrorCode>>>>
    responseConsumeBody(typed::HostCall& call,
                        typed::Own<generated::http::types::IResponse> thisParameter,
                        typed::PassedFuture<std::expected<typed::Unit, ErrorCode>> res) noexcept override;

    /// The message handles' environment.
    [[nodiscard]] MessageEnvironment const& environment() const noexcept { return _environment; }

  private:
    /// A guest's body as request.new and response.new adopt it, and its result future.
    struct AdoptedBody
    {
        GuestBody body;                                ///< The body.
        component::api::HostFuture<BodyResult> result; ///< The guest's result future.
    };

    /// Takes the guest's @p headers (an own): their shared entries.
    [[nodiscard]] typed::HostResult<std::shared_ptr<FieldsData>> releasedHeaders(
        typed::HostCall& call, typed::Own<generated::http::types::IFields>& headers) const;

    /// Adopts the guest's @p contents and @p trailers, and makes the result future.
    [[nodiscard]] typed::HostResult<AdoptedBody> adoptedBody(
        typed::HostCall& call,
        std::optional<typed::PassedStream<uint8_t>> const& contents,
        typed::PassedFuture<TrailersResult> const& trailers);

    /// Hands @p body to the guest (consume-body), its @p res resolving the body's result.
    [[nodiscard]] typed::HostResult<ConsumedStreams> consumed(typed::HostCall& call,
                                                              MessageBody body,
                                                              typed::PassedFuture<BodyResult> const& res);

    WasiHost const* _host;
    MessageEnvironment _environment;
};

/// The wasi:http host: defines its interfaces on a linker.
class WasiHttp
{
  public:
    /// @param host The WasiHost whose services, limits and resource types it shares (outlives it, and every
    ///             linker it defines on).
    /// @param http The wasi:http services.
    WasiHttp(WasiHost const& host, WasiHttpServices http);

    /// Defines `wasi:http/types` and `wasi:http/client` on @p linker.
    /// @return Nothing; or the linker's refusal (a name defined twice).
    [[nodiscard]] std::expected<void, component::api::LinkerError> define(
        component::api::Linker& linker) const;

    /// Defines the middleware world's imported `wasi:http/handler` on @p linker (D9): its `handle` sends the
    /// request through client(), under the WasiHost's policy.
    /// @return Nothing; or the linker's refusal (a name defined twice).
    [[nodiscard]] std::expected<void, component::api::LinkerError> defineForwardingHandler(
        component::api::Linker& linker) const;

    /// The client every store of the WasiHost sends through (D2: one pool per WasiHost).
    [[nodiscard]] HostClient& client() const noexcept { return *_client; }

    /// The WasiHost it shares.
    [[nodiscard]] WasiHost const& host() const noexcept { return *_host; }

    /// The message handles' environment.
    [[nodiscard]] MessageEnvironment const& environment() const noexcept { return _environment; }

  private:
    WasiHost const* _host;
    WasiHttpServices _http;
    MessageEnvironment _environment;
    std::shared_ptr<HostClient> _client;
};

} // namespace isoline::wasi::http
