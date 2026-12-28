// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <utility>

namespace isoline::cli::testing
{

/// Reads a file of the host, such as one of the source tree. Not through an istreambuf_iterator, in which GCC
/// 14's release build reports a potential null dereference.
/// @param path The file (REQUIRE: it can be read).
/// @return Its bytes, as they are.
[[nodiscard]] inline std::string readHostFile(std::filesystem::path const& path)
{
    INFO(path.string());
    auto text = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(text.has_value());
    return *std::move(text);
}

} // namespace isoline::cli::testing
