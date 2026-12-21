// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include <isoline/cli/VerbArguments.hpp>
#include <isoline/wasi/http/HostClient.hpp>
#include <isoline/wasi/policy/NetworkPolicy.hpp>

// The network a component is granted (P14b D10): nothing, unless the command line allows it row by row. `run`
// and the guest side of `serve` read the same flags.
namespace isoline::cli
{

/// What a network flag grants.
enum class NetworkGrant : uint8_t
{
    Rule,    ///< One NetworkRule of its operation per value (`--allow-connect`, `--allow-bind`,
             ///< `--allow-listen`).
    Lookup,  ///< One LookupRule per value (`--allow-lookup`).
    Inherit, ///< Everything (`--inherit-network`, wasmtime's flag of that name).
};

/// One network flag: the option, what it grants, and, for a Rule, the operation its rules admit.
struct NetworkOptionRow
{
    VerbOption option;                                          ///< The flag.
    NetworkGrant grant;                                         ///< What it grants.
    std::optional<wasi::policy::NetworkOperation> operation {}; ///< A Rule's operation; none otherwise.
};

/// The network flags (D10). Adding one is adding a row, and naming its option in the verbs that take it.
inline constexpr auto NetworkOptionRows = std::to_array<NetworkOptionRow>({
    { .option = VerbOption::AllowConnect,
      .grant = NetworkGrant::Rule,
      .operation = wasi::policy::NetworkOperation::Connect },
    { .option = VerbOption::AllowBind,
      .grant = NetworkGrant::Rule,
      .operation = wasi::policy::NetworkOperation::Bind },
    { .option = VerbOption::AllowListen,
      .grant = NetworkGrant::Rule,
      .operation = wasi::policy::NetworkOperation::Listen },
    { .option = VerbOption::AllowLookup, .grant = NetworkGrant::Lookup },
    { .option = VerbOption::InheritNetwork, .grant = NetworkGrant::Inherit },
});

/// The network policy the command line grants (D10): every rule of NetworkOptionRows, default deny;
/// `--inherit-network` allows everything, whatever else is given.
/// @param arguments The verb's command line.
/// @return The policy; or a sentence naming the flag, its value and what is wrong with it.
[[nodiscard]] std::expected<wasi::policy::NetworkPolicy, std::string> networkPolicyFrom(
    VerbArguments const& arguments);

/// What a component's TLS connections trust (`--tls-trust`, D8): `system` for the operating system's store,
/// anything else the path of a PEM file. There is no value that turns verification off.
/// @param arguments The verb's command line.
/// @return The settings; or a sentence saying what is wrong (an empty path).
[[nodiscard]] std::expected<wasi::http::TlsSettings, std::string> tlsSettingsFrom(
    VerbArguments const& arguments);

} // namespace isoline::cli
