// SPDX-License-Identifier: Apache-2.0
// The client TLS context of a build without TLS (ISOLINE_WITH_TLS off, D8): none, so that an `https` request
// is `configuration-error`. ClientTls.cpp is the TLS build's; CMake picks one.
#include <isoline/wasi/http/HostClient.hpp>

namespace isoline::wasi::http
{

bool hasTls() noexcept
{
    return false;
}

core::async::Task<std::expected<std::shared_ptr<core::net::ITlsContext>, std::string>> makeClientTls(
    TlsSettings /*settings*/, TlsServices /*services*/)
{
    co_return std::shared_ptr<core::net::ITlsContext> {};
}

} // namespace isoline::wasi::http
