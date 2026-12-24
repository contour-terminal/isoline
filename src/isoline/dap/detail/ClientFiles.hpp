// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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

    /// Whether a file of the client's has breakpoints.
    enum class Breakpoints : uint8_t
    {
        None,
        Some,
    };

    /// The client set the breakpoints in the file of a path.
    /// @param path The path.
    /// @param choice What choose() gave for it.
    /// @param breakpoints Whether there are any now. A file without them names nothing.
    void named(std::string_view path, FileChoice const& choice, Breakpoints breakpoints);

    /// What a person is to be told: which files are called otherwise since the last call.
    /// @return A line for each change.
    [[nodiscard]] std::vector<std::string> takeChanges() { return std::exchange(_changes, {}); }

    /// What tells a client's files apart: a path without its spelling. The letters' case is one where the
    /// path is of Windows, with a drive or a share.
    /// @param path The path.
    /// @return It.
    [[nodiscard]] static std::string keyOf(std::string_view path);

    /// How the client calls a file.
    /// @param file A path of a symbol source.
    /// @return The path of the client's file with breakpoints that fits it best, by more than a like name: an
    ///         editor that cannot open a source is better off than one that opens another program's. The same
    ///         path where there is none, or several fit alike.
    [[nodiscard]] std::string shown(std::string const& file) const;

  private:
    std::span<ModuleView const> _modules;
    /// A file of the client's that leads to one of the program.
    struct Claim
    {
        std::string path {};         ///< As the client wrote it last.
        std::size_t sharedParts = 0; ///< How well it fits: symbols::FileFit::sharedParts, more than 1.
    };

    /// By the path of a source, and then by keyOf() of the client's.
    std::map<std::string, std::map<std::string, Claim, std::less<>>, std::less<>> _claims {};
    std::vector<std::string> _changes {}; ///< takeChanges().
};

} // namespace isoline::dap::detail
