// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/detail/ModuleView.hpp>

namespace isoline::dap::detail
{

/// A file of the program that a client means, and the modules that were compiled from it.
struct ChosenFile
{
    std::string path {};                 ///< Its path, as the symbol sources have it for the client.
    std::vector<std::size_t> modules {}; ///< Their places among the program's.
};

/// What a client's path stands for.
struct FileChoice
{
    /// The files: one; several for a mere file name alone, each of which is meant; none where `problem` says
    /// why.
    std::vector<ChosenFile> files {};
    std::string problem {}; ///< Why there is no file; else empty.
    std::string
        remark {}; ///< What a person should know of the choice; empty where the path was the file's own.
};

/// The files of a program by the paths of a client: which one a path means, over all modules, and how the
/// client calls a file.
class ClientFiles
{
  public:
    /// @param modules The program's modules, each code once; must outlive it, and stay.
    explicit ClientFiles(std::span<ModuleView const> modules) noexcept: _modules { modules } {}

    /// Finds what a path means. Of all modules' files those count that fit it best: one with the path itself
    /// before any other, else one that shares more of its end (symbols::FileFit). Where files that fit alike
    /// differ, none is taken, unless the client gave a mere name.
    ///
    /// The file is called by this path from then on, if the path has a directory.
    /// @param path The path.
    /// @return What it means.
    [[nodiscard]] FileChoice choose(std::string_view path);

    /// How the client calls a file.
    /// @param file A path of a symbol source.
    /// @return The client's path, once one was taken for it; else the same.
    [[nodiscard]] std::string const& shown(std::string const& file) const;

  private:
    std::span<ModuleView const> _modules;
    std::map<std::string, std::string, std::less<>> _shown {}; ///< The client's path by a source's.
};

} // namespace isoline::dap::detail
