// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/wit/Resolve.hpp>

namespace isoline::wit::testing
{

/// Reads a file of the source tree, for tests.
/// @param path The file.
/// @return Its bytes; empty when it cannot be read.
[[nodiscard]] inline std::string readSourceFile(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    auto buffer = std::ostringstream {};
    buffer << stream.rdbuf();
    return std::move(buffer).str();
}

/// One package of the source tree: every .wit file of a directory, sorted by name.
/// @param directory The directory.
/// @return The package's source.
[[nodiscard]] inline PackageSource packageDirectory(std::filesystem::path const& directory)
{
    auto paths = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::directory_iterator { directory })
        if (entry.path().extension() == ".wit")
            paths.push_back(entry.path());
    std::ranges::sort(paths);
    auto source = PackageSource {};
    for (auto const& path: paths)
        source.files.push_back(
            SourceFile { .path = path.lexically_relative(directory.parent_path()).generic_string(),
                         .text = readSourceFile(path) });
    return source;
}

/// The six vendored WASI 0.3.2 packages and, with HostWorld::Included, wit/isoline/host.wit.
enum class HostWorld : uint8_t
{
    Excluded,
    Included,
};

/// The vendored packages of the source tree.
/// @param root The source tree.
/// @param hostWorld Whether the union world's package is among them.
/// @return One source per package.
[[nodiscard]] inline std::vector<PackageSource> vendoredWasi(std::filesystem::path const& root,
                                                             HostWorld hostWorld)
{
    auto packages = std::vector<PackageSource> {};
    for (auto const name: { "cli", "clocks", "filesystem", "http", "random", "sockets" })
        packages.push_back(packageDirectory(root / "wit" / "wasi" / "0.3.2" / name));
    if (hostWorld == HostWorld::Included)
    {
        // The union world imports the WASI 0.2.9 interfaces wasip3 toolchains still link (D13's exception).
        for (auto const name: { "cli", "clocks", "io" })
            packages.push_back(packageDirectory(root / "wit" / "wasi" / "0.2.9" / name));
        packages.push_back(packageDirectory(root / "wit" / "isoline"));
    }
    return packages;
}

/// A package of one file, from text.
[[nodiscard]] inline PackageSource packageOf(std::string_view path, std::string_view text)
{
    return PackageSource { .files = {
                               SourceFile { .path = std::string { path }, .text = std::string { text } } } };
}

} // namespace isoline::wit::testing
