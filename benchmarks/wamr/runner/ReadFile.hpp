// SPDX-License-Identifier: Apache-2.0
// The WAMR runners' whole-file read. They are built per WAMR variant as a project of their own that links
// WAMR alone (benchmarks/wamr/CMakeLists.txt), so core-cpp's NativeFileSystem::readFile(), which every other
// runner reads through, is out of their reach.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <vector>

namespace isoline::benchmarks::wamr
{

/// The bytes of the file at @p path, read at its size in one read: slurped through an istreambuf_iterator
/// instead, GCC 14's release build reports a null dereference in streambuf.
/// @param path The file.
/// @return Its bytes, or nothing when it cannot be read.
[[nodiscard]] inline std::optional<std::vector<uint8_t>> readFile(std::filesystem::path const& path)
{
    auto file = std::ifstream { path, std::ios::binary | std::ios::ate };
    if (!file)
        return std::nullopt;
    auto const size = static_cast<std::streamoff>(file.tellg());
    if (size < 0)
        return std::nullopt;
    auto bytes = std::vector<uint8_t>(static_cast<std::size_t>(size));
    if (!file.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        return std::nullopt;
    return bytes;
}

} // namespace isoline::benchmarks::wamr
