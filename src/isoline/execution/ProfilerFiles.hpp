// SPDX-License-Identifier: Apache-2.0
#pragma once

// perf's files, as the host's profiler sink writes them: where each lies and how it is opened (ProfilerFiles,
// one row per ProfilerFile), the system the sink reaches them through (IProfilerSystem, the DI seam over the
// file system, the process and the clock), and the sink itself (FileProfilerSink), whose logic tests drive
// over a recording system instead of the real /tmp and working directory. The host's system is a
// CMake-selected file: Linux's opens perf's files (ProfilerSinkLinux.cpp), every other host has none
// (ProfilerSinkPortable.cpp).
//
// Neither file follows a symbolic link (O_NOFOLLOW): a link planted at the path in /tmp redirects nothing,
// the open is refused. The perf map is opened to append and never truncated: perf names it after the
// process, so another JIT of the process (Qt's V4, a second runtime) writes the same file, and its symbols
// survive ours. The jitdump is created afresh: it starts with its header, and a file of an earlier process
// with the same id holds no record of this one.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

#include <isoline/execution/Profiler.hpp>

namespace isoline::execution
{

/// Why the system refused a file operation of the profiler's.
enum class FileFailure : uint8_t
{
    Interrupted, ///< A signal interrupted it before it did anything (EINTR): it is tried again.
    Refused,     ///< The system refused it.
};

/// How a profiler file is opened.
enum class FileCreation : uint8_t
{
    Append, ///< Created when absent, else kept and written after its end.
    Afresh, ///< Created when absent, else emptied first.
};

/// How `perf record` learns of a file.
enum class PerfMarking : uint8_t
{
    None,           ///< It does not: perf reads the file by its name (the perf map).
    MapsExecutable, ///< Its first page is mapped readable and executable, perf's mmap event naming it.
};

/// One row of ProfilerFiles: a file, its path for a process (prefix, process id, suffix), and how it is
/// opened.
struct ProfilerFileRow
{
    ProfilerFile file;       ///< The file; equal to the row's index.
    std::string_view prefix; ///< Its path before the process id.
    std::string_view suffix; ///< Its path after the process id.
    FileCreation creation;   ///< How it is opened.
    PerfMarking marking;     ///< How perf learns of it.
};

/// Every ProfilerFile, in enumerator order.
inline constexpr auto ProfilerFiles = std::to_array<ProfilerFileRow>({
    { .file = ProfilerFile::PerfMap,
      .prefix = "/tmp/perf-",
      .suffix = ".map",
      .creation = FileCreation::Append,
      .marking = PerfMarking::None },
    { .file = ProfilerFile::JitDump,
      .prefix = "jit-",
      .suffix = ".dump",
      .creation = FileCreation::Afresh,
      .marking = PerfMarking::MapsExecutable },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ProfilerFiles)
            if (static_cast<std::size_t>(row.file) != index++)
                return false;
        return index == static_cast<std::size_t>(LastProfilerFile) + 1;
    }(),
    "ProfilerFiles must hold one row per ProfilerFile, at the index of its enumerator");

/// The path of @p file for process @p processId (ProfilerFiles).
[[nodiscard]] std::string pathOf(ProfilerFile file, uint32_t processId);

/// An open profiler file: closed, its mapping released with it, when destroyed.
class IProfilerFileHandle
{
  public:
    virtual ~IProfilerFileHandle() = default;

    /// Writes from the start of @p bytes at the file's end: one write, which may take fewer than all.
    /// @param bytes What to write (not empty).
    /// @return How many it took, at least one; or why none.
    [[nodiscard]] virtual std::expected<std::size_t, FileFailure> write(std::span<std::byte const> bytes) = 0;

    /// Maps the file's first page readable and executable, held until the file is closed: perf's marker.
    /// @return Nothing; or Refused.
    [[nodiscard]] virtual std::expected<void, FileFailure> mapExecutable() = 0;

  protected:
    IProfilerFileHandle() = default;
    IProfilerFileHandle(IProfilerFileHandle const&) = default;
    IProfilerFileHandle(IProfilerFileHandle&&) = default;
    IProfilerFileHandle& operator=(IProfilerFileHandle const&) = default;
    IProfilerFileHandle& operator=(IProfilerFileHandle&&) = default;
};

/// What the host's profiler sink reaches the system through: its files, the process, the thread and the
/// clock. Called from any thread under FileProfilerSink's lock (open) or outside it (the others).
class IProfilerSystem
{
  public:
    virtual ~IProfilerSystem() = default;

    /// The id of the process.
    [[nodiscard]] virtual uint32_t processId() const noexcept = 0;

    /// The id of the calling thread.
    [[nodiscard]] virtual uint32_t threadId() const noexcept = 0;

    /// Now, in nanoseconds of CLOCK_MONOTONIC (IProfilerSink::timestamp()).
    [[nodiscard]] virtual uint64_t timestamp() const noexcept = 0;

    /// Opens @p path to read and write at its end, never following a symbolic link.
    /// @param path The file.
    /// @param creation Whether what it holds is kept.
    /// @return The file; or Refused.
    [[nodiscard]] virtual std::expected<std::unique_ptr<IProfilerFileHandle>, FileFailure> open(
        std::string const& path, FileCreation creation) = 0;

  protected:
    IProfilerSystem() = default;
    IProfilerSystem(IProfilerSystem const&) = default;
    IProfilerSystem(IProfilerSystem&&) = default;
    IProfilerSystem& operator=(IProfilerSystem const&) = default;
    IProfilerSystem& operator=(IProfilerSystem&&) = default;
};

/// The host's system: Linux's files, process and clock (ProfilerSinkLinux.cpp); none elsewhere.
/// @return It; or Unsupported on a host without perf's files.
[[nodiscard]] std::expected<std::unique_ptr<IProfilerSystem>, ProfilerError> hostProfilerSystem();

/// How far a write that failed got.
enum class WriteFailure : uint8_t
{
    Untouched, ///< Refused before any of its bytes reached the file: the file is as it was.
    Torn,      ///< Refused after some of them reached it: the file ends partway through them.
};

/// Writes all of @p bytes to @p file, a write at a time, trying an interrupted one again.
/// @param file The file.
/// @param bytes What to write.
/// @return Nothing; or how far it got, when the system refused a write or took nothing.
[[nodiscard]] std::expected<void, WriteFailure> writeAll(IProfilerFileHandle& file,
                                                         std::span<std::byte const> bytes);

/// Whether a profiler file can still take records.
enum class FileStanding : uint8_t
{
    Sound, ///< Every record appended to it is whole.
    Torn,  ///< A record's write failed partway: perf would misread whatever followed it.
};

/// perf's files of one process, through @p system: each opened at its first append as its ProfilerFiles row
/// says, its header written, a jitdump marked for perf, and kept open; an open that fails anywhere keeps
/// nothing (the file closed and its mapping released), so that the next append tries again. A record whose
/// write fails partway tears its file: the file is closed, and every later append to it is refused unwritten.
/// Safe to call from any thread, as IProfilerSink requires.
class FileProfilerSink final: public IProfilerSink
{
  public:
    /// A sink over @p system (not null).
    explicit FileProfilerSink(std::unique_ptr<IProfilerSystem> system) noexcept;

    [[nodiscard]] uint32_t processId() const noexcept override;
    [[nodiscard]] uint32_t threadId() const noexcept override;
    [[nodiscard]] uint64_t timestamp() const noexcept override;
    [[nodiscard]] uint64_t nextCodeIndex() noexcept override;
    [[nodiscard]] std::expected<void, ProfilerError> append(
        ProfilerFile file,
        std::span<std::byte const> header,
        std::span<std::span<std::byte const> const> pieces) override;

  private:
    /// Opens @p file as its row says and writes @p header; marks it for perf where its row asks.
    /// @return The file; or why it could not be, nothing of it kept.
    [[nodiscard]] std::expected<std::unique_ptr<IProfilerFileHandle>, FileFailure> openFile(
        ProfilerFile file, std::span<std::byte const> header);

    std::unique_ptr<IProfilerSystem> _system;
    std::mutex _mutex;
    /// Per ProfilerFile, the file once opened.
    std::array<std::unique_ptr<IProfilerFileHandle>, ProfilerFiles.size()> _files {};
    /// Per ProfilerFile, whether a record of it tore: such a file is closed and never written again.
    std::array<FileStanding, ProfilerFiles.size()> _standings {};
    std::atomic<uint64_t> _nextCodeIndex { 0 };
};

} // namespace isoline::execution
