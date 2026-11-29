// SPDX-License-Identifier: Apache-2.0
#pragma once

// Profiler output: what the compiled engine tells a sampling profiler of the code it seals, so that `perf`
// attributes samples in generated code to `func[N]` and name-section names instead of to an anonymous
// mapping (docs/inspecting-generated-code.md). Off by default, and asked for per engine
// (api::EngineConfig::profilerOutput):
//
// - PerfMap: perf's `/tmp/perf-<pid>.map`, one `start size name` line per region of the code map
//   (compiler/CodeMap.hpp), which `perf report` reads by itself.
// - JitDump: perf's jitdump (`jit-<pid>.dump`, the format tools/perf/Documentation/jitdump-specification.txt
//   describes), one JIT_CODE_LOAD record per region with its bytes, which `perf inject --jit` turns into
//   symbols `perf report` and `perf annotate` read, the instructions included.
//
// The records are formatted here, from data; they reach the files through an injected sink (IProfilerSink),
// never straight to the filesystem. The host's sink is a FileProfilerSink (ProfilerFiles.hpp) over the host's
// system, a CMake-selected file: Linux's opens perf's files (ProfilerSinkLinux.cpp), every other host's
// refuses (ProfilerSinkPortable.cpp), so that asking for profiler output where perf cannot read it is a clean
// refusal of the load, never a silent no-op.
//
// A jitdump record carries the time of its load, so `perf inject` orders a later load at an address an
// earlier, freed one used after it: a jitdump stays right across unloads. A perf map has no record of an
// unload, and perf reads the whole file as one table, so a module freed and another loaded at its address
// can be attributed to the stale symbol; a long-running embedder that frees and reloads modules profiles
// with the jitdump (docs/inspecting-generated-code.md).

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/compiler/CodeMap.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::execution
{

/// What the compiled engine writes for a profiler of the code it seals.
enum class ProfilerOutput : uint8_t
{
    None,    ///< Nothing: the default.
    PerfMap, ///< perf's /tmp/perf-<pid>.map.
    JitDump, ///< perf's jit-<pid>.dump, for `perf inject --jit`.
};

/// The last ProfilerOutput enumerator.
inline constexpr auto LastProfilerOutput = ProfilerOutput::JitDump;

/// A file profiler output goes to (ProfilerFiles.hpp's rows say where it lies and how it is opened).
enum class ProfilerFile : uint8_t
{
    PerfMap, ///< /tmp/perf-<pid>.map: text lines, appended after any other JIT's of the process.
    JitDump, ///< jit-<pid>.dump in the working directory: a header, then records; mapped executable once, so
             ///< that `perf record` notes it for `perf inject`.
};

/// The last ProfilerFile enumerator.
inline constexpr auto LastProfilerFile = ProfilerFile::JitDump;

/// One row of ProfilerOutputs: an output, how a command line names it, and the file it writes.
struct ProfilerOutputRow
{
    ProfilerOutput output;            ///< The output; equal to the row's index.
    std::string_view name;            ///< Its name (`--profile=<name>`).
    std::optional<ProfilerFile> file; ///< The file it writes; none for None.
};

/// Every ProfilerOutput, in enumerator order.
inline constexpr auto ProfilerOutputs = std::to_array<ProfilerOutputRow>({
    { .output = ProfilerOutput::None, .name = "none", .file = std::nullopt },
    { .output = ProfilerOutput::PerfMap, .name = "perf-map", .file = ProfilerFile::PerfMap },
    { .output = ProfilerOutput::JitDump, .name = "jitdump", .file = ProfilerFile::JitDump },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ProfilerOutputs)
            if (static_cast<std::size_t>(row.output) != index++)
                return false;
        return index == static_cast<std::size_t>(LastProfilerOutput) + 1;
    }(),
    "ProfilerOutputs must hold one row per ProfilerOutput, at the index of its enumerator");

/// The output a command line names @p name; none for a name no row has.
[[nodiscard]] std::optional<ProfilerOutput> profilerOutputNamed(std::string_view name) noexcept;

/// Why profiler output could not be written.
enum class ProfilerError : uint8_t
{
    Unsupported,    ///< This host has no profiler files (perf's are Linux's).
    FileRefused,    ///< The system refused to create, map or write a file.
    NoElfMachine,   ///< The code's architecture has no ELF machine for a jitdump (JitDumpMachines).
    RecordTooLarge, ///< A jitdump record would exceed the 32-bit size its header holds.
};

/// Where profiler output goes, and the facts of the process it records: the DI seam over perf's files, the
/// process and thread ids and the clock. Shared by every load of every engine given it, so it is called from
/// any thread loading on one, and must be safe for that.
class IProfilerSink
{
  public:
    virtual ~IProfilerSink() = default;

    /// The id of the process, which names perf's files and is recorded in a jitdump.
    [[nodiscard]] virtual uint32_t processId() const noexcept = 0;

    /// The id of the calling thread, recorded with each code load.
    [[nodiscard]] virtual uint32_t threadId() const noexcept = 0;

    /// Now, in nanoseconds of the clock `perf record -k mono` samples with (CLOCK_MONOTONIC).
    [[nodiscard]] virtual uint64_t timestamp() const noexcept = 0;

    /// The next code index of the process's jitdump: unique within it, so that `perf inject` names each
    /// load's code apart.
    [[nodiscard]] virtual uint64_t nextCodeIndex() noexcept = 0;

    /// Appends @p pieces to @p file, one after the other, in one piece no other append interleaves with;
    /// when this append is the file's first of the process, the file is opened (ProfilerFiles.hpp) and
    /// @p header goes before them. The pieces are gathered, not joined: a jitdump's code goes from the
    /// sealed code itself, never copied.
    /// @param file The file.
    /// @param header What the file starts with (a jitdump's header; empty for a perf map).
    /// @param pieces What to append.
    /// @return Nothing; or FileRefused.
    [[nodiscard]] virtual std::expected<void, ProfilerError> append(
        ProfilerFile file,
        std::span<std::byte const> header,
        std::span<std::span<std::byte const> const> pieces) = 0;

  protected:
    IProfilerSink() = default;
    IProfilerSink(IProfilerSink const&) = default;
    IProfilerSink(IProfilerSink&&) = default;
    IProfilerSink& operator=(IProfilerSink const&) = default;
    IProfilerSink& operator=(IProfilerSink&&) = default;
};

/// The host's profiler sink: a FileProfilerSink over the host's system (hostProfilerSystem(),
/// ProfilerFiles.hpp), the same one for every caller, as perf's files are the process's (one per process id,
/// opened once); refused elsewhere. The one ambient instance: the logic it runs is FileProfilerSink's, which
/// tests construct over a recording system.
/// @return The sink; or Unsupported on a host without perf's files.
[[nodiscard]] std::expected<std::shared_ptr<IProfilerSink>, ProfilerError> hostProfilerSink();

/// The ELF machine a jitdump's header names for one architecture.
struct JitDumpMachine
{
    compiler::machine::Architecture architecture; ///< The architecture.
    uint32_t elfMachine;                          ///< Its e_machine (EM_X86_64, EM_AARCH64).
};

/// Every architecture's ELF machine.
inline constexpr auto JitDumpMachines = std::to_array<JitDumpMachine>({
    { .architecture = compiler::machine::Architecture::X64, .elfMachine = 62 },
    { .architecture = compiler::machine::Architecture::Arm64, .elfMachine = 183 },
});

/// The perf map lines of @p map's regions sealed at @p address: `start size name`, both numbers in hex
/// without a prefix, for every region but the pad.
/// @param map The code map.
/// @param address Where the code's first byte runs.
/// @return The lines.
[[nodiscard]] std::string perfMapLinesOf(std::span<compiler::CodeRegion const> map, uint64_t address);

/// A jitdump's header: its magic, version 1, its size, the ELF machine, the process and the timestamp.
/// @param architecture The code's architecture.
/// @param processId The process.
/// @param timestamp When the file is made (IProfilerSink::timestamp()).
/// @return The header; or NoElfMachine for an architecture JitDumpMachines has no row for.
[[nodiscard]] std::expected<std::vector<std::byte>, ProfilerError> jitDumpHeaderOf(
    compiler::machine::Architecture architecture, uint32_t processId, uint64_t timestamp);

/// What a JIT_CODE_LOAD record holds beside the code.
struct CodeLoad
{
    uint32_t processId = 0; ///< The process.
    uint32_t threadId = 0;  ///< The thread that sealed the code.
    uint64_t timestamp = 0; ///< When.
    uint64_t address = 0;   ///< Where its first byte runs.
    uint64_t codeIndex = 0; ///< Its index (IProfilerSink::nextCodeIndex()).
};

/// The head of a jitdump's JIT_CODE_LOAD record of @p codeBytes bytes of code named @p name: everything the
/// record holds before its code, which follows it in the file straight from the sealed code.
/// @param load Its process, thread, timestamp, address and index.
/// @param name The symbol (a code region's name).
/// @param codeBytes How many bytes of code follow.
/// @return The head; or RecordTooLarge when the whole record would exceed the 32-bit size its header holds.
[[nodiscard]] std::expected<std::vector<std::byte>, ProfilerError> jitDumpCodeLoadHeadOf(
    CodeLoad const& load, std::string_view name, uint64_t codeBytes);

/// A module's sealed code, as a profiler is told of it.
struct ProfiledCode
{
    std::span<compiler::CodeRegion const> map;    ///< Its code map.
    std::span<std::byte const> sealed;            ///< The sealed bytes, at the address they run at.
    compiler::machine::Architecture architecture; ///< What they run on.
};

/// Writes @p output's records of @p code through @p sink: a perf map's lines, or a jitdump's code loads (one
/// per region but the pad, each with its own code index and the sink's time at this load), in one append.
/// @param output What to write (None writes nothing).
/// @param sink Where it goes.
/// @param code The code.
/// @return Nothing; or the sink's error, NoElfMachine, or RecordTooLarge.
[[nodiscard]] std::expected<void, ProfilerError> recordCode(ProfilerOutput output,
                                                            IProfilerSink& sink,
                                                            ProfiledCode const& code);

} // namespace isoline::execution
