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
    /// How well they fit (symbols::FileFit::sharedParts); 0 where that is not known.
    std::size_t sharedParts = 0;
    /// What a person should know of the choice; empty where the path was the file's own.
    std::string remark {};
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
    /// @param path The path.
    /// @return What it means.
    [[nodiscard]] FileChoice choose(std::string_view path) const;

    /// The client set breakpoints in the file of a path, or cleared them: it has that file.
    /// @param path The path.
    /// @param choice What choose() gave for it.
    void named(std::string_view path, FileChoice const& choice);

    /// What tells a client's files apart: a path without its spelling. The letters' case is one where the
    /// path is of Windows, with a drive or a share.
    /// @param path The path.
    /// @return It.
    [[nodiscard]] static std::string keyOf(std::string_view path);

    /// How the client calls a file.
    /// @param file A path of a symbol source.
    /// @return The client's path, if one file of the client's alone leads to it, by more than a like name: an
    ///         editor that cannot open a source is better off than one that opens another program's. Else the
    ///         same.
    [[nodiscard]] std::string const& shown(std::string const& file) const;

  private:
    std::span<ModuleView const> _modules;
    /// What the client's paths say of a file.
    struct Called
    {
        std::string key {};  ///< The file of the client's that led to it first (keyOf()).
        std::string path {}; ///< How it is called for that; empty where it keeps its own path.
    };

    std::map<std::string, Called, std::less<>> _called {}; ///< By the path of a source.
};

} // namespace isoline::dap::detail
