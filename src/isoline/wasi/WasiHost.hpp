// SPDX-License-Identifier: Apache-2.0
#pragma once
// The WASI host (P14a D8): one per process, shared by every store it serves. It defines the interfaces this
// build implements on a Linker; each store gets its own WasiContext as its embedder state.

#include <expected>
#include <memory>

#include <isoline/component/api/Linker.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/generated/ResourceTypes.hpp>

namespace isoline::wasi
{

/// The WASI host over injected services (D8).
class WasiHost
{
  public:
    /// The host over @p services (which outlive it and every store it serves) with @p limits; makes the
    /// world's resource types once.
    WasiHost(WasiServices services, WasiLimits limits);

    /// Defines every interface of the union world this build implements on @p linker (P14a: wasi:random,
    /// wasi:clocks, wasi:cli and wasi:filesystem, and the WASI 0.2.9 interfaces of D13's exception,
    /// compat::wasi029Rows(); never wasi:sockets or wasi:http, whose imports stay unsatisfied, D13). Every
    /// definition reaches the host's implementations through shares, so @p linker may outlive the host.
    /// @return Nothing; or the linker's refusal (a name defined twice).
    [[nodiscard]] std::expected<void, component::api::LinkerError> define(
        component::api::Linker& linker) const;

    /// The world's resource types, which every store's instances share.
    [[nodiscard]] generated::ResourceTypes const& resourceTypes() const noexcept { return *_types; }

    /// The services.
    [[nodiscard]] WasiServices const& services() const noexcept { return _services; }

    /// The caps.
    [[nodiscard]] WasiLimits const& limits() const noexcept { return _limits; }

  private:
    /// Defines wasi:cli's imports.
    [[nodiscard]] std::expected<void, component::api::LinkerError> defineCli(
        component::api::Linker& linker) const;

    WasiServices _services;
    WasiLimits _limits;
    std::shared_ptr<generated::ResourceTypes const> _types;
};

} // namespace isoline::wasi
