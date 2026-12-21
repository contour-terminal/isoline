// SPDX-License-Identifier: Apache-2.0
//
// docs_env_printer: where the isoline tool would keep its per-user key and cache in this process's
// environment, one
// `<role> <directory>` line each, found by the tool's own rows (isoline::cli::userDirectories()). The
// documentation's transcripts (examples/website/check-transcript.py) run it as they run the tool, under a
// cross tree's emulator too, and require every directory it prints to lie inside their scratch directory: so
// that no transcript touches a user's own key or cache, a wine prefix's included. Exits 1, printing nothing,
// where a role has no directory.

#include <core/Environment.hpp>

#include <cstdlib>
#include <filesystem>
#include <print>
#include <span>
#include <string>

#include <isoline/cli/UserDirectories.hpp>

namespace
{

/// @p base with each of @p components below it.
/// @param base A user directory's base.
/// @param components Isoline's components below it.
/// @return The directory.
[[nodiscard]] std::filesystem::path below(std::filesystem::path base, std::span<std::string const> components)
{
    for (auto const& component: components)
        base /= component;
    return base;
}

} // namespace

int main()
{
    auto const environment = core::LiveEnvironment {};
    auto const directories = isoline::cli::userDirectories(environment);
    if (!directories)
        return EXIT_FAILURE;
    std::println("key {}", below(directories->keyBase, directories->keyPath).generic_string());
    std::println("cache {}", below(directories->cacheBase, directories->cachePath).generic_string());
    return EXIT_SUCCESS;
}
