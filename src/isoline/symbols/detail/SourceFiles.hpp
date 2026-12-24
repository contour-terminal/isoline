// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/symbols/DwarfSymbols.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::detail
{

/// Brings a path into the one form in which paths are compared.
///
/// Separators become `/`, whichever of the two were used, as the compiler may have run on Windows and the
/// client not, or the reverse. `.` and empty parts go, `..` takes the part before it with it, and nothing
/// goes above the root. A drive letter becomes upper case; other letters stay as they are. The file system is
/// not asked, so links are not followed.
///
/// A byte that is part of no character becomes U+FFFD. So two files of a directory whose names differ in such
/// bytes alone are taken for one, and a breakpoint in it is one in both.
/// @param path The path, absolute or not.
/// @return Its form; empty for a path that names no file.
[[nodiscard]] std::string normalizedPath(std::string_view path);

/// The source files of a program: finds the one a client means by a path.
///
/// Files are told apart by their path in the client's form, so two paths of the debug information that the
/// prefixes lead to one are one file.
class SourceFiles
{
  public:
    /// Where the debug information names a file.
    struct Use
    {
        uint32_t table = 0;  ///< The line table, by the owner's number.
        uint32_t number = 0; ///< The file's number in it: dwarf::LineRow::file.

        /// Equal when both are.
        [[nodiscard]] bool operator==(Use const&) const noexcept = default;
    };

    /// A file that was found. It is good until a file is added.
    struct File
    {
        std::string path;          ///< Its path, in the client's form.
        std::span<Use const> uses; ///< Where it is named, in the order it was added.
    };

    /// No files yet.
    /// @param prefixes The directories the client has under another name. Of several that fit a path the
    ///                 longest counts, and the first of two alike.
    explicit SourceFiles(std::span<PathPrefix const> prefixes);

    /// Adds a file, or one more use of it.
    /// @param path Its path in the debug information, joined to the directory it was compiled in. One that
    ///             names no file is left out.
    /// @param use Where it is named.
    void add(std::string_view path, Use use);

    /// Finds the file a client means.
    ///
    /// That is the one with the same path, in the client's form or as the debug information has it. If there
    /// is none, it is the one that shares most parts with it, counted from the file's name backwards.
    /// @param path The path.
    /// @return The file; AmbiguousFile with the files, 100 at most, if several share as much; NoSuchFile if
    /// none shares even
    ///         the name.
    [[nodiscard]] std::expected<File, SymbolError> find(std::string_view path) const;

    /// How the files fit a path: what find() goes by.
    /// @param path The path.
    /// @return The files that fit best, 100 at most.
    [[nodiscard]] FileFit fitOf(std::string_view path) const;

    /// The path a file of the debug information has for the client, whether it was added or not.
    /// @param path Its path in the debug information, as for add().
    /// @return The path, as find() and paths() give it.
    [[nodiscard]] std::string clientPathFor(std::string_view path) const;

    /// All files.
    /// @return Their paths in the client's form, sorted, each once.
    [[nodiscard]] std::vector<std::string> paths() const;

    /// How much memory the files take on the heap.
    /// @return The bytes, about.
    [[nodiscard]] uint64_t keptBytes() const noexcept { return _keptBytes; }

  private:
    /// The files by path, in the client's form but with `/`. It is ordered: no choice of names makes looking
    /// one up slow, as with a hash.
    using Files = std::map<std::string, std::vector<Use>, std::less<>>;

    /// What a client's path is written with.
    enum class Separator : uint8_t
    {
        Slash,
        Backslash,
    };

    /// A PathPrefix, normalized.
    struct Prefix
    {
        std::string debugInformation;
        std::string client;
        Separator separator = Separator::Slash; ///< What the client wrote its own with.
    };

    /// The path a normalized one of the debug information has for the client, normalized too.
    [[nodiscard]] std::string clientPathOf(std::string path) const;

    /// A normalized path of the client's, as the client writes it.
    [[nodiscard]] std::string written(std::string path) const;

    /// The files that fit a path best.
    struct Fitting
    {
        std::size_t sharedParts = 0; ///< FileFit::sharedParts.
        std::vector<Files::value_type const*> files {};
    };

    [[nodiscard]] Fitting fittingFiles(std::string_view path) const;

    /// What find() gives for one of the files.
    [[nodiscard]] File fileOf(Files::value_type const& file) const;

    std::vector<Prefix> _prefixes;
    Files _files;
    uint64_t _keptBytes = 0;
};

} // namespace isoline::symbols::detail
