// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/loader/PackageLoader.hpp>

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace isoline::wit::loader
{

namespace
{

    /// The error of a failed core::fs call.
    [[nodiscard]] WitError unreadable(std::string const& path, core::fs::FsError const& error)
    {
        return WitError {
            .code = WitErrorCode::Unreadable, .file = path, .position = {}, .subject = error.toString()
        };
    }

    /// Reads a whole file, refusing one larger than @p maxBytes.
    [[nodiscard]] core::async::Task<WitResult<std::string>> readWhole(core::fs::IDescriptor* file,
                                                                      std::string path,
                                                                      std::size_t maxBytes)
    {
        auto text = std::string {};
        while (true)
        {
            // One byte more than the cap tells a file at the cap from a larger one.
            auto const wanted = maxBytes + 1 - text.size();
            auto chunk = co_await file->read(wanted, text.size());
            if (!chunk)
                co_return std::unexpected { unreadable(path, chunk.error()) };
            auto const bytes = std::span<std::byte const> { chunk->bytes };
            text.append(reinterpret_cast<char const*>(bytes.data()), bytes.size());
            if (text.size() > maxBytes)
                co_return std::unexpected { WitError { .code = WitErrorCode::SourceTooLarge,
                                                       .file = std::move(path),
                                                       .position = {},
                                                       .subject = "more than " + std::to_string(maxBytes)
                                                                  + " bytes" } };
            if (chunk->end == core::fs::StreamEnd::Reached || chunk->bytes.empty())
                co_return text;
        }
    }

} // namespace

core::async::Task<WitResult<std::vector<PackageSource>>> loadPackageDirectories(
    core::fs::IDescriptor* root, std::vector<std::string> directories, WitLimits limits)
{
    using core::fs::DescriptorFlags;
    using core::fs::OpenFlags;
    using core::fs::SymlinkPolicy;
    auto packages = std::vector<PackageSource> {};
    auto files = std::size_t { 0 };
    auto sourceBytes = std::size_t { 0 };
    for (auto const& directoryPath: directories)
    {
        auto directory = co_await root->openAt(
            SymlinkPolicy::Follow, directoryPath, OpenFlags::Directory, DescriptorFlags::Read);
        if (!directory)
            co_return std::unexpected { unreadable(directoryPath, directory.error()) };
        auto stream = co_await (*directory)->readDirectory();
        if (!stream)
            co_return std::unexpected { unreadable(directoryPath, stream.error()) };
        auto names = std::vector<std::string> {};
        while (true)
        {
            auto entry = co_await (*stream)->next();
            if (!entry)
                co_return std::unexpected { unreadable(directoryPath, entry.error()) };
            if (!*entry)
                break;
            auto const& name = (*entry)->name;
            if ((*entry)->type != core::fs::DescriptorType::RegularFile || !name.ends_with(".wit"))
                continue;
            if (++files > limits.maxFiles)
                co_return std::unexpected { WitError {
                    .code = WitErrorCode::TooManyFiles,
                    .file = directoryPath,
                    .position = {},
                    .subject = "more than " + std::to_string(limits.maxFiles) + " files" } };
            names.push_back(name);
        }
        std::ranges::sort(names);
        auto package = PackageSource {};
        for (auto const& name: names)
        {
            auto path = directoryPath;
            path += '/';
            path += name;
            auto file = co_await (*directory)
                            ->openAt(SymlinkPolicy::NoFollow, name, OpenFlags::None, DescriptorFlags::Read);
            if (!file)
                co_return std::unexpected { unreadable(path, file.error()) };
            // A file may hold no more than the graph has left: no file is read past the graph's cap.
            auto const graphLeft = limits.maxGraphSourceBytes - sourceBytes;
            auto text = co_await readWhole(file->get(), path, std::min(limits.maxSourceBytes, graphLeft));
            if (!text)
            {
                if (text.error().code == WitErrorCode::SourceTooLarge && graphLeft < limits.maxSourceBytes)
                    text.error().subject = "the package graph: more than "
                                           + std::to_string(limits.maxGraphSourceBytes) + " bytes";
                co_return std::unexpected { std::move(text.error()) };
            }
            sourceBytes += text->size();
            package.files.push_back(SourceFile { .path = std::move(path), .text = std::move(*text) });
        }
        packages.push_back(std::move(package));
    }
    co_return packages;
}

} // namespace isoline::wit::loader
