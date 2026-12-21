// SPDX-License-Identifier: Apache-2.0
#pragma once
// `wasi:http/client#send` (P14b D7, Task 13): a guest's request as a core::http request, sent by one
// core::http::HttpClient per WasiHost over the policed connector (D2, D3), and its answer as a response whose
// body the guest reads by `consume-body`. TLS through the client TLS context of the TlsSettings (D8).

#include <core/Environment.hpp>
#include <core/async/IExecutor.hpp>
#include <core/async/Task.hpp>
#include <core/http/HttpClient.hpp>
#include <core/http/Message.hpp>
#include <core/net/IConnector.hpp>
#include <core/net/ITlsContext.hpp>
#include <core/platform/FileSystem.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include <isoline/wasi/WasiHost.hpp>
#include <isoline/wasi/generated/http/client.hpp>
#include <isoline/wasi/http/HostMessages.hpp>
#include <isoline/wasi/policy/PolicedConnector.hpp>

namespace isoline::wasi::http
{

/// Where a client TLS context's trust comes from (D8, `--tls-trust`).
enum class TrustSource : uint8_t
{
    System,  ///< The operating system's trust store (`--tls-trust system`, the default).
    PemFile, ///< The certificates of one PEM file (`--tls-trust FILE`).
};

/// How the client TLS context is built (D8). There is no setting that turns verification off.
struct TlsSettings
{
    TrustSource trust = TrustSource::System; ///< Where the trust comes from.
    std::filesystem::path pemFile {};        ///< The PEM file, for TrustSource::PemFile.
};

/// What building the client TLS context reads through.
struct TlsServices
{
    core::platform::FileSystem const& files; ///< Where a PEM file and the system's bundles are read.
    core::Environment const& environment;    ///< `SSL_CERT_FILE` and `SSL_CERT_DIR`, for the system's store.
    core::async::IExecutor& home;            ///< Where the task resumes once the trust is read.
    core::async::IExecutor& blocking; ///< Where files are read and chains verified; outlives the context.
};

/// Whether this build can speak TLS: built with ISOLINE_WITH_TLS (D8). A bool, because it asks.
[[nodiscard]] bool hasTls() noexcept;

/// The client TLS context of @p settings (D8): TLS 1.2 at least, ALPN `http/1.1`, every connection verified
/// for the host its request named. Built without ISOLINE_WITH_TLS it is null, and an `https` request is
/// `configuration-error`.
/// @return The context (null without TLS); or why there is nothing to trust, naming the file that failed. A
///         failure is never an unverified context.
[[nodiscard]] core::async::Task<std::expected<std::shared_ptr<core::net::ITlsContext>, std::string>>
makeClientTls(TlsSettings settings, TlsServices services);

/// A `request-options` timeout as core::http's deadline: nanoseconds rounded up to milliseconds, `some(0)`
/// the shortest deadline there is (1 ms; core::http's zero means none, D7), none the client's default.
[[nodiscard]] std::chrono::milliseconds deadlineOf(std::optional<Duration> timeout,
                                                   std::chrono::milliseconds fallback) noexcept;

/// The network services of the client: one policed connector per WasiHost (D2).
struct ClientServices
{
    core::net::IConnector& connector; ///< The policed connector (policy::makePolicedConnector()).
    policy::DialRefusals& refusals;   ///< Where the policed connector records a denied destination.
    core::net::ITlsContext* tls =
        nullptr; ///< The client TLS context; null: `https` is `configuration-error`.
    core::http::HttpClientOptions options {}; ///< The pool and the default deadlines.
};

/// The implementation of `wasi:http/client`.
class HostClient final: public generated::http::client::IHost
{
  public:
    /// @param host The WasiHost whose loop, limits and resource types it uses (outlives it).
    /// @param environment The message handles' environment.
    /// @param services The connector, the refusals and the TLS context (each outlives it).
    HostClient(WasiHost const& host, MessageEnvironment environment, ClientServices services);

    /// Sends the guest's request (D7): its body streamed as the guest writes it, the response returned once
    /// the request is written and the response's head read.
    [[nodiscard]] core::async::Task<
        typed::HostResult<std::expected<typed::Own<generated::http::types::IResponse>, ErrorCode>>>
    send(typed::HostCall call, typed::Own<generated::http::types::IRequest> request) override;

    /// How many idle connections the client keeps for reuse.
    [[nodiscard]] std::size_t idleConnections() const noexcept { return _client.idleConnections(); }

  private:
    WasiHost const* _host;
    MessageEnvironment _environment;
    policy::DialRefusals* _refusals;
    core::http::HttpTimeouts _timeouts;
    core::http::HttpClient _client;
};

} // namespace isoline::wasi::http
