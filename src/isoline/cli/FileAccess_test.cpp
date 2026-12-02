// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <limits>
#include <ranges>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/testing/DecoratedFileSystem.hpp>
#include <isoline/cli/testing/FaultyFileSystem.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using core::platform::NativeFileSystem;
using core::platform::testing::InMemoryFileSystem;
using isoline::cli::FileError;
using isoline::cli::FileErrorKind;
using isoline::cli::OutputDevice;
using isoline::cli::StandardStreamPath;
using isoline::cli::StandardStreams;
using isoline::cli::SystemFileAccess;
using isoline::cli::testing::DecoratedFileSystem;
using isoline::cli::testing::Fault;
using isoline::cli::testing::FaultyFileSystem;
using isoline::testing::MemoryFileSystemFixture;
using isoline::testing::NativeFileSystemFixture;
using std::filesystem::perms;

namespace
{

/// The mode the tests give a new file.
constexpr auto NewFileMode = perms::owner_read | perms::owner_write | perms::group_read;

/// The bytes of @p text.
std::vector<std::byte> bytesOf(std::string_view text)
{
    auto const bytes = std::as_bytes(std::span { text });
    return { bytes.begin(), bytes.end() };
}

/// A fresh directory of this suite under the build tree, emptied first.
std::filesystem::path scratchDirectory(std::string_view name)
{
    auto const directory = std::filesystem::path { ISOLINE_CLI_SCRATCH_DIR } / name;
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    return directory;
}

/// Standard streams over string streams, standard output no terminal.
struct Streams
{
    std::istringstream input;
    std::ostringstream output;

    [[nodiscard]] StandardStreams streams(OutputDevice device = OutputDevice::Other)
    {
        return StandardStreams { .input = input, .output = output, .outputDevice = device };
    }
};

} // namespace

TEST_CASE("SystemFileAccess.files")
{
    auto descriptors = NativeFileSystemFixture {};
    auto streams = Streams {};
    auto const fileSystem = NativeFileSystem {};
    auto files = SystemFileAccess { fileSystem, descriptors.fileSystem(), streams.streams(), NewFileMode };
    auto const directory = scratchDirectory("files");
    auto const path = core::pathToUtf8(directory / "a.bin");
    // Every byte value, line ends among them, survives the round trip.
    auto contents = std::vector<std::byte> {};
    for (auto const value: std::views::iota(0, 256))
        contents.push_back(static_cast<std::byte>(value));

    SECTION("a written file reads back")
    {
        REQUIRE(files.write(path, contents).has_value());
        auto const read = descriptors.run(files.read(path, contents.size()));
        REQUIRE(read.has_value());
        CHECK(*read == contents);
        // Writing replaces what the file held, and leaves no temporary file behind.
        REQUIRE(files.write(path, bytesOf("x")).has_value());
        CHECK(descriptors.run(files.read(path, 1)) == bytesOf("x"));
        CHECK(std::ranges::distance(std::filesystem::directory_iterator { directory }) == 1);
    }
    SECTION("a file past the limit is refused")
    {
        REQUIRE(files.write(path, contents).has_value());
        auto const read = descriptors.run(files.read(path, contents.size() - 1));
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error().kind == FileErrorKind::TooLarge);
    }
    SECTION("a missing file")
    {
        auto const read = descriptors.run(files.read(core::pathToUtf8(directory / "missing"), 1));
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error().kind == FileErrorKind::NotFound);
        CHECK(read.error().reason == "No such file or directory");
        auto const inMissing = descriptors.run(files.read(core::pathToUtf8(directory / "missing" / "a"), 1));
        REQUIRE_FALSE(inMissing.has_value());
        CHECK(inMissing.error().kind == FileErrorKind::NotFound);
    }
    SECTION("a name that is not UTF-8 names no file")
    {
        // On Windows it names none at all; elsewhere it names a file that is not there.
        auto const read = descriptors.run(files.read(core::pathToUtf8(directory) + "/\xff", 1));
        REQUIRE_FALSE(read.has_value());
        CHECK((read.error().kind == FileErrorKind::Unavailable
               || read.error().kind == FileErrorKind::NotFound));
    }
    SECTION("a directory reads as no file")
    {
        // Decided on its handle, by the name of its directory, and by a name that ends in none.
        for (auto const& name: { core::pathToUtf8(directory),
                                 core::pathToUtf8(directory) + "/",
                                 core::pathToUtf8(directory / "."),
                                 core::pathToUtf8(directory / "..") })
        {
            INFO(name);
            auto const read = descriptors.run(files.read(name, 1));
            REQUIRE_FALSE(read.has_value());
            CHECK(read.error().kind == FileErrorKind::NotARegularFile);
            CHECK(read.error().reason == "Is a directory");
        }
        auto const missing = descriptors.run(files.read(core::pathToUtf8(directory / "missing") + "/", 1));
        REQUIRE_FALSE(missing.has_value());
        CHECK(missing.error().kind == FileErrorKind::NotFound);
    }
    SECTION("a file in a missing directory cannot be written")
    {
        auto const written = files.write(core::pathToUtf8(directory / "missing" / "a.bin"), contents);
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().kind == FileErrorKind::Unavailable);
        CHECK_FALSE(written.error().reason.empty());
    }
    SECTION("the same file, by two names")
    {
        REQUIRE(files.write(path, contents).has_value());
        std::filesystem::create_hard_link(directory / "a.bin", directory / "b.bin");
        CHECK(files.isSameFile(path, core::pathToUtf8(directory / "b.bin")));
        CHECK(files.isSameFile(path, core::pathToUtf8(directory / "." / "a.bin")));
        CHECK_FALSE(files.isSameFile(path, core::pathToUtf8(directory / "c.bin")));
        // A file to be, spelled two ways.
        CHECK(files.isSameFile(core::pathToUtf8(directory / "c.bin"),
                               core::pathToUtf8(directory / "." / "c.bin")));
        CHECK_FALSE(files.isSameFile(StandardStreamPath, StandardStreamPath));
        CHECK_FALSE(files.isSameFile(path, StandardStreamPath));
        // A relative name of a file to be is resolved from the current directory.
        CHECK(
            files.isSameFile("isoline-cli-missing.bin",
                             core::pathToUtf8(std::filesystem::current_path() / "isoline-cli-missing.bin")));
        // `-` is standard output, never a file named so.
        CHECK_FALSE(
            files.isSameFile(core::pathToUtf8(std::filesystem::current_path() / "-"), StandardStreamPath));
        // A name that is not UTF-8 is no other file, on either side: on Windows it names none at all,
        // elsewhere a file that is not there.
        auto const notUtf8 = core::pathToUtf8(directory) + "/\xff";
        CHECK_FALSE(files.isSameFile(notUtf8, path));
        CHECK_FALSE(files.isSameFile(path, notUtf8));
    }
}

TEST_CASE("SystemFileAccess.failedWriteKeepsTheOldFile")
{
    auto descriptors = NativeFileSystemFixture {};
    auto streams = Streams {};
    auto inner = InMemoryFileSystem {};
    inner.addDirectory("/work");
    inner.addFile("/work/a.wasm", "old");
    auto const writeWith = [&](Fault fault) {
        auto const fileSystem = FaultyFileSystem { inner, { fault } };
        auto files =
            SystemFileAccess { fileSystem, descriptors.fileSystem(), streams.streams(), NewFileMode };
        return files.write("/work/a.wasm", bytesOf("new"));
    };
    for (auto const fault: { Fault::Permissions,
                             Fault::CreateNewFile,
                             Fault::OpenWrite,
                             Fault::Write,
                             Fault::SetPermissions,
                             Fault::SyncFile,
                             Fault::ReplaceFile })
    {
        INFO(static_cast<int>(fault));
        auto const written = writeWith(fault);
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().kind == FileErrorKind::Unavailable);
        CHECK(inner.readFile("/work/a.wasm") == "old");
        // The temporary file is gone.
        auto const entries = inner.listDirectory("/work");
        REQUIRE(entries.has_value());
        CHECK(entries->size() == 1);
    }
    SECTION("a directory that cannot be synced: the file is written, and the failure reported")
    {
        auto const written = writeWith(Fault::SyncDirectory);
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().reason.starts_with("written, but not synced to the disk: "));
        CHECK(inner.readFile("/work/a.wasm") == "new");
    }
    SECTION("a temporary file that cannot be removed is named")
    {
        auto const fileSystem = FaultyFileSystem { inner, { Fault::SyncFile, Fault::Remove } };
        auto files =
            SystemFileAccess { fileSystem, descriptors.fileSystem(), streams.streams(), NewFileMode };
        auto const written = files.write("/work/a.wasm", bytesOf("new"));
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().reason == "syncFile failed; the temporary file is left behind: remove failed");
        CHECK(inner.readFile("/work/a.wasm") == "old");
    }
    SECTION("an exception removes the temporary file too")
    {
        auto const fileSystem = FaultyFileSystem { inner, { Fault::SyncFileThrows } };
        auto files =
            SystemFileAccess { fileSystem, descriptors.fileSystem(), streams.streams(), NewFileMode };
        auto const write = [&] {
            return files.write("/work/a.wasm", bytesOf("new")).has_value();
        };
        CHECK_THROWS_AS(write(), std::runtime_error);
        CHECK(inner.readFile("/work/a.wasm") == "old");
        auto const entries = inner.listDirectory("/work");
        REQUIRE(entries.has_value());
        CHECK(entries->size() == 1);
    }
}

namespace
{

/// SystemFileAccess reading the in-memory model through a DecoratedFileSystem.
struct ModelReads
{
    MemoryFileSystemFixture model;
    DecoratedFileSystem decorated { model.model() };
    Streams streams;
    InMemoryFileSystem writes;
    SystemFileAccess files { writes, decorated, streams.streams(), NewFileMode };

    /// Reads @p path within @p maxBytes.
    [[nodiscard]] std::expected<std::vector<std::byte>, FileError> read(std::string_view path,
                                                                        std::size_t maxBytes)
    {
        return model.run(files.read(std::string { path }, maxBytes));
    }
};

} // namespace

TEST_CASE("FileAccess.readIsCapped")
{
    // M9: a file past the cap is refused on its handle's size, before a byte is read or allocated.
    auto reads = ModelReads {};
    constexpr auto MiB = std::size_t { 1 } << 20;
    reads.model.model().addFile("work/large.wasm", std::string(2 * MiB, 'x'));
    auto const refused = reads.read("/work/large.wasm", MiB);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().kind == FileErrorKind::TooLarge);
    CHECK(reads.decorated.reads == 0);
    // At the cap it is read, in chunks.
    auto const read = reads.read("/work/large.wasm", 2 * MiB);
    REQUIRE(read.has_value());
    CHECK(read->size() == 2 * MiB);
    CHECK(reads.decorated.reads > 0);
}

TEST_CASE("FileAccess.readUncappedByTheLargestLimit")
{
    // A limit of std::size_t's maximum reads the whole file: one byte past it would wrap to none.
    auto reads = ModelReads {};
    reads.model.model().addFile("work/small.wasm", std::string(3, 'x'));
    auto const read = reads.read("/work/small.wasm", std::numeric_limits<std::size_t>::max());
    REQUIRE(read.has_value());
    CHECK(read->size() == 3);
}

namespace
{

/// Appends @p bytes to @p path of @p fileSystem's root, once.
/// @param fileSystem The model; it outlives the task.
/// @param path The file, relative to the root.
/// @param bytes What to append.
core::async::Task<void> grow(core::fs::IDescriptorFileSystem* fileSystem, std::string path, std::string bytes)
{
    auto root = co_await fileSystem->openPreopen(
        "/", core::fs::DescriptorFlags::Read | core::fs::DescriptorFlags::MutateDirectory);
    REQUIRE(root.has_value());
    auto file = co_await (*root)->openAt(core::fs::SymlinkPolicy::NoFollow,
                                         std::move(path),
                                         core::fs::OpenFlags::None,
                                         core::fs::DescriptorFlags::Read | core::fs::DescriptorFlags::Write);
    REQUIRE(file.has_value());
    auto const content = std::as_bytes(std::span { bytes });
    auto const appended = co_await (*file)->append({ content.begin(), content.end() });
    REQUIRE(appended.has_value());
}

} // namespace

TEST_CASE("FileAccess.readOfAGrowingFileIsCapped")
{
    // The cap holds for what is read, not only for the size the handle had: a file that grows past it
    // after its stat is refused at one byte past the cap.
    auto reads = ModelReads {};
    reads.model.model().addFile("work/a.wasm", "abc");
    auto grown = false;
    reads.decorated.beforeRead = [&]() -> core::async::Task<void> {
        if (std::exchange(grown, true))
            return isoline::testing::completedTask();
        return grow(&reads.model.model(), "work/a.wasm", "de");
    };
    auto const read = reads.read("/work/a.wasm", 3);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error().kind == FileErrorKind::TooLarge);
}

TEST_CASE("SystemFileAccess.readDecidesOnTheHandle")
{
    auto reads = ModelReads {};
    reads.model.model().addFile("work/a.wasm", "(module)");
    reads.model.model().addSymlink("work/link.wasm", "a.wasm");
    reads.model.model().addSymlink("elsewhere/absolute.wasm", "/work/a.wasm");
    reads.model.model().addSymlink("work/loop.wasm", "loop.wasm");
    reads.model.model().addDirectory("work/directory");
    auto const refusal = [&](std::string_view path) {
        auto const read = reads.read(path, 64);
        REQUIRE_FALSE(read.has_value());
        return read.error();
    };
    SECTION("a regular file, by its directory or bare")
    {
        CHECK(reads.read("/work/a.wasm", 64) == bytesOf("(module)"));
        CHECK(reads.read("work/a.wasm", 64) == bytesOf("(module)"));
    }
    SECTION("a symbolic link the user named is followed, to an absolute target too")
    {
        CHECK(reads.read("/work/link.wasm", 64) == bytesOf("(module)"));
        CHECK(reads.read("/elsewhere/absolute.wasm", 64) == bytesOf("(module)"));
        auto const error = refusal("/work/loop.wasm");
        CHECK(error.kind == FileErrorKind::Unavailable);
        CHECK(error.reason == "Too many levels of symbolic links");
    }
    SECTION("a directory, however it is named")
    {
        for (auto const* path: { "/work/directory", "/work/directory/", "/work/.", "/work/directory/.." })
        {
            INFO(path);
            auto const error = refusal(path);
            CHECK(error.kind == FileErrorKind::NotARegularFile);
            CHECK(error.reason == "Is a directory");
        }
    }
    SECTION("what is missing")
    {
        CHECK(refusal("/work/b.wasm").kind == FileErrorKind::NotFound);
        CHECK(refusal("/elsewhere/b.wasm").kind == FileErrorKind::NotFound);
    }
    SECTION("a file in the way of a directory")
    {
        auto const error = refusal("/work/a.wasm/b.wasm");
        CHECK(error.kind == FileErrorKind::Unavailable);
        CHECK(error.reason == "Not a directory");
    }
    SECTION("the file system failing: an error the reader does not tell apart is in its words")
    {
        using isoline::testing::FailedOperation;
        using isoline::testing::OperationFailure;
        auto const expectIo = [&] {
            auto const error = refusal("/work/a.wasm");
            CHECK(error.kind == FileErrorKind::Unavailable);
            CHECK(error.reason.starts_with("io"));
        };
        reads.decorated.hostOpenFailure = core::fs::FsErrorCode::Io;
        expectIo();
        for (auto const operation: { FailedOperation::Stat, FailedOperation::Read })
        {
            reads.decorated.faults().failures.push_back(OperationFailure {
                .operation = operation, .path = "/work/a.wasm", .code = core::fs::FsErrorCode::Io });
            expectIo();
        }
    }
}

TEST_CASE("FileAccess.emptyReadEndsTheFile")
{
    // A read that answers no bytes yet says More ends the file there, rather than asking again: what was
    // read is the file. The model would give the bytes to a second read.
    auto reads = ModelReads {};
    reads.model.model().addFile("work/a.wasm", "abc");
    reads.decorated.faults().emptyReads = 1;
    auto const read = reads.read("/work/a.wasm", 64);
    REQUIRE(read.has_value());
    CHECK(read->empty());
    CHECK(reads.decorated.reads == 1);
}

TEST_CASE("SystemFileAccess.inMemory")
{
    auto descriptors = NativeFileSystemFixture {};
    auto streams = Streams {};
    auto fileSystem = InMemoryFileSystem {};
    fileSystem.addDirectory("/work");
    fileSystem.setCurrentPath("/work");
    auto files = SystemFileAccess { fileSystem, descriptors.fileSystem(), streams.streams(), NewFileMode };
    SECTION("a bare name is written in the current directory")
    {
        REQUIRE(files.write("a.wasm", bytesOf("new")).has_value());
        CHECK(fileSystem.readFile("/work/a.wasm") == "new");
    }
    SECTION("files the host does not have are compared by their paths")
    {
        fileSystem.addFile("/work/a.wasm", "a");
        fileSystem.addFile("/work/b.wasm", "b");
        CHECK(files.isSameFile("/work/a.wasm", "/work/./a.wasm"));
        CHECK(files.isSameFile("a.wasm", "/work/a.wasm"));
        CHECK(files.isSameFile("c.wasm", "/work/c.wasm"));
        CHECK_FALSE(files.isSameFile("/work/a.wasm", "/work/b.wasm"));
    }
}

TEST_CASE("SystemFileAccess.temporaryNames")
{
    auto descriptors = NativeFileSystemFixture {};
    auto streams = Streams {};
    auto fileSystem = InMemoryFileSystem {};
    fileSystem.addDirectory("/work");
    auto files = SystemFileAccess { fileSystem, descriptors.fileSystem(), streams.streams(), NewFileMode };
    SECTION("those earlier runs left are stepped past")
    {
        for (auto const attempt: std::views::iota(0, 15))
            fileSystem.addFile(std::format("/work/.a.wasm.isoline-{}", attempt), "stale");
        REQUIRE(files.write("/work/a.wasm", bytesOf("new")).has_value());
        CHECK(fileSystem.readFile("/work/a.wasm") == "new");
        CHECK(fileSystem.readFile("/work/.a.wasm.isoline-0") == "stale");
    }
    SECTION("when every one is taken, the write fails")
    {
        for (auto const attempt: std::views::iota(0, 16))
            fileSystem.addFile(std::format("/work/.a.wasm.isoline-{}", attempt), "stale");
        auto const written = files.write("/work/a.wasm", bytesOf("new"));
        REQUIRE_FALSE(written.has_value());
        CHECK_FALSE(fileSystem.exists("/work/a.wasm"));
    }
}

TEST_CASE("SystemFileAccess.standardStreams")
{
    auto descriptors = NativeFileSystemFixture {};
    auto streams = Streams {};
    streams.input.str("(module)");
    auto const fileSystem = InMemoryFileSystem {};
    auto files = SystemFileAccess { fileSystem, descriptors.fileSystem(), streams.streams(), NewFileMode };
    SECTION("reading - reads standard input")
    {
        CHECK(descriptors.run(files.read(std::string { StandardStreamPath }, 8)) == bytesOf("(module)"));
    }
    SECTION("standard input past the limit is refused")
    {
        auto const read = descriptors.run(files.read(std::string { StandardStreamPath }, 7));
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error().kind == FileErrorKind::TooLarge);
    }
    SECTION("standard input longer than a read's chunk is read whole, up to a limit it meets exactly")
    {
        // Several chunks, the last one partial, under a limit far past a chunk and then at the size.
        auto const text = std::string(200'003, 'w');
        streams.input.str(text);
        CHECK(descriptors.run(files.read(std::string { StandardStreamPath }, 1U << 20)) == bytesOf(text));
        streams.input.clear();
        streams.input.str(text);
        CHECK(descriptors.run(files.read(std::string { StandardStreamPath }, text.size())) == bytesOf(text));
    }
    SECTION("writing - writes standard output")
    {
        REQUIRE(files.write(StandardStreamPath, bytesOf("text")).has_value());
        CHECK(streams.output.str() == "text");
    }
    SECTION("a standard output that fails")
    {
        streams.output.setstate(std::ios::badbit);
        auto const written = files.write(StandardStreamPath, bytesOf("text"));
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().kind == FileErrorKind::Unavailable);
    }
    SECTION("a standard input that fails")
    {
        streams.input.setstate(std::ios::badbit);
        auto const read = descriptors.run(files.read(std::string { StandardStreamPath }, 8));
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error().kind == FileErrorKind::Unavailable);
    }
    SECTION("a standard input that failed short of its end")
    {
        // failbit without eofbit: the stream stopped, but not at its end, so what it held is unknown.
        streams.input.setstate(std::ios::failbit);
        auto const read = descriptors.run(files.read(std::string { StandardStreamPath }, 8));
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error().kind == FileErrorKind::Unavailable);
    }
}

TEST_CASE("SystemFileAccess.terminal")
{
    auto descriptors = NativeFileSystemFixture {};
    auto streams = Streams {};
    auto const fileSystem = InMemoryFileSystem {};
    auto const toTerminal = SystemFileAccess {
        fileSystem, descriptors.fileSystem(), streams.streams(OutputDevice::Terminal), NewFileMode
    };
    CHECK(toTerminal.isTerminal(StandardStreamPath));
    CHECK_FALSE(toTerminal.isTerminal("a.wasm"));
    auto const toPipe = SystemFileAccess {
        fileSystem, descriptors.fileSystem(), streams.streams(OutputDevice::Other), NewFileMode
    };
    CHECK_FALSE(toPipe.isTerminal(StandardStreamPath));
}
