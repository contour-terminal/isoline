// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/ClientFiles.hpp>

#include <algorithm>
#include <format>
#include <map>
#include <ranges>
#include <utility>

#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// Whether a path has no directory.
    bool isMereName(std::string_view path)
    {
        return path.find_first_of("/\\") == std::string_view::npos;
    }

    std::string listed(std::vector<ChosenFile> const& files)
    {
        auto text = std::string {};
        for (auto const& file: files)
            text += (text.empty() ? "" : ", ") + file.path;
        return text;
    }
} // namespace

FileChoice ClientFiles::choose(std::string_view path) const
{
    auto best = std::size_t { 0 };
    auto modules = std::map<std::string, std::vector<std::size_t>> {}; // Of each file that fits best.
    auto unsure = std::vector<std::size_t> {};                         // The modules that may have the file.
    auto unread = std::string {};
    auto isCut = false;
    auto isAnySource = false;
    for (auto const module: std::views::iota(std::size_t { 0 }, _modules.size()))
    {
        auto const& symbols = _modules[module].symbols;
        if (symbols == nullptr)
            continue;
        isAnySource = true;
        auto const fit = symbols->fitOf(path);
        if (!fit.has_value())
        {
            // The file may be in there, unseen.
            unread += std::format("{}{}: {}",
                                  unread.empty() ? "" : "; ",
                                  _modules[module].name,
                                  symbols::describe(fit.error()));
            continue;
        }
        if (!fit->sharedParts.has_value())
            unsure.push_back(module);
        auto const shared = fit->sharedParts.value_or(0);
        if (shared == 0 || shared < best)
            continue;
        if (shared > best)
        {
            modules.clear();
            isCut = false;
        }
        best = shared;
        isCut = isCut || fit->files.size() >= symbols::FileFit::MostFiles;
        for (auto const& file: fit->files)
            modules[file].push_back(module);
    }

    auto choice = FileChoice { .sharedParts = best, .remark = std::move(unread) };
    // Those that cannot tell are asked for the path itself, and say of a breakpoint what they find.
    if (modules.empty() && !unsure.empty())
    {
        choice.files.push_back({ .path = std::string { path }, .modules = std::move(unsure) });
        return choice;
    }
    if (modules.empty())
    {
        if (!isAnySource)
            choice.problem = "no module of the program has debug information";
        else if (choice.remark.empty())
            choice.problem = symbols::describe({ .code = symbols::SymbolErrorCode::NoSuchFile });
        else
            choice.problem = std::exchange(choice.remark, {});
        return choice;
    }
    for (auto& [file, places]: modules)
        choice.files.push_back({ .path = file, .modules = std::move(places) });
    if (choice.files.size() > 1 && !isMereName(path))
    {
        choice.problem =
            std::format("several files have such a path: {}; `sourceMap` of the launch can say which "
                        "directory is meant",
                        listed(choice.files));
        choice.files.clear();
        return choice;
    }
    // One of these may have the path itself, too.
    for (auto const module: unsure)
        choice.remark += std::format("{}{} cannot tell whether it has the file",
                                     choice.remark.empty() ? "" : "; ",
                                     _modules[module].name);
    if (best == symbols::FileFit::SamePath)
        return choice;
    choice.remark +=
        std::format("{}taken for {}{}, as the ends of the paths are alike: `sourceMap` of the launch can say "
                    "where the files are",
                    choice.remark.empty() ? "" : "; ",
                    listed(choice.files),
                    isCut ? " and maybe more" : "");
    return choice;
}

std::string ClientFiles::keyOf(std::string_view path)
{
    auto key = symbols::normalizedPath(path);
    auto const isOfWindows = key.starts_with("//") || (key.size() > 1 && key[1] == ':');
    if (isOfWindows)
        std::ranges::transform(key, key.begin(), [](char letter) {
            return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
        });
    return key;
}

void ClientFiles::named(std::string_view path, FileChoice const& choice, Breakpoints breakpoints)
{
    auto const key = keyOf(path);
    // A mere name is no file that an editor has open, and one that is alike by its name alone is another.
    auto const isClaim = breakpoints == Breakpoints::Some && choice.files.size() == 1
                         && choice.sharedParts > 1 && !isMereName(path);
    auto const claimed = isClaim ? choice.files.front().path : std::string {};
    if (isClaim)
        _claims.try_emplace(claimed);
    for (auto& [file, claims]: _claims)
    {
        auto const before = shown(file);
        claims.erase(key);
        if (file == claimed)
            claims.emplace(key, Claim { .path = std::string { path }, .sharedParts = choice.sharedParts });
        if (auto const now = shown(file); keyOf(now) != keyOf(before))
            _changes.push_back(std::format("{} is shown as {} from now on", file, now));
    }
    std::erase_if(_claims, [](auto const& each) { return each.second.empty(); });
}

std::string ClientFiles::shown(std::string const& file) const
{
    auto const found = _claims.find(file);
    if (found == _claims.end() || found->second.empty())
        return file;
    auto const parts = [](auto const& each) {
        return each.second.sharedParts;
    };
    auto const best = std::ranges::max_element(found->second, {}, parts);
    // Of two that fit alike nothing tells which is the program's.
    return std::ranges::count(found->second, best->second.sharedParts, parts) == 1 ? best->second.path : file;
}

} // namespace isoline::dap::detail
