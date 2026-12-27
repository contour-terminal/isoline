// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/DebugStreams.hpp>

#include <core/Utf8Path.hpp>
#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/NetError.hpp>
#include <core/net/StandardStreams.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/Debuggee.hpp>

namespace isoline::cli
{

namespace
{
    /// How long a write waits before it asks again whether there is room.
    constexpr auto RoomPause = std::chrono::milliseconds { 1 };

    /// The most bytes one read of a file takes.
    constexpr auto MaxReadBytes = std::size_t { 65536 };

    [[nodiscard]] core::net::NetError netErrorOf(core::fs::FsError const& error)
    {
        return core::net::makeNetError(core::net::NetErrorCode::SystemError, 0, error.toString());
    }

    [[nodiscard]] std::unexpected<std::string> cannotOpen(std::string_view path, std::string_view why)
    {
        return std::unexpected { std::format("cannot open {}: {}", path, why) };
    }
} // namespace

SinkOutputStream::SinkOutputStream(core::net::EventLoop& loop,
                                   dap::IOutputSink& sink,
                                   std::shared_ptr<RoomSignal const> room,
                                   dap::OutputCategory category) noexcept:
    _loop { &loop }, _sink { &sink }, _room { std::move(room) }, _category { category }
{
}

core::async::Task<std::expected<std::size_t, core::net::NetError>> SinkOutputStream::write(
    std::vector<std::byte> bytes)
{
    // A flow that was given up is still on the loop when the stream is gone: it keeps what it needs itself.
    auto const room = _room;
    auto* const loop = _loop;
    // Counted before the write: room that comes between the two is not missed.
    auto const before = room->count();
    if (_sink->write(_category, bytes) == dap::Room::Full)
        while (room->count() == before)
            co_await loop->delay(RoomPause);
    co_return bytes.size();
}

FileInputStream::FileInputStream(std::unique_ptr<core::fs::IDescriptor> file) noexcept:
    _file { std::move(file) }
{
}

core::async::Task<std::expected<core::net::StreamRead, core::net::NetError>> FileInputStream::read(
    std::size_t maxBytes)
{
    if (maxBytes == 0)
        co_return core::net::StreamRead {};
    auto chunk = co_await _file->read(std::min(maxBytes, MaxReadBytes), _offset);
    if (!chunk)
        co_return std::unexpected { netErrorOf(chunk.error()) };
    _offset += chunk->bytes.size();
    auto const end = chunk->bytes.empty() ? core::net::InputEnd::Reached : core::net::InputEnd::More;
    co_return core::net::StreamRead { .bytes = std::move(chunk->bytes), .end = end };
}

FileOutputStream::FileOutputStream(std::shared_ptr<OutputFile const> file) noexcept: _file { std::move(file) }
{
}

core::async::Task<std::expected<std::size_t, core::net::NetError>> FileOutputStream::write(
    std::vector<std::byte> bytes)
{
    auto const written = co_await _file->descriptor->append(std::move(bytes));
    if (!written)
        co_return std::unexpected { netErrorOf(written.error()) };
    co_return *written;
}

core::async::Task<std::expected<std::unique_ptr<core::net::IInputStream>, std::string>> openInputFile(
    core::fs::IDescriptorFileSystem* files, std::string path)
{
    auto const host = core::pathFromUtf8(path);
    if (!host)
        co_return cannotOpen(path, host.error().message()); // uncovered(non-utf8-path)
    auto file = co_await files->openHostFile(*host, core::fs::OpenFlags::None);
    if (!file)
        co_return cannotOpen(path, file.error().toString());
    // A pipe has no place to read at, and would look like an empty file to the guest.
    if (auto const first = co_await (*file)->read(1, 0); !first)
        co_return std::unexpected { std::format(
            "{} is no file that can be read from its start: {}", path, first.error().toString()) };
    co_return std::make_unique<FileInputStream>(*std::move(file));
}

core::async::Task<std::expected<std::unique_ptr<core::fs::IDescriptor>, std::string>> openOutputFile(
    core::fs::IDescriptorFileSystem* files, std::string path, OldContents old)
{
    using core::fs::DescriptorFlags;
    using core::fs::OpenFlags;
    auto const host = core::pathFromUtf8(path);
    if (!host)
        co_return cannotOpen(path, host.error().message()); // uncovered(non-utf8-path)
    auto const parent = host->has_parent_path() ? host->parent_path() : std::filesystem::path { "." };
    auto const directory =
        co_await files->openPreopen(parent, DescriptorFlags::Read | DescriptorFlags::MutateDirectory);
    if (!directory)
        co_return cannotOpen(path, directory.error().toString());
    auto file = co_await (*directory)
                    ->openAt(core::fs::SymlinkPolicy::Follow,
                             core::pathToUtf8(host->filename()),
                             old == OldContents::Emptied ? OpenFlags::Create | OpenFlags::Truncate
                                                         : OpenFlags::Create,
                             DescriptorFlags::Write);
    if (!file)
        co_return cannotOpen(path, file.error().toString());
    co_return *std::move(file);
}

} // namespace isoline::cli
