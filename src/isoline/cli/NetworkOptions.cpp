// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/NetworkOptions.hpp>

#include <format>
#include <utility>
#include <vector>

namespace isoline::cli
{

namespace
{
    /// The words `--tls-trust` takes for the operating system's store.
    constexpr auto SystemTrust = std::string_view { "system" };
} // namespace

std::expected<wasi::policy::NetworkPolicy, std::string> networkPolicyFrom(VerbArguments const& arguments)
{
    auto rules = std::vector<wasi::policy::NetworkRule> {};
    auto lookups = std::vector<wasi::policy::LookupRule> {};
    auto inherit = false;
    for (auto const& row: NetworkOptionRows)
    {
        auto const flag = rowOf(row.option).name;
        auto const failed = [flag](std::string_view value, std::string const& why) {
            return std::unexpected { std::format("--{} {}: {}", flag, value, why) };
        };
        switch (row.grant)
        {
            case NetworkGrant::Inherit: inherit = inherit || arguments.isGiven(row.option); break;
            case NetworkGrant::Rule:
                for (auto const& value: arguments.values(row.option))
                {
                    // A Rule row names its operation (NetworkOptionRows).
                    auto rule = wasi::policy::parseNetworkRule(
                        row.operation.value_or(wasi::policy::NetworkOperation::Connect), value);
                    if (!rule)
                        return failed(value, rule.error());
                    rules.push_back(*rule);
                }
                break;
            case NetworkGrant::Lookup:
                for (auto const& value: arguments.values(row.option))
                {
                    auto rule = wasi::policy::parseLookupRule(value);
                    if (!rule)
                        return failed(value, rule.error());
                    lookups.push_back(std::move(*rule));
                }
                break;
        }
    }
    if (inherit)
        return wasi::policy::NetworkPolicy::allowAll();
    return wasi::policy::NetworkPolicy { std::move(rules), std::move(lookups) };
}

std::expected<wasi::http::TlsSettings, std::string> tlsSettingsFrom(VerbArguments const& arguments)
{
    auto const value = arguments.value(VerbOption::TlsTrust);
    if (value == SystemTrust)
        return wasi::http::TlsSettings { .trust = wasi::http::TrustSource::System };
    if (value.empty())
        return std::unexpected { std::string {
            "--tls-trust: no file given (system, or a PEM file's path)" } };
    return wasi::http::TlsSettings { .trust = wasi::http::TrustSource::PemFile,
                                     .pemFile = std::filesystem::path { std::string { value } } };
}

} // namespace isoline::cli
