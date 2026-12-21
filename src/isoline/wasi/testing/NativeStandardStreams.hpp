// SPDX-License-Identifier: Apache-2.0
#pragma once
// Native standard streams for a test (P14a D11): core-cpp's own streams (core::net::openStandardStreams) over
// files of a temporary directory the test made, never the test process's own stdio. A regular file is a
// StreamKind::Blocking handle on every OS, so each read and write runs on the blocking executor, which is the
// WasiFixture's loop here (core-cpp's single-threaded configuration): a GuestRig's drive turns it.

#include <core/net/StandardStreams.hpp>
#include <core/platform/Types.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
    #include <sys/stat.h>

    #include <fcntl.h>
    #include <io.h>
    #include <share.h>
#else
    #include <fcntl.h>
    #include <unistd.h>
#endif

#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

namespace isoline::wasi::testing
{

/// How a test file is opened.
enum class FileAccess : uint8_t
{
    Read,  ///< For reading; an existing file.
    Write, ///< For writing; created or truncated.
};

/// A file descriptor of the C runtime the test opened, closed when this goes.
class OwnedFile
{
  public:
    /// Opens @p path for @p access (REQUIREd to open).
    OwnedFile(std::filesystem::path const& path, FileAccess access): _descriptor { open(path, access) }
    {
        REQUIRE(_descriptor >= 0);
    }

    ~OwnedFile()
    {
#ifdef _WIN32
        _close(_descriptor);
#else
        ::close(_descriptor);
#endif
    }

    OwnedFile(OwnedFile const&) = delete;
    OwnedFile& operator=(OwnedFile const&) = delete;
    OwnedFile(OwnedFile&&) = delete;
    OwnedFile& operator=(OwnedFile&&) = delete;

    /// The OS handle of the descriptor: the descriptor itself on POSIX, its HANDLE on Windows.
    [[nodiscard]] core::platform::NativeHandle handle() const noexcept
    {
#ifdef _WIN32
        return reinterpret_cast<core::platform::NativeHandle>(_get_osfhandle(_descriptor));
#else
        return _descriptor;
#endif
    }

  private:
    [[nodiscard]] static int open(std::filesystem::path const& path, FileAccess access) noexcept
    {
#ifdef _WIN32
        auto descriptor = -1;
        auto const flags = access == FileAccess::Read ? (_O_RDONLY | _O_BINARY)
                                                      : (_O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY);
        if (_wsopen_s(&descriptor, path.c_str(), flags, _SH_DENYNO, _S_IREAD | _S_IWRITE) != 0)
            return -1;
        return descriptor;
#else
        auto const flags = access == FileAccess::Read ? O_RDONLY : (O_WRONLY | O_CREAT | O_TRUNC);
        return ::open(path.c_str(), flags | O_CLOEXEC, 0600);
#endif
    }

    int _descriptor;
};

/// Which standard stream a file serves.
enum class StandardFile : uint8_t
{
    Input,  ///< Standard input.
    Output, ///< Standard output.
    Error,  ///< Standard error.
};

/// How a test's standard output and error files are opened.
enum class OutputAccess : uint8_t
{
    Writable, ///< For writing: what is written reaches the file.
    ReadOnly, ///< For reading only: every write fails at the OS (EBADF; ERROR_ACCESS_DENIED on Windows).
};

/// Standard streams over three files of a temporary directory: `stdin` holding the given text, `stdout` and
/// `stderr`, and core-cpp's native streams over them, installed in a WasiFixture with the terminals core-cpp
/// sees (none: a file is never a terminal).
class NativeStandardStreams
{
  public:
    /// The files and streams, installed in @p fixture, which they outlive the use of.
    /// @param fixture The fixture whose services read and write them.
    /// @param input What standard input holds.
    /// @param outputs How standard output and error are opened.
    NativeStandardStreams(WasiFixture& fixture, std::string_view input, OutputAccess outputs):
        _input { seeded(pathOf(StandardFile::Input), input), FileAccess::Read },
        _output { opened(pathOf(StandardFile::Output), outputs), accessOf(outputs) },
        _error { opened(pathOf(StandardFile::Error), outputs), accessOf(outputs) },
        _streams { core::net::openStandardStreams(
            fixture.loop(),
            fixture.loop(),
            core::net::StandardStreamHandles {
                .input = _input.handle(), .output = _output.handle(), .error = _error.handle() }) }
    {
        fixture.useInput(*_streams.input);
        fixture.useOutput(*_streams.output);
        fixture.useError(*_streams.error);
        fixture.useTerminals(terminals());
    }

    /// Which of the files core-cpp sees as terminals.
    [[nodiscard]] TerminalPresence terminals() const noexcept
    {
        auto const of = [](core::platform::NativeHandle handle) {
            return core::platform::isTerminal(handle) ? Terminal::Present : Terminal::Absent;
        };
        return TerminalPresence { .input = of(_input.handle()),
                                  .output = of(_output.handle()),
                                  .error = of(_error.handle()) };
    }

    /// What the file of @p which holds now.
    [[nodiscard]] std::string text(StandardFile which) const
    {
        // Read whole by its size: slurped through an istreambuf_iterator instead, GCC 14's release build
        // reports a potential null dereference of the stream buffer (-Werror=null-dereference).
        auto const path = pathOf(which);
        auto file = std::ifstream { path, std::ios::binary };
        auto text = std::string(static_cast<std::size_t>(std::filesystem::file_size(path)), '\0');
        file.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(file.gcount()));
        return text;
    }

  private:
    /// The path of @p which's file.
    [[nodiscard]] std::filesystem::path pathOf(StandardFile which) const
    {
        switch (which)
        {
            case StandardFile::Input: return _directory.path() / "stdin";
            case StandardFile::Output: return _directory.path() / "stdout";
            case StandardFile::Error: return _directory.path() / "stderr";
        }
        return {};
    }

    /// Writes @p text to @p path.
    static void writeFile(std::filesystem::path const& path, std::string_view text)
    {
        auto file = std::ofstream { path, std::ios::binary };
        file << text;
    }

    /// @p path, after writing @p text to it.
    [[nodiscard]] static std::filesystem::path seeded(std::filesystem::path path, std::string_view text)
    {
        writeFile(path, text);
        return path;
    }

    /// How an output file of @p access is opened.
    [[nodiscard]] static FileAccess accessOf(OutputAccess access) noexcept
    {
        return access == OutputAccess::Writable ? FileAccess::Write : FileAccess::Read;
    }

    /// An output file at @p path, opened as @p access says (a read-only one is created empty first).
    [[nodiscard]] static std::filesystem::path opened(std::filesystem::path path, OutputAccess access)
    {
        if (access == OutputAccess::ReadOnly)
            writeFile(path, {});
        return path;
    }

    core::testing::ScopedTempDir _directory { "isoline-wasi-stdio" };
    OwnedFile _input;
    OwnedFile _output;
    OwnedFile _error;
    core::net::StandardStreams _streams;
};

} // namespace isoline::wasi::testing
