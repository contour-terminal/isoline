// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/compiler/CodeMap.hpp>
#include <isoline/execution/Profiler.hpp>
#include <isoline/execution/ProfilerFiles.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

#ifdef __linux__
    #include <sys/stat.h> // mkfifo: the sink's system is Linux's alone (ProfilerSinkLinux.cpp)
#endif

using isoline::compiler::CodeRegion;
using isoline::compiler::CodeRegionKind;
using isoline::execution::IProfilerSink;
using isoline::execution::ProfilerError;
using isoline::execution::ProfilerFile;
using isoline::execution::ProfilerOutput;

namespace
{

/// Where a RecordingSink's clock starts.
constexpr auto FirstTimestamp = uint64_t { 123'456'789 };

/// A module of named and unnamed functions.
constexpr auto Named = std::string_view { R"((module
  (func $square (export "square") (param i32) (result i32) (i32.mul (local.get 0) (local.get 0)))
  (func (result i32) (i32.const 7)))
)" };

/// Every append a sink was given, and what it answers: safe to call from any thread, as IProfilerSink
/// requires. Its clock advances by one at each reading, so that each load's records carry the time of the
/// load.
class RecordingSink final: public IProfilerSink
{
  public:
    struct Append
    {
        ProfilerFile file;
        std::vector<std::byte> header;
        std::vector<std::byte> record; ///< The pieces, joined.
    };

    /// A sink that takes every record.
    RecordingSink() = default;

    /// A sink that refuses every record with @p refusal.
    explicit RecordingSink(ProfilerError refusal): _answer { std::unexpected { refusal } } {}

    [[nodiscard]] uint32_t processId() const noexcept override { return 4242; }
    [[nodiscard]] uint32_t threadId() const noexcept override { return 7; }
    [[nodiscard]] uint64_t timestamp() const noexcept override { return _clock.fetch_add(1); }
    [[nodiscard]] uint64_t nextCodeIndex() noexcept override { return _nextCodeIndex.fetch_add(1); }

    [[nodiscard]] std::expected<void, ProfilerError> append(
        ProfilerFile file,
        std::span<std::byte const> header,
        std::span<std::span<std::byte const> const> pieces) override
    {
        auto record = std::vector<std::byte> {};
        for (auto const piece: pieces)
            record.insert(record.end(), piece.begin(), piece.end());
        auto const lock = std::scoped_lock { _mutex };
        _appends.push_back(
            Append { .file = file, .header = { header.begin(), header.end() }, .record = std::move(record) });
        return _answer;
    }

    [[nodiscard]] std::vector<Append> appends() const
    {
        auto const lock = std::scoped_lock { _mutex };
        return _appends;
    }

  private:
    std::expected<void, ProfilerError> _answer {};
    mutable std::mutex _mutex;
    std::vector<Append> _appends;
    mutable std::atomic<uint64_t> _clock { FirstTimestamp };
    std::atomic<uint64_t> _nextCodeIndex { 0 };
};

/// @p bytes' value of @p count bytes at @p offset, in the host's byte order (the jitdump's).
[[nodiscard]] uint64_t valueAt(std::span<std::byte const> bytes, std::size_t offset, std::size_t count)
{
    auto value = uint64_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        auto const at = std::endian::native == std::endian::little ? index : count - 1 - index;
        value |= std::to_integer<uint64_t>(bytes[offset + at]) << (8 * index);
    }
    return value;
}

/// One JIT_CODE_LOAD record, read back.
struct ReadLoad
{
    uint64_t timestamp = 0;
    uint64_t address = 0;
    uint64_t codeIndex = 0;
    std::string name;
    std::vector<std::byte> code;
};

/// The JIT_CODE_LOAD records @p records hold, back to back.
[[nodiscard]] std::vector<ReadLoad> loadsOf(std::span<std::byte const> records)
{
    auto loads = std::vector<ReadLoad> {};
    auto offset = std::size_t { 0 };
    while (offset < records.size())
    {
        REQUIRE(valueAt(records, offset, 4) == 0); // JIT_CODE_LOAD
        auto const size = static_cast<std::size_t>(valueAt(records, offset + 4, 4));
        REQUIRE(offset + size <= records.size());
        CHECK(valueAt(records, offset + 16, 4) == 4242);
        CHECK(valueAt(records, offset + 24, 8) == valueAt(records, offset + 32, 8)); // vma == code_addr
        auto load = ReadLoad { .timestamp = valueAt(records, offset + 8, 8),
                               .address = valueAt(records, offset + 32, 8),
                               .codeIndex = valueAt(records, offset + 48, 8),
                               .name = {},
                               .code = {} };
        auto const codeBytes = static_cast<std::size_t>(valueAt(records, offset + 40, 8));
        auto position = offset + 56;
        while (records[position] != std::byte { 0 })
            load.name.push_back(static_cast<char>(records[position++]));
        ++position;
        CHECK(position + codeBytes == offset + size);
        load.code.assign(records.begin() + static_cast<std::ptrdiff_t>(position),
                         records.begin() + static_cast<std::ptrdiff_t>(offset + size));
        loads.push_back(std::move(load));
        offset += size;
    }
    CHECK(offset == records.size());
    return loads;
}

/// A compiled engine telling @p sink of its code as @p output.
[[nodiscard]] isoline::api::Engine engineFor(ProfilerOutput output, std::shared_ptr<IProfilerSink> sink)
{
    return isoline::api::Engine { isoline::api::EngineConfig {
        .features = isoline::api::compiledFeatures(),
        .engine = isoline::api::ExecutionEngine::Compiled,
        .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features(),
        .profilerOutput = output,
        .profilerSink = std::move(sink) } };
}

[[nodiscard]] std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// A map of a pad, two functions, an adapter and an unwind table, as codeMapOf() would make one.
[[nodiscard]] std::vector<CodeRegion> sampleMap()
{
    return {
        CodeRegion {
            .kind = CodeRegionKind::Pad, .functionIndex = {}, .name = "pad", .offset = 0, .size = 16 },
        CodeRegion {
            .kind = CodeRegionKind::Function, .functionIndex = 0, .name = "f", .offset = 16, .size = 32 },
        CodeRegion { .kind = CodeRegionKind::Function,
                     .functionIndex = 1,
                     .name = "func[1]",
                     .offset = 48,
                     .size = 0x1a },
        CodeRegion { .kind = CodeRegionKind::EntryAdapter,
                     .functionIndex = 0,
                     .name = "f (entry adapter)",
                     .offset = 74,
                     .size = 6 },
        CodeRegion { .kind = CodeRegionKind::UnwindTable,
                     .functionIndex = {},
                     .name = "unwind table",
                     .offset = 80,
                     .size = 40 }
    };
}

} // namespace

TEST_CASE("Profiler.outputsAreNamedByTheirRows")
{
    CHECK(isoline::execution::profilerOutputNamed("none") == ProfilerOutput::None);
    CHECK(isoline::execution::profilerOutputNamed("perf-map") == ProfilerOutput::PerfMap);
    CHECK(isoline::execution::profilerOutputNamed("jitdump") == ProfilerOutput::JitDump);
    CHECK(isoline::execution::profilerOutputNamed("vtune") == std::nullopt);
}

TEST_CASE("Profiler.perfMapNamesEveryRegionButThePadAndTheUnwindTable")
{
    CHECK(isoline::execution::perfMapLinesOf(sampleMap(), 0x7f00'0000'1000)
          == "7f0000001010 20 f\n7f0000001030 1a func[1]\n7f000000104a 6 f (entry adapter)\n");
}

TEST_CASE("Profiler.jitDumpHeaderIsPerfs")
{
    auto const header =
        isoline::execution::jitDumpHeaderOf(isoline::compiler::machine::Architecture::X64, 4242, 99);
    REQUIRE(header.has_value());
    REQUIRE(header->size() == 40);
    CHECK(valueAt(*header, 0, 4) == 0x4A695444); // 'JiTD'
    CHECK(valueAt(*header, 4, 4) == 1);          // version
    CHECK(valueAt(*header, 8, 4) == 40);         // total_size
    CHECK(valueAt(*header, 12, 4) == 62);        // EM_X86_64
    CHECK(valueAt(*header, 16, 4) == 0);
    CHECK(valueAt(*header, 20, 4) == 4242);
    CHECK(valueAt(*header, 24, 8) == 99);
    CHECK(valueAt(*header, 32, 8) == 0);
    auto const arm =
        isoline::execution::jitDumpHeaderOf(isoline::compiler::machine::Architecture::Arm64, 1, 1);
    REQUIRE(arm.has_value());
    CHECK(valueAt(*arm, 12, 4) == 183); // EM_AARCH64
    CHECK(isoline::execution::jitDumpHeaderOf(static_cast<isoline::compiler::machine::Architecture>(99), 1, 1)
          == std::unexpected { ProfilerError::NoElfMachine });
}

TEST_CASE("Profiler.recordsEachRegionOnce")
{
    auto code = std::vector<std::byte>(80, std::byte { 0xc3 });
    code[16] = std::byte { 0x90 }; // f's first byte, which its record carries
    auto const map = sampleMap();
    auto sink = RecordingSink {};
    auto const profiled = isoline::execution::ProfiledCode {
        .map = map, .sealed = code, .architecture = isoline::compiler::machine::Architecture::X64
    };
    REQUIRE(isoline::execution::recordCode(ProfilerOutput::None, sink, profiled).has_value());
    CHECK(sink.appends().empty());
    REQUIRE(isoline::execution::recordCode(ProfilerOutput::JitDump, sink, profiled).has_value());
    auto const appends = sink.appends();
    REQUIRE(appends.size() == 1);
    CHECK(appends[0].file == ProfilerFile::JitDump);
    CHECK(appends[0].header.size() == 40);
    auto const loads = loadsOf(appends[0].record);
    REQUIRE(loads.size() == 3);
    auto const base = uint64_t { std::bit_cast<uintptr_t>(code.data()) };
    for (auto const index: std::views::iota(std::size_t { 0 }, loads.size()))
    {
        auto const& region = map[index + 1];
        auto const& load = loads[index];
        CHECK(load.name == region.name);
        CHECK(load.address == base + region.offset);
        CHECK(load.code.size() == region.size);
        CHECK(std::ranges::equal(load.code, std::span { code }.subspan(region.offset, region.size)));
        CHECK(load.codeIndex == index);
    }
    // An architecture without an ELF machine has no jitdump, and nothing is appended.
    auto const unknown = isoline::execution::ProfiledCode {
        .map = map, .sealed = code, .architecture = static_cast<isoline::compiler::machine::Architecture>(99)
    };
    CHECK(isoline::execution::recordCode(ProfilerOutput::JitDump, sink, unknown)
          == std::unexpected { ProfilerError::NoElfMachine });
    CHECK(sink.appends().size() == 1);
    // A refusing sink's refusal is the record's.
    auto refusing = RecordingSink { ProfilerError::FileRefused };
    CHECK(isoline::execution::recordCode(ProfilerOutput::PerfMap, refusing, profiled)
          == std::unexpected { ProfilerError::FileRefused });
}

TEST_CASE("Profiler.aRecordPastItsSizeFieldIsRefused")
{
    // A record's size is a 32-bit field: a region whose record would pass it is refused, never truncated.
    auto const load = isoline::execution::CodeLoad {};
    auto const name = std::string_view { "f" };
    constexpr auto HeadBytes = uint64_t { 16 + 40 + 2 };
    auto const largest = isoline::execution::jitDumpCodeLoadHeadOf(load, name, 0xffff'ffffU - HeadBytes);
    REQUIRE(largest.has_value());
    CHECK(largest->size() == HeadBytes);
    CHECK(valueAt(*largest, 4, 4) == 0xffff'ffffU);
    CHECK(isoline::execution::jitDumpCodeLoadHeadOf(load, name, 0xffff'ffffU - HeadBytes + 1)
          == std::unexpected { ProfilerError::RecordTooLarge });
    CHECK(isoline::execution::jitDumpCodeLoadHeadOf(load, name, uint64_t { 1 } << 40)
          == std::unexpected { ProfilerError::RecordTooLarge });
    // recordCode() refuses a region whose record would pass it before anything is appended, or any of its
    // code is read: the region's size alone decides.
    auto const huge = std::vector { CodeRegion { .kind = CodeRegionKind::Function,
                                                 .functionIndex = 0,
                                                 .name = "f",
                                                 .offset = 0,
                                                 .size = 0xffff'ffffU } };
    auto const code = std::vector<std::byte>(2);
    auto sink = RecordingSink {};
    CHECK(
        isoline::execution::recordCode(
            ProfilerOutput::JitDump,
            sink,
            isoline::execution::ProfiledCode {
                .map = huge, .sealed = code, .architecture = isoline::compiler::machine::Architecture::X64 })
        == std::unexpected { ProfilerError::RecordTooLarge });
    CHECK(sink.appends().empty());
}

TEST_CASE("Profiler.twoLoadsAtOneAddressAreOrderedByTime")
{
    // A module freed and another sealed where it lay: the second load's records carry later times than the
    // first's, each read from the sink's clock at its load, so perf inject attributes each sample to the
    // code loaded at its time.
    auto const code = std::vector<std::byte>(80, std::byte { 0xc3 });
    auto const map = sampleMap();
    auto sink = RecordingSink {};
    auto const profiled = isoline::execution::ProfiledCode {
        .map = map, .sealed = code, .architecture = isoline::compiler::machine::Architecture::X64
    };
    REQUIRE(isoline::execution::recordCode(ProfilerOutput::JitDump, sink, profiled).has_value());
    REQUIRE(isoline::execution::recordCode(ProfilerOutput::JitDump, sink, profiled).has_value());
    auto const appends = sink.appends();
    REQUIRE(appends.size() == 2);
    auto const first = loadsOf(appends[0].record);
    auto const second = loadsOf(appends[1].record);
    REQUIRE(first.size() == 3);
    REQUIRE(second.size() == 3);
    // The header's time is the first reading of each load, the records' the ones after it.
    CHECK(valueAt(appends[0].header, 24, 8) == FirstTimestamp);
    for (auto const index: std::views::iota(std::size_t { 0 }, first.size()))
    {
        CHECK(first[index].address == second[index].address);
        CHECK(first[index].codeIndex != second[index].codeIndex);
        CHECK(first[index].timestamp > valueAt(appends[0].header, 24, 8));
        CHECK(second[index].timestamp > first.back().timestamp);
        if (index > 0)
            CHECK(second[index].timestamp > second[index - 1].timestamp);
    }
}

namespace
{

/// What a RecordingSystem's file and system calls answer, by the call they are.
struct SystemAnswers
{
    std::expected<void, isoline::execution::FileFailure> open = {};
    std::expected<void, isoline::execution::FileFailure> map = {};
    /// The answers of the writes, in order; past them, every write takes all it is given.
    std::vector<std::expected<std::size_t, isoline::execution::FileFailure>> writes {};
};

/// What a RecordingSystem saw of one file it opened.
struct RecordedFile
{
    std::string path;
    isoline::execution::FileCreation creation = isoline::execution::FileCreation::Append;
    std::vector<std::byte> bytes;
    std::size_t mappings = 0;
    bool isOpen = true;
};

/// A system of recorded files instead of the real /tmp and working directory: what was opened, how, what was
/// written to each, how often each was mapped, and whether each is still open.
class RecordingSystem final: public isoline::execution::IProfilerSystem
{
  public:
    /// The files a system records, shared with the test that outlives the sink owning the system.
    struct Record
    {
        std::mutex mutex;
        std::vector<RecordedFile> files;
        SystemAnswers answers;
        std::size_t writes = 0;
    };

    explicit RecordingSystem(std::shared_ptr<Record> record): _record { std::move(record) } {}

    [[nodiscard]] uint32_t processId() const noexcept override { return 4242; }
    [[nodiscard]] uint32_t threadId() const noexcept override { return 7; }
    [[nodiscard]] uint64_t timestamp() const noexcept override { return _clock.fetch_add(1); }

    [[nodiscard]] std::expected<std::unique_ptr<isoline::execution::IProfilerFileHandle>,
                                isoline::execution::FileFailure>
    open(std::string const& path, isoline::execution::FileCreation creation) override
    {
        auto const lock = std::scoped_lock { _record->mutex };
        if (!_record->answers.open)
            return std::unexpected { _record->answers.open.error() };
        _record->files.push_back(RecordedFile { .path = path, .creation = creation, .bytes = {} });
        return std::make_unique<File>(_record, _record->files.size() - 1);
    }

  private:
    /// One opened file, writing to its record.
    class File final: public isoline::execution::IProfilerFileHandle
    {
      public:
        File(std::shared_ptr<Record> record, std::size_t index):
            _record { std::move(record) }, _index { index }
        {
        }
        File(File const&) = delete;
        File(File&&) = delete;
        File& operator=(File const&) = delete;
        File& operator=(File&&) = delete;
        ~File() override
        {
            auto const lock = std::scoped_lock { _record->mutex };
            _record->files[_index].isOpen = false;
        }

        [[nodiscard]] std::expected<std::size_t, isoline::execution::FileFailure> write(
            std::span<std::byte const> bytes) override
        {
            auto const lock = std::scoped_lock { _record->mutex };
            auto taken = std::expected<std::size_t, isoline::execution::FileFailure> { bytes.size() };
            if (_record->writes < _record->answers.writes.size())
                taken = _record->answers.writes[_record->writes];
            ++_record->writes;
            if (taken)
            {
                taken = std::min(*taken, bytes.size());
                auto& file = _record->files[_index].bytes;
                file.insert(file.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(*taken));
            }
            return taken;
        }

        [[nodiscard]] std::expected<void, isoline::execution::FileFailure> mapExecutable() override
        {
            auto const lock = std::scoped_lock { _record->mutex };
            if (!_record->answers.map)
                return _record->answers.map;
            ++_record->files[_index].mappings;
            return {};
        }

      private:
        std::shared_ptr<Record> _record;
        std::size_t _index;
    };

    std::shared_ptr<Record> _record;
    mutable std::atomic<uint64_t> _clock { FirstTimestamp };
};

/// A file sink over a recording system, and its record.
struct RecordedSink
{
    std::shared_ptr<RecordingSystem::Record> record;
    std::shared_ptr<isoline::execution::FileProfilerSink> sink;
};

[[nodiscard]] RecordedSink recordedSink(SystemAnswers answers = {})
{
    auto record = std::make_shared<RecordingSystem::Record>();
    record->answers = std::move(answers);
    return RecordedSink { .record = record,
                          .sink = std::make_shared<isoline::execution::FileProfilerSink>(
                              std::make_unique<RecordingSystem>(record)) };
}

/// @p text as bytes.
[[nodiscard]] std::span<std::byte const> bytesOfText(std::string_view text) noexcept
{
    return std::as_bytes(std::span { text });
}

/// @p bytes as text.
[[nodiscard]] std::string textOf(std::span<std::byte const> bytes)
{
    auto text = std::string {};
    for (auto const byte: bytes)
        text.push_back(static_cast<char>(byte));
    return text;
}

} // namespace

TEST_CASE("Profiler.fileSinkOpensEachFileAsItsRowSays")
{
    using isoline::execution::FileCreation;
    CHECK(isoline::execution::pathOf(ProfilerFile::PerfMap, 4242) == "/tmp/perf-4242.map");
    CHECK(isoline::execution::pathOf(ProfilerFile::JitDump, 4242) == "jit-4242.dump");
    auto const [record, sink] = recordedSink();
    CHECK(sink->processId() == 4242);
    CHECK(sink->threadId() == 7);
    CHECK(sink->timestamp() == FirstTimestamp);
    CHECK(sink->timestamp() == FirstTimestamp + 1);
    CHECK(sink->nextCodeIndex() == 0);
    CHECK(sink->nextCodeIndex() == 1);
    auto const header = bytesOfText("H");
    auto const first = std::to_array({ bytesOfText("a"), bytesOfText("b") });
    auto const second = std::to_array({ bytesOfText("c") });
    // The jitdump: opened afresh and mapped once, its header written once, then appended to.
    REQUIRE(sink->append(ProfilerFile::JitDump, header, first).has_value());
    REQUIRE(sink->append(ProfilerFile::JitDump, header, second).has_value());
    // The perf map: opened to append, after whatever another JIT of the process wrote; never mapped.
    REQUIRE(sink->append(ProfilerFile::PerfMap, {}, second).has_value());
    auto const lock = std::scoped_lock { record->mutex };
    REQUIRE(record->files.size() == 2);
    CHECK(record->files[0].path == "jit-4242.dump");
    CHECK(record->files[0].creation == FileCreation::Afresh);
    CHECK(record->files[0].mappings == 1);
    CHECK(textOf(record->files[0].bytes) == "Habc");
    CHECK(record->files[0].isOpen);
    CHECK(record->files[1].path == "/tmp/perf-4242.map");
    CHECK(record->files[1].creation == FileCreation::Append);
    CHECK(record->files[1].mappings == 0);
    CHECK(textOf(record->files[1].bytes) == "c");
}

TEST_CASE("Profiler.fileSinkWritesAllThroughShortAndInterruptedWrites")
{
    using isoline::execution::FileFailure;
    auto const [record, sink] = recordedSink(SystemAnswers {
        .writes = { std::size_t { 1 }, std::unexpected { FileFailure::Interrupted }, std::size_t { 2 } } });
    auto const pieces = std::to_array({ bytesOfText("abcdef") });
    REQUIRE(sink->append(ProfilerFile::PerfMap, {}, pieces).has_value());
    auto const lock = std::scoped_lock { record->mutex };
    CHECK(textOf(record->files[0].bytes) == "abcdef");
    CHECK(record->writes == 4); // 1, interrupted, 2, then the 3 left
}

TEST_CASE("Profiler.fileSinkKeepsNothingOfAFailedOpen")
{
    using isoline::execution::FileFailure;
    auto const header = bytesOfText("HEAD");
    auto const pieces = std::to_array({ bytesOfText("r") });
    SECTION("the open refused")
    {
        auto const [record, sink] =
            recordedSink(SystemAnswers { .open = std::unexpected { FileFailure::Refused } });
        CHECK(sink->append(ProfilerFile::JitDump, header, pieces)
              == std::unexpected { ProfilerError::FileRefused });
        auto const lock = std::scoped_lock { record->mutex };
        CHECK(record->files.empty());
    }
    SECTION("the mapping refused")
    {
        auto const [record, sink] =
            recordedSink(SystemAnswers { .map = std::unexpected { FileFailure::Refused } });
        CHECK(sink->append(ProfilerFile::JitDump, header, pieces)
              == std::unexpected { ProfilerError::FileRefused });
        auto const lock = std::scoped_lock { record->mutex };
        REQUIRE(record->files.size() == 1);
        CHECK_FALSE(record->files[0].isOpen);
        CHECK(record->files[0].bytes.empty());
    }
    SECTION("the header's write refused, then a retry")
    {
        // The first attempt's file is closed with its mapping; the retry opens, maps and writes afresh.
        auto const [record, sink] = recordedSink(
            SystemAnswers { .writes = { std::size_t { 2 }, std::unexpected { FileFailure::Refused } } });
        CHECK(sink->append(ProfilerFile::JitDump, header, pieces)
              == std::unexpected { ProfilerError::FileRefused });
        REQUIRE(sink->append(ProfilerFile::JitDump, header, pieces).has_value());
        auto const lock = std::scoped_lock { record->mutex };
        REQUIRE(record->files.size() == 2);
        CHECK_FALSE(record->files[0].isOpen);
        CHECK(record->files[0].mappings == 1);
        CHECK(record->files[1].isOpen);
        CHECK(record->files[1].mappings == 1);
        CHECK(textOf(record->files[1].bytes) == "HEADr");
    }
    SECTION("a write that takes nothing")
    {
        auto const [record, sink] = recordedSink(SystemAnswers { .writes = { std::size_t { 0 } } });
        CHECK(sink->append(ProfilerFile::PerfMap, {}, pieces)
              == std::unexpected { ProfilerError::FileRefused });
        // The file stays open: a record's write failing is no failed open.
        REQUIRE(sink->append(ProfilerFile::PerfMap, {}, pieces).has_value());
        auto const lock = std::scoped_lock { record->mutex };
        REQUIRE(record->files.size() == 1);
        CHECK(textOf(record->files[0].bytes) == "r");
    }
}

TEST_CASE("Profiler.fileSinkTornByAPartialRecordTakesNoMore")
{
    // A record that reached the file in part leaves it torn: perf would read whatever followed as part of it.
    // The file is closed, and every later append is refused without a write.
    using isoline::execution::FileFailure;
    auto const header = bytesOfText("H");
    auto const pieces = std::to_array({ bytesOfText("ab"), bytesOfText("cd") });
    auto const tears = [&](SystemAnswers answers, std::string_view kept) {
        auto const [record, sink] = recordedSink(std::move(answers));
        CHECK(sink->append(ProfilerFile::JitDump, header, pieces)
              == std::unexpected { ProfilerError::FileRefused });
        auto const writes = [&] {
            auto const lock = std::scoped_lock { record->mutex };
            return record->writes;
        }();
        CHECK(sink->append(ProfilerFile::JitDump, header, pieces)
              == std::unexpected { ProfilerError::FileRefused });
        // The perf map is a file of its own, still sound.
        REQUIRE(sink->append(ProfilerFile::PerfMap, {}, pieces).has_value());
        auto const lock = std::scoped_lock { record->mutex };
        CHECK(record->writes == writes + 2);
        REQUIRE(record->files.size() == 2);
        CHECK(textOf(record->files[0].bytes) == kept);
        CHECK_FALSE(record->files[0].isOpen);
        CHECK(textOf(record->files[1].bytes) == "abcd");
    };
    SECTION("within a piece")
    {
        tears(SystemAnswers { .writes = { std::size_t { 1 },
                                          std::size_t { 1 },
                                          std::unexpected { FileFailure::Refused } } },
              "Ha");
    }
    SECTION("between pieces")
    {
        tears(SystemAnswers { .writes = { std::size_t { 1 }, std::size_t { 2 }, std::size_t { 0 } } }, "Hab");
    }
}

TEST_CASE("Profiler.anEngineTellsItsSinkOfSealedCode")
{
    if (!isoline::execution::testing::hostRunsCompiledCode())
        return;
    auto const sink = std::make_shared<RecordingSink>();
    auto const engine = engineFor(ProfilerOutput::PerfMap, sink);
    auto const loaded = engine.load(bytesOf(Named));
    REQUIRE(loaded.has_value());
    auto const appends = sink->appends();
    REQUIRE(appends.size() == 1);
    CHECK(appends[0].file == ProfilerFile::PerfMap);
    CHECK(appends[0].header.empty());
    auto const text = textOf(appends[0].record);
    CHECK(text.contains(" square\n"));
    CHECK(text.contains(" func[1]\n"));
    CHECK(text.contains(" trampoline\n"));
    CHECK(text.contains(" trap exit\n"));
    CHECK(text.contains(" square (entry adapter)\n"));
    CHECK(text.contains(" square (typed entry)\n"));
    // Its six regions of code and the typed entries of its two types; no pad.
    CHECK(std::ranges::count(text, '\n') == 8);
    // A jitdump: one code load per region, in a second load's own code indices.
    auto const jitSink = std::make_shared<RecordingSink>();
    REQUIRE(engineFor(ProfilerOutput::JitDump, jitSink).load(bytesOf(Named)).has_value());
    REQUIRE(jitSink->appends().size() == 1);
    CHECK(loadsOf(jitSink->appends()[0].record).size() == 8);
}

TEST_CASE("Profiler.concurrentLoadsShareOneSink", "[threading]")
{
    if (!isoline::execution::testing::hostRunsCompiledCode())
        return;
    // Threads loading on one engine at once, through one sink (and one file sink over a recording system):
    // every code load has an index of its own, and every append arrives whole.
    constexpr auto Threads = std::size_t { 6 };
    constexpr auto LoadsPerThread = std::size_t { 4 };
    constexpr auto RegionsPerLoad = std::size_t { 8 }; // Named's six and its two typed entries
    auto const sink = std::make_shared<RecordingSink>();
    auto const [record, fileSink] = recordedSink();
    auto const engine = engineFor(ProfilerOutput::JitDump, sink);
    auto const fileEngine = engineFor(ProfilerOutput::JitDump, fileSink);
    auto const module = bytesOf(Named);
    auto failures = std::atomic<int> { 0 };
    auto workers = std::vector<std::thread> {};
    for ([[maybe_unused]] auto const thread: std::views::iota(std::size_t { 0 }, Threads))
        workers.emplace_back([&] {
            for ([[maybe_unused]] auto const load: std::views::iota(std::size_t { 0 }, LoadsPerThread))
            {
                if (!engine.load(module).has_value())
                    ++failures;
                if (!fileEngine.load(module).has_value())
                    ++failures;
            }
        });
    for (auto& worker: workers)
        worker.join();
    CHECK(failures == 0);
    auto indices = std::set<uint64_t> {};
    auto loads = std::size_t { 0 };
    for (auto const& append: sink->appends())
        for (auto const& load: loadsOf(append.record))
        {
            indices.insert(load.codeIndex);
            ++loads;
        }
    CHECK(loads == Threads * LoadsPerThread * RegionsPerLoad);
    CHECK(indices.size() == loads);
    // The file: one header, then every load's records whole, their indices unique.
    auto const lock = std::scoped_lock { record->mutex };
    REQUIRE(record->files.size() == 1);
    auto const& bytes = record->files[0].bytes;
    REQUIRE(bytes.size() > 40);
    auto fileIndices = std::set<uint64_t> {};
    auto const fileLoads = loadsOf(std::span { bytes }.subspan(40));
    for (auto const& load: fileLoads)
        fileIndices.insert(load.codeIndex);
    CHECK(fileLoads.size() == Threads * LoadsPerThread * RegionsPerLoad);
    CHECK(fileIndices.size() == fileLoads.size());
}

TEST_CASE("Profiler.offByDefault")
{
    auto const sink = std::make_shared<RecordingSink>();
    auto config = isoline::api::EngineConfig {};
    CHECK(config.profilerOutput == ProfilerOutput::None);
    config = isoline::api::EngineConfig { .features = isoline::api::compiledFeatures(),
                                          .engine = isoline::api::ExecutionEngine::Compiled,
                                          .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features(),
                                          .profilerSink = sink };
    auto const loaded = isoline::api::Engine { config }.load(bytesOf(Named));
    CHECK(loaded.has_value() == isoline::execution::testing::hostRunsCompiledCode());
    CHECK(sink->appends().empty());
}

TEST_CASE("Profiler.anEngineGivenNoSinkTakesTheHosts")
{
    if (!isoline::execution::testing::hostRunsCompiledCode())
        return;
    // Asked for output with no sink, the engine takes the host's before it compiles: on Linux the load goes
    // on to the compile, which a budget of a few bytes refuses, so that nothing reaches perf's real files;
    // elsewhere the host has none, and the load is refused for that.
    auto config = isoline::api::EngineConfig { .features = isoline::api::compiledFeatures(),
                                               .engine = isoline::api::ExecutionEngine::Compiled,
                                               .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features(),
                                               .profilerOutput = ProfilerOutput::PerfMap };
    config.load.maxCompileBytes = 128;
    auto const loaded = isoline::api::Engine { config }.load(bytesOf(Named));
    REQUIRE_FALSE(loaded.has_value());
    if (isoline::execution::hostProfilerSink().has_value())
        CHECK(std::holds_alternative<isoline::api::CompileLimitExceeded>(loaded.error()));
    else
        CHECK(loaded.error()
              == isoline::api::LoadError { isoline::api::EngineUnavailable {
                  isoline::api::EngineUnavailableReason::ProfilerUnavailable } });
}

TEST_CASE("Profiler.aSinkRefusalRefusesTheLoad")
{
    if (!isoline::execution::testing::hostRunsCompiledCode())
        return;
    auto const sink = std::make_shared<RecordingSink>(ProfilerError::FileRefused);
    auto const loaded = engineFor(ProfilerOutput::JitDump, sink).load(bytesOf(Named));
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error()
          == isoline::api::LoadError { isoline::api::EngineUnavailable {
              isoline::api::EngineUnavailableReason::ProfilerUnavailable } });
}

namespace
{

/// A directory of the test's own, removed with its scope.
class ScratchDirectory
{
  public:
    explicit ScratchDirectory(std::filesystem::path path): _path { std::move(path) }
    {
        std::filesystem::remove_all(_path);
        std::filesystem::create_directories(_path);
    }
    ~ScratchDirectory()
    {
        auto ignored = std::error_code {};
        std::filesystem::remove_all(_path, ignored);
    }
    ScratchDirectory(ScratchDirectory const&) = delete;
    ScratchDirectory(ScratchDirectory&&) = delete;
    ScratchDirectory& operator=(ScratchDirectory const&) = delete;
    ScratchDirectory& operator=(ScratchDirectory&&) = delete;

    [[nodiscard]] std::filesystem::path const& path() const noexcept { return _path; }

  private:
    std::filesystem::path _path;
};

/// The bytes of the file at @p path.
[[nodiscard]] std::string contentsOf(std::filesystem::path const& path)
{
    auto contents = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(contents.has_value());
    return std::move(*contents);
}

} // namespace

TEST_CASE("Profiler.hostSystemIsLinuxs")
{
    using isoline::execution::FileCreation;
    using isoline::execution::FileFailure;
    auto system = isoline::execution::hostProfilerSystem();
    auto const host = isoline::execution::hostProfilerSink();
    if (std::string_view { ISOLINE_TEST_SYSTEM_NAME } != "Linux")
    {
        CHECK(system == std::unexpected { ProfilerError::Unsupported });
        CHECK(host == std::unexpected { ProfilerError::Unsupported });
        // Asking for output where there is none refuses the load before it compiles.
        if (isoline::execution::testing::hostRunsCompiledCode())
        {
            auto const loaded = engineFor(ProfilerOutput::PerfMap, nullptr).load(bytesOf(Named));
            REQUIRE_FALSE(loaded.has_value());
            CHECK(loaded.error()
                  == isoline::api::LoadError { isoline::api::EngineUnavailable {
                      isoline::api::EngineUnavailableReason::ProfilerUnavailable } });
        }
        return;
    }
    REQUIRE(host.has_value());
    CHECK(host->get() == isoline::execution::hostProfilerSink()->get()); // one per process
    REQUIRE(system.has_value());
    auto& posix = **system;
    CHECK(posix.processId() > 0);
    CHECK(posix.threadId() > 0);
    auto const before = posix.timestamp();
    CHECK(posix.timestamp() >= before);
    // The system calls, in a directory of the test's own rather than perf's /tmp and working directory.
    auto const scratch = ScratchDirectory { std::filesystem::temp_directory_path()
                                            / std::format("isoline-profiler-test-{}", posix.processId()) };
    auto const path = scratch.path() / "file";
    auto const write = [&](FileCreation creation, std::string_view text) {
        auto opened = posix.open(path.string(), creation);
        REQUIRE(opened.has_value());
        REQUIRE(isoline::execution::writeAll(**opened, bytesOfText(text)).has_value());
        CHECK((*opened)->mapExecutable().has_value());
        CHECK((*opened)->mapExecutable().has_value()); // once: the second keeps the first's mapping
    };
    write(FileCreation::Afresh, "one");
    write(FileCreation::Append, "two");
    CHECK(contentsOf(path) == "onetwo"); // appended, another writer's bytes kept
    write(FileCreation::Afresh, "three");
    CHECK(contentsOf(path) == "three"); // afresh, emptied first
    // A symbolic link at the path is refused, never followed.
    auto const link = scratch.path() / "link";
    std::filesystem::create_symlink(path, link);
    CHECK(posix.open(link.string(), FileCreation::Append) == std::unexpected { FileFailure::Refused });
    CHECK(posix.open((scratch.path() / "missing" / "file").string(), FileCreation::Append)
          == std::unexpected { FileFailure::Refused });
    // A device that refuses writes.
    auto full = posix.open("/dev/full", FileCreation::Append);
    REQUIRE(full.has_value());
    CHECK((*full)->write(bytesOfText("x")) == std::unexpected { FileFailure::Refused });
#ifdef __linux__
    // A file that has no mapping: a FIFO of the test's own (mmap answers ENODEV). Not /dev/full, whose
    // mapping SELinux denies with an audit alert on every run; the FIFO is an ordinary temporary file to it.
    // The sink opens O_RDWR, which on Linux, the one system this sink runs on, opens a FIFO without waiting
    // for a peer.
    auto const fifo = scratch.path() / "fifo";
    REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    auto pipe = posix.open(fifo.string(), FileCreation::Append);
    REQUIRE(pipe.has_value());
    CHECK((*pipe)->mapExecutable() == std::unexpected { FileFailure::Refused });
#endif
}
