// SPDX-License-Identifier: Apache-2.0
// The client TLS context of a TLS build (ISOLINE_WITH_TLS, D8): core-cpp's verifying context over the
// system's trust store or one PEM file. ClientTlsNone.cpp is the build without TLS; CMake picks one.
#include <core/async/Offload.hpp>
#include <core/net/Tls.hpp>
#include <core/net/TrustStore.hpp>

#include <utility>

#include <isoline/wasi/http/HostClient.hpp>

namespace isoline::wasi::http
{

namespace
{
    /// What every client context is built with (D8): TLS 1.2 at least, ALPN `http/1.1`.
    [[nodiscard]] core::net::TlsClientOptions clientOptions()
    {
        return core::net::TlsClientOptions { .minimumVersion = core::net::TlsVersion::Tls12,
                                             .alpn = { "http/1.1" } };
    }
} // namespace

bool hasTls() noexcept
{
    return true;
}

core::async::Task<std::expected<std::shared_ptr<core::net::ITlsContext>, std::string>> makeClientTls(
    TlsSettings settings, TlsServices services)
{
    using Result = std::expected<std::shared_ptr<core::net::ITlsContext>, std::string>;
    switch (settings.trust)
    {
        case TrustSource::System:
            co_return co_await core::net::makeSystemTlsClientContext(
                &services.files, &services.environment, &services.home, &services.blocking, clientOptions());
        case TrustSource::PemFile: break;
    }
    auto const* const files = &services.files;
    auto const path = settings.pemFile;
    auto pem = co_await core::async::offload(
        &services.home, &services.blocking, [files, path] { return files->readFile(path); });
    if (!pem)
        co_return Result { std::unexpect, "--tls-trust " + path.string() + ": " + pem.error() };
    auto anchors = core::net::trustAnchorsFromPem(*pem);
    if (!anchors)
        co_return Result { std::unexpect, "--tls-trust " + path.string() + ": " + anchors.error() };
    auto context =
        core::net::makeTlsClientContext(core::net::TrustSource { std::move(*anchors) }, clientOptions());
    if (!context)
        co_return Result { std::unexpect, "--tls-trust " + path.string() + ": " + context.error() };
    co_return std::move(*context);
}

} // namespace isoline::wasi::http
