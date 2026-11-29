// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/Profiler.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::execution
{

namespace
{
    /// A jitdump's magic: 'JiTD' as the host's byte order writes it.
    constexpr auto JitDumpMagic = uint32_t { 0x4A69'5444 };
    constexpr auto JitDumpVersion = uint32_t { 1 };
    constexpr auto JitDumpHeaderBytes = uint32_t { 40 };

    /// A record's id: JIT_CODE_LOAD.
    constexpr auto JitCodeLoad = uint32_t { 0 };
    /// A record's header (id, size, timestamp) and a code load's fields after it (pid, tid, vma, code_addr,
    /// code_size, code_index).
    constexpr auto RecordHeaderBytes = std::size_t { 16 };
    constexpr auto CodeLoadFieldBytes = std::size_t { 40 };

    static_assert(std::endian::native == std::endian::little,
                  "a jitdump is written in the host's byte order, which perf's x86-64 and arm64 hosts share");

    /// Appends @p value's @p bytes low bytes, least significant first.
    void appendLittleEndian(std::vector<std::byte>& out, uint64_t value, std::size_t bytes)
    {
        // Grown once and written in place: GCC 14's release build reads a push_back() per byte here as a
        // delete at an offset into the vector (-Wfree-nonheap-object).
        auto const start = out.size();
        out.resize(start + bytes);
        for (auto const index: std::views::iota(std::size_t { 0 }, bytes))
            out[start + index] = static_cast<std::byte>((value >> (8 * index)) & 0xffU);
    }

    [[nodiscard]] bool isProfiled(compiler::CodeRegion const& region) noexcept
    {
        return region.kind != compiler::CodeRegionKind::Pad && region.size > 0;
    }
} // namespace

std::optional<ProfilerOutput> profilerOutputNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(ProfilerOutputs, name, &ProfilerOutputRow::name);
    if (found == ProfilerOutputs.end())
        return std::nullopt;
    return found->output;
}

std::string perfMapLinesOf(std::span<compiler::CodeRegion const> map, uint64_t address)
{
    auto lines = std::string {};
    for (auto const& region: map | std::views::filter(isProfiled))
        std::format_to(
            std::back_inserter(lines), "{:x} {:x} {}\n", address + region.offset, region.size, region.name);
    return lines;
}

std::expected<std::vector<std::byte>, ProfilerError> jitDumpHeaderOf(
    compiler::machine::Architecture architecture, uint32_t processId, uint64_t timestamp)
{
    auto const machine = std::ranges::find(JitDumpMachines, architecture, &JitDumpMachine::architecture);
    if (machine == JitDumpMachines.end())
        return std::unexpected { ProfilerError::NoElfMachine };
    auto header = std::vector<std::byte> {};
    header.reserve(JitDumpHeaderBytes);
    appendLittleEndian(header, JitDumpMagic, 4);
    appendLittleEndian(header, JitDumpVersion, 4);
    appendLittleEndian(header, JitDumpHeaderBytes, 4);
    appendLittleEndian(header, machine->elfMachine, 4);
    appendLittleEndian(header, 0, 4); // pad1
    appendLittleEndian(header, processId, 4);
    appendLittleEndian(header, timestamp, 8);
    appendLittleEndian(header, 0, 8); // flags: timestamps are the clock's, not the architecture's
    return header;
}

std::expected<std::vector<std::byte>, ProfilerError> jitDumpCodeLoadHeadOf(CodeLoad const& load,
                                                                           std::string_view name,
                                                                           uint64_t codeBytes)
{
    auto const headBytes = RecordHeaderBytes + CodeLoadFieldBytes + name.size() + 1;
    constexpr auto Largest = uint64_t { std::numeric_limits<uint32_t>::max() };
    if (codeBytes > Largest || headBytes > Largest - codeBytes)
        return std::unexpected { ProfilerError::RecordTooLarge };
    auto head = std::vector<std::byte> {};
    head.reserve(headBytes);
    appendLittleEndian(head, JitCodeLoad, 4);
    appendLittleEndian(head, headBytes + codeBytes, 4);
    appendLittleEndian(head, load.timestamp, 8);
    appendLittleEndian(head, load.processId, 4);
    appendLittleEndian(head, load.threadId, 4);
    appendLittleEndian(head, load.address, 8); // vma
    appendLittleEndian(head, load.address, 8); // code_addr
    appendLittleEndian(head, codeBytes, 8);
    appendLittleEndian(head, load.codeIndex, 8);
    for (auto const character: name)
        head.push_back(static_cast<std::byte>(character));
    head.push_back(std::byte { 0 });
    return head;
}

namespace
{
    /// The perf map lines of @p code, appended to the process's perf map.
    [[nodiscard]] std::expected<void, ProfilerError> recordPerfMap(IProfilerSink& sink,
                                                                   ProfiledCode const& code,
                                                                   uint64_t address)
    {
        auto const lines = perfMapLinesOf(code.map, address);
        auto const pieces = std::to_array({ std::as_bytes(std::span { lines }) });
        return sink.append(ProfilerFile::PerfMap, {}, pieces);
    }

    /// The jitdump code loads of @p code, appended to the process's jitdump: each region's head, then its
    /// code straight from the sealed bytes, so that the records copy no code.
    [[nodiscard]] std::expected<void, ProfilerError> recordJitDump(IProfilerSink& sink,
                                                                   ProfiledCode const& code,
                                                                   uint64_t address)
    {
        return jitDumpHeaderOf(code.architecture, sink.processId(), sink.timestamp())
            .and_then([&](std::vector<std::byte> const& header) -> std::expected<void, ProfilerError> {
                auto heads = std::vector<std::vector<std::byte>> {};
                auto pieces = std::vector<std::span<std::byte const>> {};
                for (auto const& region: code.map | std::views::filter(isProfiled))
                {
                    auto const load = CodeLoad { .processId = sink.processId(),
                                                 .threadId = sink.threadId(),
                                                 .timestamp = sink.timestamp(),
                                                 .address = address + region.offset,
                                                 .codeIndex = sink.nextCodeIndex() };
                    auto head = jitDumpCodeLoadHeadOf(load, region.name, region.size);
                    if (!head)
                        return std::unexpected { head.error() };
                    heads.push_back(std::move(*head));
                }
                // The spans are taken once every head is in place, so that none moves under them.
                auto next = heads.begin();
                for (auto const& region: code.map | std::views::filter(isProfiled))
                {
                    pieces.emplace_back(*next++);
                    pieces.push_back(code.sealed.subspan(region.offset, region.size));
                }
                return sink.append(ProfilerFile::JitDump, header, pieces);
            });
    }
} // namespace

std::expected<void, ProfilerError> recordCode(ProfilerOutput output,
                                              IProfilerSink& sink,
                                              ProfiledCode const& code)
{
    auto const address = uint64_t { std::bit_cast<uintptr_t>(code.sealed.data()) };
    switch (output)
    {
        case ProfilerOutput::None: return {};
        case ProfilerOutput::PerfMap: return recordPerfMap(sink, code, address);
        case ProfilerOutput::JitDump: return recordJitDump(sink, code, address);
    }
    return {}; // uncovered(output-without-case)
}

} // namespace isoline::execution
