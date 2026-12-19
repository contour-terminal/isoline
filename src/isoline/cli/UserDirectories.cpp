// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/UserDirectories.hpp>

#include <core/Environment.hpp>
#include <core/Utf8Path.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace isoline::cli
{

namespace
{
    /// Where one role's directory lies.
    struct Place
    {
        std::filesystem::path base;    ///< The base, with the user's directories below it.
        std::vector<std::string> path; ///< Isoline's components.
    };

    /// What reading a base's variable found.
    enum class BaseReading : uint8_t
    {
        Unset,   ///< No variable, or an empty one: the next row is tried.
        Set,     ///< A rooted path.
        Refused, ///< A path that is not rooted, or not one at all: no directory is chosen.
    };

    /// A base's variable, read.
    struct Base
    {
        BaseReading reading;        ///< What was found.
        std::filesystem::path path; ///< The path, where it is Set.
    };

    /// Reads the variable of @p base.
    /// @param environment The environment.
    /// @param table The operating system's rows.
    /// @param base The base.
    /// @return What was found.
    Base readBase(core::Environment const& environment, UserDirectoryTable const& table, DirectoryBase base)
    {
        auto const& variable = table.bases[static_cast<std::size_t>(base)].variable;
        if (variable.empty())
            return Base { .reading = BaseReading::Unset, .path = {} };
        auto const value = environment.get(std::string { variable });
        if (!value || value->empty())
            return Base { .reading = BaseReading::Unset, .path = {} };
        auto path = core::pathFromUtf8(*value);
        if (!path || !table.isAbsolute(*value))
            return Base { .reading = BaseReading::Refused, .path = {} };
        return Base { .reading = BaseReading::Set, .path = *std::move(path) };
    }

    /// Where @p role's directory lies: its first row whose base is set.
    /// @param environment The environment.
    /// @param table The operating system's rows.
    /// @param role The role.
    /// @return The place; nothing where no row's base is set, or the first one set is refused.
    std::optional<Place> placeOf(core::Environment const& environment,
                                 UserDirectoryTable const& table,
                                 DirectoryRole role)
    {
        for (auto const& row: table.rows)
        {
            if (row.role != role)
                continue;
            auto [reading, base] = readBase(environment, table, row.base);
            switch (reading)
            {
                case BaseReading::Unset: continue;
                case BaseReading::Refused: return std::nullopt;
                case BaseReading::Set: break;
            }
            for (auto const name: row.belowBase)
                base /= core::pathFromTrustedUtf8(name);
            return Place { .base = std::move(base), .path = { row.path.begin(), row.path.end() } };
        }
        return std::nullopt;
    }
} // namespace

std::optional<UserDirectories> userDirectories(core::Environment const& environment,
                                               UserDirectoryTable const& table)
{
    auto key = placeOf(environment, table, DirectoryRole::Key);
    auto cache = placeOf(environment, table, DirectoryRole::Cache);
    if (!key || !cache)
        return std::nullopt;
    return UserDirectories { .keyBase = std::move(key->base),
                             .keyPath = std::move(key->path),
                             .cacheBase = std::move(cache->base),
                             .cachePath = std::move(cache->path) };
}

std::optional<UserDirectories> userDirectories(core::Environment const& environment)
{
    return userDirectories(environment, hostUserDirectories());
}

} // namespace isoline::cli
