// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/FileAccess.hpp>

#include <core/Utf8Path.hpp>
#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>
#include <core/platform/FileSystem.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <istream>
#include <memory>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace isoline::cli
{

namespace
{
    /// The most bytes one read asks a stream for.
    constexpr auto ChunkBytes = std::size_t { 1 } << 16;

    /// How many bytes the next read of a source capped at @p maxBytes asks for, @p held already read:
    /// a chunk, or what is left up to one byte past the cap, which is enough to tell a source too large.
    /// Never 0 and never wrapped, @p maxBytes being std::size_t's maximum included.
    /// @param maxBytes The most bytes the source may hold.
    /// @param held How many it gave so far, at most @p maxBytes.
    /// @return The bytes to ask for.
    [[nodiscard]] constexpr std::size_t nextReadBytes(std::size_t maxBytes, std::size_t held) noexcept
    {
        auto const room = maxBytes - held;
        return room < ChunkBytes ? room + 1 : ChunkBytes;
    }
    static_assert(nextReadBytes(SIZE_MAX, 0) == ChunkBytes);
    static_assert(nextReadBytes(SIZE_MAX, SIZE_MAX - 3) == 4);
    static_assert(nextReadBytes(5, 5) == 1);

    /// The most temporary names a write tries beside its target, should earlier runs have left some.
    constexpr auto TemporaryNameAttempts = 16;

    /// A refusal for a file that could not be opened, read or written.
    /// @param reason Why, for the user.
    /// @return The FileError.
    std::unexpected<FileError> unavailable(std::string reason)
    {
        return std::unexpected { FileError { .kind = FileErrorKind::Unavailable,
                                             .reason = std::move(reason) } };
    }

    /// A refusal for a file past its reader's limit.
    /// @return The FileError.
    std::unexpected<FileError> tooLarge()
    {
        return std::unexpected { FileError { .kind = FileErrorKind::TooLarge,
                                             .reason = "larger than its limit" } };
    }

    /// The path that UTF-8 @p text names.
    /// @param text The path as the command line gave it.
    /// @return The path, or why it names none: text that is not UTF-8, on Windows alone.
    std::expected<std::filesystem::path, FileError> nameOf(std::string_view text)
    {
        auto name = core::pathFromUtf8(text);
        if (!name)
            return unavailable(name.error().message()); // uncovered(non-utf8-path)
        return std::move(*name);
    }

    /// One row of OpenErrors: what an error opening a file to read means to the tool.
    struct OpenErrorRow
    {
        core::fs::FsErrorCode code; ///< The file system's error.
        FileErrorKind kind;         ///< What it is to the reader.
        std::string_view reason;    ///< The phrase for the user.
    };

    /// The errors opening an input that the tool tells apart; any other is Unavailable, in the file
    /// system's words. Keyed by the error, a subset of FsErrorCode.
    constexpr auto OpenErrors = std::to_array<OpenErrorRow>({
        { .code = core::fs::FsErrorCode::NoEntry,
          .kind = FileErrorKind::NotFound,
          .reason = "No such file or directory" },
        { .code = core::fs::FsErrorCode::Loop,
          .kind = FileErrorKind::Unavailable,
          .reason = "Too many levels of symbolic links" },
        { .code = core::fs::FsErrorCode::IsDirectory,
          .kind = FileErrorKind::NotARegularFile,
          .reason = "Is a directory" },
        { .code = core::fs::FsErrorCode::NotDirectory,
          .kind = FileErrorKind::Unavailable,
          .reason = "Not a directory" },
    });

    /// What an error opening an input is to the reader.
    /// @param code The file system's error.
    /// @param words How the file system says it, for an error OpenErrors has no row for.
    /// @return Its OpenErrors row's FileError, or Unavailable in @p words.
    std::unexpected<FileError> openFailure(core::fs::FsErrorCode code, std::string words)
    {
        auto const row = std::ranges::find(OpenErrors, code, &OpenErrorRow::code);
        if (row == OpenErrors.end())
            return unavailable(std::move(words));
        return std::unexpected { FileError { .kind = row->kind, .reason = std::string { row->reason } } };
    }

    /// What an error opening an input is to the reader.
    /// @param error The file system's error.
    /// @return Its OpenErrors row's FileError, or Unavailable in the file system's words.
    std::unexpected<FileError> openFailure(core::fs::FsError const& error)
    {
        return openFailure(error.code, error.toString());
    }

    /// Reads @p stream to its end, refusing it once it holds more than @p maxBytes: at most @p maxBytes + 1
    /// bytes are read, into a vector grown by doubling (IFileAccess::read).
    /// @param stream The stream.
    /// @param maxBytes The most bytes it may hold.
    /// @return Its bytes, or why it could not be read.
    std::expected<std::vector<std::byte>, FileError> readBounded(std::istream& stream, std::size_t maxBytes)
    {
        auto bytes = std::vector<std::byte> {};
        while (stream.good())
        {
            auto const wanted = nextReadBytes(maxBytes, bytes.size());
            auto const start = bytes.size();
            bytes.resize(start + wanted);
            stream.read(reinterpret_cast<char*>(bytes.data() + start), static_cast<std::streamsize>(wanted));
            bytes.resize(start + static_cast<std::size_t>(stream.gcount()));
            if (bytes.size() > maxBytes)
                return tooLarge();
        }
        // A read that ends at the end of the stream sets failbit with eofbit; one that fails sets
        // badbit, or failbit alone.
        if (stream.bad() || !stream.eof())
            return unavailable("read error");
        return bytes;
    }

    /// Writes @p bytes to @p stream and flushes it.
    /// @param stream The stream.
    /// @param bytes What to write.
    /// @return Nothing, or a write error when the stream did not take every byte.
    std::expected<void, FileError> writeAll(std::ostream& stream, std::span<std::byte const> bytes)
    {
        stream.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        stream.flush();
        if (!stream.good())
            return unavailable("write error");
        return {};
    }

    /// Opens @p name for writing, truncated, writes @p bytes and closes it.
    /// @param fileSystem The file system.
    /// @param name The file.
    /// @param bytes What to write.
    /// @return Nothing, or why it could not be written.
    std::expected<void, FileError> writeFile(core::platform::FileSystem const& fileSystem,
                                             std::filesystem::path const& name,
                                             std::span<std::byte const> bytes)
    {
        auto stream = fileSystem.openWrite(name);
        if (!stream)
            return unavailable(stream.error());
        return writeAll(**stream, bytes);
    }

    /// The directory @p name is in: its parent, or the current directory for a bare name.
    /// @param name A path.
    /// @return The directory.
    std::filesystem::path directoryOf(std::filesystem::path const& name)
    {
        auto const parent = name.parent_path();
        return parent.empty() ? std::filesystem::path { "." } : parent;
    }

    /// A temporary file this process created, removed when it goes out of scope unless it was renamed
    /// away (release()) or removed already (remove()): so that no path, an exception's included, leaves
    /// it behind.
    class TemporaryFile
    {
      public:
        /// Owns the file at @p path.
        /// @param fileSystem The file system it is in; it must outlive this object.
        /// @param path The file.
        TemporaryFile(core::platform::FileSystem const& fileSystem, std::filesystem::path path):
            _fileSystem { fileSystem }, _path { std::move(path) }
        {
        }

        TemporaryFile(TemporaryFile const&) = delete;
        TemporaryFile(TemporaryFile&&) = delete;
        TemporaryFile& operator=(TemporaryFile const&) = delete;
        TemporaryFile& operator=(TemporaryFile&&) = delete;

        ~TemporaryFile()
        {
            // Unwinding: the removal's failure has no one to report to, and the file keeps a name the
            // next write steps past.
            if (_ownership == Ownership::Owned)
                (void) _fileSystem.remove(_path).has_value();
        }

        /// The file's path.
        /// @return The path.
        [[nodiscard]] std::filesystem::path const& path() const noexcept { return _path; }

        /// Gives the file up: it was renamed over its target.
        void release() noexcept { _ownership = Ownership::Released; }

        /// Removes the file now.
        /// @return Nothing, or why it could not be removed.
        [[nodiscard]] std::expected<bool, std::string> remove()
        {
            _ownership = Ownership::Released;
            return _fileSystem.remove(_path);
        }

      private:
        /// Whether the destructor still removes the file.
        enum class Ownership : uint8_t
        {
            Owned,    ///< It does.
            Released, ///< It was renamed away or removed.
        };

        core::platform::FileSystem const& _fileSystem; ///< The file system it is in.
        std::filesystem::path _path;                   ///< The file.
        Ownership _ownership = Ownership::Owned;       ///< Whether the destructor removes it.
    };

    /// Creates a new, empty temporary file beside @p name, of a name no file has.
    /// @param fileSystem The file system.
    /// @param name The file it will replace.
    /// @return The temporary file's path, or why none could be created.
    std::expected<std::filesystem::path, FileError> createTemporaryBeside(
        core::platform::FileSystem const& fileSystem, std::filesystem::path const& name)
    {
        auto reason = std::string {};
        for (auto const attempt: std::views::iota(0, TemporaryNameAttempts))
        {
            auto temporaryName = name;
            temporaryName.replace_filename(core::pathFromTrustedUtf8(
                std::format(".{}.isoline-{}", core::pathToUtf8(name.filename()), attempt)));
            auto const created = fileSystem.createNewFile(temporaryName);
            if (created)
                return temporaryName;
            reason = created.error();
        }
        return unavailable(std::move(reason));
    }
} // namespace

core::async::Task<std::expected<std::vector<std::byte>, FileError>> SystemFileAccess::read(
    std::string path, std::size_t maxBytes)
{
    using Result = std::expected<std::vector<std::byte>, FileError>;
    if (path == StandardStreamPath)
        co_return readBounded(_streams.input, maxBytes);
    auto const name = nameOf(path);
    if (!name)
        co_return std::unexpected { name.error() }; // uncovered(non-utf8-path)
    // The user named the path, so the host resolves it and follows its links, the file's own included;
    // every decision is on the handle. The open never waits, so a FIFO is refused here, not hung on.
    auto file = co_await _descriptors.openHostFile(*name, core::fs::OpenFlags::None);
    if (!file)
        co_return Result { openFailure(file.error()) };
    auto const stat = co_await (*file)->stat();
    if (!stat)
        co_return Result { unavailable(stat.error().toString()) };
    if (stat->type == core::fs::DescriptorType::Directory)
        co_return Result { openFailure(core::fs::FsErrorCode::IsDirectory, {}) };
    if (stat->type != core::fs::DescriptorType::RegularFile)
        co_return Result { std::unexpected {
            FileError { .kind = FileErrorKind::NotARegularFile, .reason = "not a regular file" } } };
    if (stat->size > maxBytes)
        co_return Result { tooLarge() };
    // The size is what the handle said; a file that grows meanwhile is still read no further than one
    // byte past the limit.
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(static_cast<std::size_t>(stat->size));
    while (true)
    {
        auto const wanted = nextReadBytes(maxBytes, bytes.size());
        auto chunk = co_await (*file)->read(wanted, bytes.size());
        if (!chunk)
            co_return Result { unavailable(chunk.error().toString()) };
        bytes.insert(bytes.end(), chunk->bytes.begin(), chunk->bytes.end());
        if (bytes.size() > maxBytes)
            co_return Result { tooLarge() };
        if (chunk->end == core::fs::StreamEnd::Reached || chunk->bytes.empty())
            co_return Result { std::move(bytes) };
    }
}

std::expected<void, FileError> SystemFileAccess::write(std::string_view path,
                                                       std::span<std::byte const> bytes)
{
    if (path == StandardStreamPath)
        return writeAll(_streams.output, bytes);
    return nameOf(path).and_then([&](std::filesystem::path const& name) -> std::expected<void, FileError> {
        // A device or a FIFO is written in place: renaming over it would replace it with a file.
        if (_fileSystem.exists(name) && !_fileSystem.isRegularFile(name))
            return writeFile(_fileSystem, name, bytes);
        return replace(name, bytes);
    });
}

std::expected<void, FileError> SystemFileAccess::replace(std::filesystem::path const& name,
                                                         std::span<std::byte const> bytes) const
{
    auto mode = _newFileMode;
    if (_fileSystem.exists(name))
    {
        auto const existing = _fileSystem.permissions(name);
        if (!existing)
            return unavailable(existing.error());
        mode = *existing;
    }
    auto created = createTemporaryBeside(_fileSystem, name);
    if (!created)
        return std::unexpected { created.error() };
    auto temporary = TemporaryFile { _fileSystem, std::move(*created) };
    auto const replaced =
        writeFile(_fileSystem, temporary.path(), bytes).and_then([&]() -> std::expected<void, FileError> {
            if (auto set = _fileSystem.setPermissions(temporary.path(), mode); !set)
                return unavailable(std::move(set).error());
            if (auto synced = _fileSystem.syncFile(temporary.path()); !synced)
                return unavailable(std::move(synced).error());
            if (auto moved = _fileSystem.replaceFile(temporary.path(), name); !moved)
                return unavailable(std::move(moved).error());
            temporary.release();
            return {};
        });
    if (!replaced)
    {
        // The temporary file is ours, and the target was never touched. A removal that fails leaves
        // it behind, under a name the next write steps past, and the write's own failure is the one
        // reported.
        if (auto const removed = temporary.remove(); !removed)
            return unavailable(std::format(
                "{}; the temporary file is left behind: {}", replaced.error().reason, removed.error()));
        return replaced;
    }
    // The file is in place; this makes its new name survive a power loss.
    if (auto synced = _fileSystem.syncDirectory(directoryOf(name)); !synced)
        return unavailable(std::format("written, but not synced to the disk: {}", synced.error()));
    return {};
}

bool SystemFileAccess::isTerminal(std::string_view path) const
{
    return path == StandardStreamPath && _streams.outputDevice == OutputDevice::Terminal;
}

bool SystemFileAccess::isSameFile(std::string_view first, std::string_view second) const
{
    // A standard stream is no file, and text that names no path (not UTF-8, on Windows alone) names none.
    auto const firstName = nameOf(first);
    auto const secondName = nameOf(second);
    if (first == StandardStreamPath || second == StandardStreamPath || !firstName || !secondName)
        return false;
    // Two existing files are the same when they are one file, through a link or not. core-cpp's
    // FileSystem has no such query, so this asks std::filesystem, of the host's files.
    auto error = std::error_code {};
    if (_fileSystem.exists(*firstName) && _fileSystem.exists(*secondName))
        if (auto const same = std::filesystem::equivalent(*firstName, *secondName, error); !error)
            return same;
    // An output to be is the input when both spell one path, relative ones from the current directory.
    auto const resolved = [this](std::filesystem::path const& name) {
        return _fileSystem.weaklyCanonical(name.is_absolute() ? name : _fileSystem.currentPath() / name);
    };
    return resolved(*firstName) == resolved(*secondName);
}

} // namespace isoline::cli
