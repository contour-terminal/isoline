// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/detail/PathNames.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

namespace isoline::cache::detail
{

namespace
{
    /// The components that are no single name, whatever they hold.
    constexpr auto RefusedComponents = std::to_array<std::string_view>({ "", ".", ".." });

    /// The character no name holds on any system: the end of a C string. The separators, and what else a
    /// name may not hold, are the path policy's rows (`/` everywhere, `\\` on Windows).
    constexpr auto EndOfString = '\0';
} // namespace

bool isSingleName(std::string_view name, core::fs::PathPolicy const& policy) noexcept
{
    return std::ranges::find(RefusedComponents, name) == RefusedComponents.end()
           && !name.contains(EndOfString) && name.find_first_of(policy.separators) == std::string_view::npos
           && name.find_first_of(policy.forbiddenCharacters) == std::string_view::npos;
}

bool isNativeName(std::string const& name) noexcept
{
    return isSingleName(name, core::fs::nativePathPolicy());
}

std::string joined(std::string_view directory, std::string_view name)
{
    auto path = std::string { directory };
    if (!path.empty())
        path += '/';
    path += name;
    return path;
}

} // namespace isoline::cache::detail
