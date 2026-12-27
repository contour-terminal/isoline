// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/SourceFiles.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/Characters.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// What a node of the map takes beside what its strings and lists do: three links and a colour.
    constexpr auto NodeOverhead = uint64_t { 4 * sizeof(void*) };

    /// Whether @p text begins with a drive, such as `c:`.
    [[nodiscard]] bool hasDrive(std::string_view text) noexcept
    {
        return text.size() >= 2 && text[1] == ':'
               && ((text[0] >= 'a' && text[0] <= 'z') || (text[0] >= 'A' && text[0] <= 'Z'));
    }

    /// Takes the root off @p text, whose separators are `/`.
    /// @param text The path, afterwards without it.
    /// @param original The path as it was given.
    /// @return The root as normalizedPath() writes it; empty for a relative path.
    [[nodiscard]] std::string takeRoot(std::string_view& text, std::string_view original)
    {
        // How Windows names a path past its limits on length: \\?\C:\x, \\?\UNC\server\share.
        constexpr auto Verbatim = std::string_view { "//?/" };
        constexpr auto VerbatimShare = std::string_view { "//?/UNC/" };
        constexpr auto Share = std::string_view { "//" };
        if (text.starts_with(VerbatimShare))
        {
            text.remove_prefix(VerbatimShare.size());
            return std::string { Share };
        }
        if (text.starts_with(Verbatim))
            text.remove_prefix(Verbatim.size());
        if (hasDrive(text))
        {
            auto const letter = text.front();
            text.remove_prefix(2);
            return { static_cast<char>(letter >= 'a' ? letter - 'a' + 'A' : letter), ':', '/' };
        }
        // Two slashes are a share on Windows alone; elsewhere they are what joining two paths left.
        if (original.starts_with("\\\\"))
            return std::string { Share };
        return text.starts_with('/') ? "/" : "";
    }

    /// Takes the last part off a normalized path without its root.
    [[nodiscard]] std::string_view takeLastPart(std::string_view& path) noexcept
    {
        auto const slash = path.rfind('/');
        auto const begin = slash == std::string_view::npos ? 0 : slash + 1;
        auto const part = path.substr(begin);
        path = path.substr(0, begin == 0 ? 0 : slash);
        return part;
    }

    /// How many parts two normalized paths have in common, from their ends.
    [[nodiscard]] std::size_t commonParts(std::string_view lhs, std::string_view rhs) noexcept
    {
        auto count = std::size_t { 0 };
        while (!lhs.empty() && !rhs.empty())
        {
            auto const part = takeLastPart(lhs);
            if (part.empty() || part != takeLastPart(rhs))
                break;
            ++count;
        }
        return count;
    }

    /// Whether a normalized path has a root.
    [[nodiscard]] bool isAbsolute(std::string_view path) noexcept
    {
        return path.starts_with('/') || hasDrive(path);
    }

    /// Where @p path leads from @p directory, both normalized; nothing if it is not in there. In the empty
    /// directory are all relative paths.
    [[nodiscard]] std::optional<std::string_view> relativeTo(std::string_view directory,
                                                             std::string_view path) noexcept
    {
        if (directory.empty())
            return isAbsolute(path) ? std::nullopt : std::optional { path };
        if (!path.starts_with(directory))
            return std::nullopt;
        auto rest = path.substr(directory.size());
        // A root ends in a separator, any other directory needs one behind it.
        if (!directory.ends_with('/') && !rest.empty())
        {
            if (!rest.starts_with('/'))
                return std::nullopt;
            rest.remove_prefix(1);
        }
        // The root `/` is not the one of a share, `//`.
        return rest.starts_with('/') ? std::nullopt : std::optional { rest };
    }

    /// The path that leads from @p directory along @p rest, all normalized.
    [[nodiscard]] std::string joined(std::string_view directory, std::string_view rest)
    {
        auto path = std::string { directory };
        if (!path.empty() && !path.ends_with('/') && !rest.empty())
            path += '/';
        return path.append(rest);
    }

} // namespace

} // namespace isoline::symbols::detail

namespace isoline::symbols
{

std::string normalizedPath(std::string_view path)
{
    // What a client gets is text, whatever bytes the name of a file has. As its own paths come here too, both
    // fit.
    auto slashed = detail::validUtf8(path);
    std::ranges::replace(slashed, '\\', '/');
    auto rest = std::string_view { slashed };
    auto result = detail::takeRoot(rest, path);
    auto const root = result.size();

    // How many parts of the result a `..` can take away.
    auto removable = std::size_t { 0 };
    for (auto const range: std::views::split(rest, '/'))
    {
        auto const part = std::string_view { range.begin(), range.end() };
        if (part.empty() || part == ".")
            continue;
        if (part == ".." && removable > 0)
        {
            auto const slash = result.rfind('/');
            result.resize(slash == std::string::npos || slash < root ? root : slash);
            --removable;
            continue;
        }
        if (part == ".." && root > 0)
            continue;
        if (result.size() > root)
            result += '/';
        result += part;
        removable += part == ".." ? 0 : 1;
    }
    return result;
}

} // namespace isoline::symbols

namespace isoline::symbols::detail
{

std::size_t sharedParts(std::string_view lhs, std::string_view rhs) noexcept
{
    return lhs == rhs && !lhs.empty() ? FileFit::SamePath : commonParts(lhs, rhs);
}

SourceFiles::SourceFiles(std::span<PathPrefix const> prefixes)
{
    _prefixes.reserve(prefixes.size());
    for (auto const& prefix: prefixes)
        _prefixes.push_back(Prefix {
            .debugInformation = normalizedPath(prefix.debugInformation),
            .client = normalizedPath(prefix.client),
            .separator = prefix.client.contains('\\') ? Separator::Backslash : Separator::Slash,
        });
    std::ranges::stable_sort(_prefixes, std::ranges::greater {}, [](Prefix const& prefix) {
        return prefix.debugInformation.size();
    });
}

std::string SourceFiles::clientPathOf(std::string path) const
{
    for (auto const& prefix: _prefixes)
        if (auto const rest = relativeTo(prefix.debugInformation, path))
            return joined(prefix.client, *rest);
    return path;
}

std::string SourceFiles::written(std::string path) const
{
    auto longest = std::size_t { 0 };
    auto separator = Separator::Slash;
    for (auto const& prefix: _prefixes)
        if (prefix.client.size() > longest && relativeTo(prefix.client, path).has_value())
        {
            longest = prefix.client.size();
            separator = prefix.separator;
        }
    if (separator == Separator::Backslash)
        std::ranges::replace(path, '/', '\\');
    return path;
}

void SourceFiles::add(std::string_view path, Use use)
{
    auto name = clientPathOf(normalizedPath(path));
    if (name.empty())
        return;
    auto const [file, inserted] = _files.try_emplace(std::move(name));
    if (inserted)
        _keptBytes += NodeOverhead + sizeof(Files::value_type) + file->first.capacity();
    auto const before = file->second.capacity();
    file->second.push_back(use);
    _keptBytes += (file->second.capacity() - before) * sizeof(Use);
}

SourceFiles::Fitting SourceFiles::fittingFiles(std::string_view path) const
{
    auto const name = normalizedPath(path);
    auto exact = _files.find(name);
    if (exact == _files.end())
        exact = _files.find(clientPathOf(name));
    if (exact != _files.end())
        return { .sharedParts = FileFit::SamePath, .files = { &*exact } };

    auto fitting = Fitting {};
    for (auto const& file: _files)
    {
        auto const common = commonParts(name, file.first);
        if (common == 0 || common < fitting.sharedParts)
            continue;
        if (common > fitting.sharedParts)
            fitting.files.clear();
        fitting.sharedParts = common;
        fitting.files.push_back(&file);
    }
    return fitting;
}

std::expected<SourceFiles::File, SymbolError> SourceFiles::find(std::string_view path) const
{
    auto const fitting = fittingFiles(path);
    if (fitting.files.empty())
        return std::unexpected { SymbolError { .code = SymbolErrorCode::NoSuchFile } };
    if (fitting.files.size() == 1)
        return fileOf(*fitting.files.front());
    auto error = SymbolError { .code = SymbolErrorCode::AmbiguousFile };
    for (auto const* const file: fitting.files | std::views::take(FileFit::MostFiles))
        error.files.push_back(written(file->first));
    return std::unexpected { std::move(error) };
}

FileFit SourceFiles::fitOf(std::string_view path) const
{
    auto const fitting = fittingFiles(path);
    auto fit = FileFit { .sharedParts = fitting.sharedParts };
    for (auto const* const file: fitting.files | std::views::take(FileFit::MostFiles))
        fit.files.push_back(written(file->first));
    std::ranges::sort(fit.files);
    return fit;
}

std::string SourceFiles::clientPathFor(std::string_view path) const
{
    return written(clientPathOf(normalizedPath(path)));
}

std::vector<std::string> SourceFiles::paths() const
{
    auto paths = std::vector<std::string> {};
    paths.reserve(_files.size());
    for (auto const& file: _files)
        paths.push_back(written(file.first));
    std::ranges::sort(paths);
    return paths;
}

SourceFiles::File SourceFiles::fileOf(Files::value_type const& file) const
{
    return File { .path = written(file.first), .uses = file.second };
}

} // namespace isoline::symbols::detail
