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
    std::string listed(std::vector<ChosenFile> const& files)
    {
        auto text = std::string {};
        for (auto const& file: files)
            text += (text.empty() ? "" : ", ") + file.path;
        return text;
    }
} // namespace

FileChoice ClientFiles::choose(std::string_view path)
{
    auto best = std::size_t { 0 };
    auto modules = std::map<std::string, std::vector<std::size_t>> {}; // Of each file that fits best.
    auto unread = std::string {};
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
        if (fit->sharedParts == 0 || fit->sharedParts < best)
            continue;
        if (fit->sharedParts > best)
            modules.clear();
        best = fit->sharedParts;
        for (auto const& file: fit->files)
            modules[file].push_back(module);
    }

    auto choice = FileChoice { .remark = std::move(unread) };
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
    auto const isMereName = path.find_first_of("/\\") == std::string_view::npos;
    if (choice.files.size() > 1 && !isMereName)
    {
        choice.problem =
            std::format("several files have such a path: {}; `sourceMap` of the launch can say which "
                        "directory is meant",
                        listed(choice.files));
        choice.files.clear();
        return choice;
    }
    // A mere name opens no file in an editor.
    if (!isMereName)
        _shown.insert_or_assign(choice.files.front().path, std::string { path });
    if (best == symbols::FileFit::SamePath)
        return choice;
    choice.remark +=
        std::format("{}taken for {}, as the ends of the paths are alike: `sourceMap` of the launch can say "
                    "where the files are",
                    choice.remark.empty() ? "" : "; ",
                    listed(choice.files));
    return choice;
}

std::string const& ClientFiles::shown(std::string const& file) const
{
    auto const found = _shown.find(file);
    return found != _shown.end() ? found->second : file;
}

} // namespace isoline::dap::detail
