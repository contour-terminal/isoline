// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/ProfilerFiles.hpp>

#include <core/Assert.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

std::string pathOf(ProfilerFile file, uint32_t processId)
{
    auto const& row = ProfilerFiles[static_cast<std::size_t>(file)];
    return std::format("{}{}{}", row.prefix, processId, row.suffix);
}

std::expected<void, WriteFailure> writeAll(IProfilerFileHandle& file, std::span<std::byte const> bytes)
{
    auto const failure = [size = bytes.size(), &bytes] {
        return std::unexpected { bytes.size() == size ? WriteFailure::Untouched : WriteFailure::Torn };
    };
    while (!bytes.empty())
    {
        auto const written = file.write(bytes);
        if (!written && written.error() == FileFailure::Interrupted)
            continue;
        if (!written || *written == 0 || *written > bytes.size())
            return failure();
        bytes = bytes.subspan(*written);
    }
    return {};
}

FileProfilerSink::FileProfilerSink(std::unique_ptr<IProfilerSystem> system) noexcept:
    _system { std::move(system) }
{
    ISOLINE_PRECONDITION(_system != nullptr);
}

uint32_t FileProfilerSink::processId() const noexcept
{
    return _system->processId();
}

uint32_t FileProfilerSink::threadId() const noexcept
{
    return _system->threadId();
}

uint64_t FileProfilerSink::timestamp() const noexcept
{
    return _system->timestamp();
}

uint64_t FileProfilerSink::nextCodeIndex() noexcept
{
    return _nextCodeIndex.fetch_add(1, std::memory_order_relaxed);
}

std::expected<std::unique_ptr<IProfilerFileHandle>, FileFailure> FileProfilerSink::openFile(
    ProfilerFile file, std::span<std::byte const> header)
{
    auto const& row = ProfilerFiles[static_cast<std::size_t>(file)];
    return _system->open(pathOf(file, processId()), row.creation)
        .and_then([&](std::unique_ptr<IProfilerFileHandle> opened)
                      -> std::expected<std::unique_ptr<IProfilerFileHandle>, FileFailure> {
            if (row.marking == PerfMarking::MapsExecutable)
                if (auto const marked = opened->mapExecutable(); !marked)
                    return std::unexpected { marked.error() };
            return writeAll(*opened, header)
                .transform([&] { return std::move(opened); })
                .transform_error([](WriteFailure) { return FileFailure::Refused; });
        });
}

std::expected<void, ProfilerError> FileProfilerSink::append(
    ProfilerFile file, std::span<std::byte const> header, std::span<std::span<std::byte const> const> pieces)
{
    auto const lock = std::scoped_lock { _mutex };
    auto const index = static_cast<std::size_t>(file);
    if (_standings[index] == FileStanding::Torn)
        return std::unexpected { ProfilerError::FileRefused };
    auto& opened = _files[index];
    if (opened == nullptr)
    {
        auto made = openFile(file, header);
        if (!made)
            return std::unexpected { ProfilerError::FileRefused };
        opened = std::move(*made);
    }
    auto reached = std::size_t { 0 }; // The bytes of the record the file took.
    for (auto const piece: pieces)
    {
        if (auto const written = writeAll(*opened, piece); !written)
        {
            // A record that reached the file in part leaves it torn: nothing after it would be read right.
            if (reached > 0 || written.error() == WriteFailure::Torn)
            {
                _standings[index] = FileStanding::Torn;
                opened.reset();
            }
            return std::unexpected { ProfilerError::FileRefused };
        }
        reached += piece.size();
    }
    return {};
}

std::expected<std::shared_ptr<IProfilerSink>, ProfilerError> hostProfilerSink()
{
    // One per process, as perf's files are: every engine's loads append to the same files. The host's
    // system is made once with it; a host without one refuses every time.
    static auto const sink = hostProfilerSystem().transform([](std::unique_ptr<IProfilerSystem> system) {
        return std::shared_ptr<IProfilerSink> { std::make_shared<FileProfilerSink>(std::move(system)) };
    });
    return sink;
}

} // namespace isoline::execution
