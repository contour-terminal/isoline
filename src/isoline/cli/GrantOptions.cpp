// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/GrantOptions.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <optional>
#include <utility>

namespace isoline::cli
{

namespace
{
    /// One option that grants a directory, and the access it grants.
    struct DirectoryOptionRow
    {
        VerbOption option;            ///< The option.
        wasi::DirectoryAccess access; ///< What the guest may do in the directory.
    };

    /// Every option that grants a directory: adding an access is adding a row.
    constexpr auto DirectoryOptionRows = std::to_array<DirectoryOptionRow>({
        { .option = VerbOption::Directory, .access = wasi::DirectoryAccess::ReadWrite },
        { .option = VerbOption::ReadOnlyDirectory, .access = wasi::DirectoryAccess::ReadOnly },
    });

    /// The grant `--<name> HOST[::GUEST]` gives.
    /// @param text The option's value.
    /// @param row The option's row.
    /// @return The grant; or why not.
    std::expected<wasi::DirectoryGrant, std::string> directoryGrantOf(std::string_view text,
                                                                      DirectoryOptionRow const& row)
    {
        auto const name = rowOf(row.option).name;
        auto const separator = text.find(GuestPathSeparator);
        auto const host = text.substr(0, separator);
        auto const guest =
            separator == std::string_view::npos ? host : text.substr(separator + GuestPathSeparator.size());
        if (host.empty())
            return std::unexpected { std::format("'{}' names no host directory (--{})", text, name) };
        if (guest.empty())
            return std::unexpected { std::format("'{}' names no guest path (--{})", text, name) };
        auto path = core::pathFromUtf8(host);
        if (!path)
            return std::unexpected { std::format("'{}' is no path (--{})", host, name) };
        return wasi::DirectoryGrant { .hostDirectory = std::move(*path),
                                      .guestPath = std::string { guest },
                                      .access = row.access };
    }

    /// The variable `--env NAME[=VALUE]` grants.
    /// @param text The option's value.
    /// @param environment The process's environment, or none.
    /// @return The variable; none for a NAME the environment does not have; or why not.
    std::expected<std::optional<wasi::EnvironmentVariable>, std::string> variableOf(
        std::string_view text, ::core::Environment const* environment)
    {
        auto const equals = text.find('=');
        auto const name = text.substr(0, equals);
        if (name.empty())
            return std::unexpected { std::format("'{}' names no variable (--env)", text) };
        if (equals != std::string_view::npos)
            return wasi::EnvironmentVariable { .name = std::string { name },
                                               .value = std::string { text.substr(equals + 1) } };
        auto value = environment == nullptr ? std::nullopt : environment->get(name);
        if (!value)
            return std::nullopt;
        return wasi::EnvironmentVariable { .name = std::string { name }, .value = std::move(*value) };
    }
} // namespace

std::optional<wasi::DirectoryAccess> accessOf(VerbOption option) noexcept
{
    auto const row = std::ranges::find(DirectoryOptionRows, option, &DirectoryOptionRow::option);
    return row == DirectoryOptionRows.end() ? std::nullopt : std::optional { row->access };
}

std::vector<std::string> guestArgumentsOf(VerbArguments const& arguments, std::string_view componentPath)
{
    auto const component = core::pathFromUtf8(componentPath);
    auto guest =
        std::vector { component ? core::pathToUtf8(component->filename()) : std::string { componentPath } };
    guest.insert(guest.end(), arguments.trailing.begin(), arguments.trailing.end());
    return guest;
}

std::expected<wasi::Grants, std::string> grantsFrom(VerbArguments const& arguments,
                                                    ::core::Environment const* environment,
                                                    std::string_view componentPath)
{
    auto grants = wasi::Grants {};
    grants.arguments = guestArgumentsOf(arguments, componentPath);
    for (auto const& row: DirectoryOptionRows)
        for (auto const& text: arguments.values(row.option))
        {
            auto grant = directoryGrantOf(text, row);
            if (!grant)
                return std::unexpected { std::move(grant.error()) };
            grants.directories.push_back(std::move(*grant));
        }
    for (auto const& text: arguments.values(VerbOption::Environment))
    {
        auto variable = variableOf(text, environment);
        if (!variable)
            return std::unexpected { std::move(variable.error()) };
        if (*variable)
            grants.environment.push_back(std::move(**variable));
    }
    if (auto const& directory = arguments.option(VerbOption::WorkingDirectory))
        grants.initialWorkingDirectory = *directory;
    return grants;
}

} // namespace isoline::cli
