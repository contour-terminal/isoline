// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iterator>
#include <limits>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/VectorConstantPool.hpp>
#include <isoline/compiler/testing/GcModule.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/object/RegisterFiles.hpp>
#include <isoline/object/Structure.hpp>
#include <isoline/object/testing/CompiledSamples.hpp>
#include <isoline/runtime/testing/ContextSlotSample.hpp>

using isoline::compiler::CompiledCode;
using isoline::compiler::FrameDescription;
using isoline::compiler::ReturnAddressSigning;
using isoline::compiler::UnwindOperation;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::FaultSiteLocationKind;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::TargetDescription;
using isoline::object::checkStructure;
using isoline::object::PayloadError;
using isoline::object::structureRules;
using isoline::object::testing::compiled;
using isoline::object::testing::configOf;

namespace
{

/// The module every defect is made in: functions, an import, a memory and accesses at dynamic addresses
/// (fault sites in guard-page mode).
constexpr auto DefectModule = std::string_view { R"((module
  (import "host" "f" (func $host (param i32) (result i32)))
  (memory 1)
  (func $load (param i32) (result i32) (i32.load (local.get 0)))
  (func $store (param i32 i32)
    (i32.store (local.get 0) (local.get 1))
    (i64.store offset=8 (local.get 1) (i64.const 1)))
  (func $call (param i32) (result i32) (call $host (call $load (local.get 0))))
))" };

/// The bytes of one x64 RUNTIME_FUNCTION and the offsets of its fields.
constexpr auto X64EntryBytes = uint32_t { 12 };
constexpr auto X64EndAddress = uint32_t { 4 };
constexpr auto X64UnwindData = uint32_t { 8 };
/// The bytes of one arm64 RUNTIME_FUNCTION and the offset of its UnwindData.
constexpr auto Arm64EntryBytes = uint32_t { 8 };
constexpr auto Arm64UnwindData = uint32_t { 4 };

/// The little-endian word at @p offset of @p code's bytes.
[[nodiscard]] uint32_t wordAt(CompiledCode const& code, uint32_t offset)
{
    REQUIRE(uint64_t { offset } + 4 <= code.code.size());
    auto value = uint32_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
        value |= std::to_integer<uint32_t>(code.code[offset + index]) << (8 * index);
    return value;
}

/// Writes @p value, little-endian, at @p offset of @p code's bytes.
void putWordAt(CompiledCode& code, uint32_t offset, uint32_t value)
{
    REQUIRE(uint64_t { offset } + 4 <= code.code.size());
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 4 }))
        code.code[offset + index] = static_cast<std::byte>((value >> (8 * index)) & 0xffU);
}

/// The offset into @p code of its unwind table's entry @p index, of @p entryBytes each.
[[nodiscard]] uint32_t entryOffset(CompiledCode const& code, uint32_t index, uint32_t entryBytes)
{
    REQUIRE(code.unwindTableBytes != 0);
    return code.unwindTableOffset + (index * entryBytes);
}

/// The RVA of the unwind blob of @p code's x64 RUNTIME_FUNCTION @p index.
[[nodiscard]] uint32_t x64BlobOf(CompiledCode const& code, uint32_t index)
{
    return wordAt(code, entryOffset(code, index, X64EntryBytes) + X64UnwindData);
}

/// Inserts an x64 RUNTIME_FUNCTION of [@p begin, @p end) into @p code's unwind table before the entry @p
/// index (at most the entry count: after the last), its unwind data a neighbour's; the blobs move up to make
/// room.
void insertX64Entry(CompiledCode& code, uint32_t index, uint32_t begin, uint32_t end)
{
    auto const count = (x64BlobOf(code, 0) - code.unwindTableOffset) / X64EntryBytes;
    index = std::min(index, count);
    for (auto const position: std::views::iota(uint32_t { 0 }, count))
        putWordAt(code,
                  entryOffset(code, position, X64EntryBytes) + X64UnwindData,
                  x64BlobOf(code, position) + X64EntryBytes);
    auto const at = entryOffset(code, index, X64EntryBytes);
    code.code.insert(code.code.begin() + at, X64EntryBytes, std::byte { 0 });
    code.codeBytes += X64EntryBytes;
    code.unwindTableBytes += X64EntryBytes;
    putWordAt(code, at, begin);
    putWordAt(code, at + X64EndAddress, end);
    putWordAt(code, at + X64UnwindData, x64BlobOf(code, index == 0 ? 1 : 0));
}

/// Removes the last x64 RUNTIME_FUNCTION of @p code's unwind table; the blobs move down to close the gap.
void eraseLastX64Entry(CompiledCode& code)
{
    auto const count = (x64BlobOf(code, 0) - code.unwindTableOffset) / X64EntryBytes;
    for (auto const position: std::views::iota(uint32_t { 0 }, count))
        putWordAt(code,
                  entryOffset(code, position, X64EntryBytes) + X64UnwindData,
                  x64BlobOf(code, position) - X64EntryBytes);
    auto const at = entryOffset(code, count - 1, X64EntryBytes);
    code.code.erase(code.code.begin() + at, code.code.begin() + at + X64EntryBytes);
    code.codeBytes -= X64EntryBytes;
    code.unwindTableBytes -= X64EntryBytes;
}

/// Cuts @p code's unwind table to its first @p bytes, the code's end moving up to it: the table stays the
/// code's last bytes, so that only what the entries say about the cut is under test.
void cutUnwindTableTo(CompiledCode& code, uint32_t bytes)
{
    REQUIRE(bytes < code.unwindTableBytes);
    code.code.resize(code.unwindTableOffset + bytes);
    code.codeBytes = code.unwindTableOffset + bytes;
    code.unwindTableBytes = bytes;
}

/// The index of the frame of @p code that starts at @p offset.
[[nodiscard]] std::size_t frameStartingAt(CompiledCode const& code, uint32_t offset)
{
    auto const found = std::ranges::find(code.frames, offset, &FrameDescription::functionOffset);
    REQUIRE(found != code.frames.end());
    return static_cast<std::size_t>(found - code.frames.begin());
}

/// Splits the frame @p index of @p code after its first @p firstBytes bytes, the second part of signing
/// @p signing, with no prologue and no record: it starts at no entry.
void splitFrameAfter(CompiledCode& code, std::size_t index, uint32_t firstBytes, ReturnAddressSigning signing)
{
    auto const first = code.frames[index];
    REQUIRE(firstBytes >= first.prologueBytes);
    REQUIRE(firstBytes > 0);
    REQUIRE(firstBytes < first.functionBytes);
    code.frames[index].functionBytes = firstBytes;
    code.frames.insert(code.frames.begin() + static_cast<std::ptrdiff_t>(index) + 1,
                       FrameDescription { .functionOffset = first.functionOffset + firstBytes,
                                          .functionBytes = first.functionBytes - firstBytes,
                                          .signing = signing });
}

/// Splits the frame @p index of @p code in two halves (splitFrameAfter()).
void splitFrameAt(CompiledCode& code, std::size_t index, ReturnAddressSigning signing)
{
    splitFrameAfter(code, index, code.frames[index].functionBytes / 2, signing);
}

/// The index of the first frame of @p code that starts no entry: a function's entry-poll frame.
[[nodiscard]] std::size_t pollFrameOf(CompiledCode const& code)
{
    auto const startsEntry = [&](FrameDescription const& frame) {
        return frame.functionOffset == code.trampolineOffset
               || std::ranges::contains(code.functionOffsets, frame.functionOffset)
               || std::ranges::contains(code.adapterOffsets, frame.functionOffset);
    };
    auto const found = std::ranges::find_if_not(code.frames, startsEntry);
    REQUIRE(found != code.frames.end());
    return static_cast<std::size_t>(found - code.frames.begin());
}

/// The index of the first frame of @p code with an unwind record.
[[nodiscard]] std::size_t frameWithRecords(CompiledCode const& code)
{
    auto const found =
        std::ranges::find_if(code.frames, [](auto const& frame) { return frame.recordCount != 0; });
    REQUIRE(found != code.frames.end());
    return static_cast<std::size_t>(found - code.frames.begin());
}

/// The first unwind record of @p code with @p operation.
[[nodiscard]] isoline::compiler::UnwindRecord& recordWith(CompiledCode& code, UnwindOperation operation)
{
    auto const found =
        std::ranges::find(code.unwindRecords, operation, &isoline::compiler::UnwindRecord::operation);
    REQUIRE(found != code.unwindRecords.end());
    return *found;
}

/// The fault sites of @p code, at least one of them.
[[nodiscard]] std::vector<isoline::compiler::FaultSite>& faultSitesOf(CompiledCode& code)
{
    REQUIRE_FALSE(code.faultSites.empty());
    return code.faultSites;
}

/// The code size of @p code, as a 32-bit offset.
[[nodiscard]] uint32_t sizeOf(CompiledCode const& code)
{
    return static_cast<uint32_t>(code.code.size());
}

/// The first exception site of @p code whose handler chain holds two try_tables: a call inside nested ones.
[[nodiscard]] isoline::compiler::ExceptionSite& nestedSiteOf(CompiledCode& code)
{
    auto const found = std::ranges::find_if(code.exceptionSites, [&](auto const& site) {
        return site.innermostHandler != isoline::compiler::NoHandler
               && code.handlers[site.innermostHandler].parent != isoline::compiler::NoHandler;
    });
    REQUIRE(found != code.exceptionSites.end());
    return *found;
}

/// The first handler of @p code with a parent: a try_table inside another.
[[nodiscard]] isoline::compiler::HandlerRecord& nestedHandlerOf(CompiledCode& code)
{
    auto const found = std::ranges::find_if(
        code.handlers, [](auto const& handler) { return handler.parent != isoline::compiler::NoHandler; });
    REQUIRE(found != code.handlers.end());
    return *found;
}

/// The first catch clause of @p code that catches by tag.
[[nodiscard]] isoline::compiler::CatchRecord& taggedClauseOf(CompiledCode& code)
{
    auto const found = std::ranges::find_if(
        code.catches, [](auto const& clause) { return isoline::binary::catchesByTag(clause.kind); });
    REQUIRE(found != code.catches.end());
    return *found;
}

/// The first stack map of @p code with a slot.
[[nodiscard]] isoline::compiler::StackMapEntry& mapWithSlotsOf(CompiledCode& code)
{
    auto const found =
        std::ranges::find_if(code.stackMaps, [](auto const& map) { return map.slotCount != 0; });
    REQUIRE(found != code.stackMaps.end());
    return *found;
}

/// The frame of @p code that holds the safepoint @p offset.
[[nodiscard]] FrameDescription& frameHolding(CompiledCode& code, uint32_t offset)
{
    auto const found = std::ranges::find_if(code.frames, [&](FrameDescription const& frame) {
        return offset > frame.functionOffset && offset < frame.functionOffset + frame.functionBytes;
    });
    REQUIRE(found != code.frames.end());
    return *found;
}

/// The own frame of the function of code index @p codeIndex of @p code.
[[nodiscard]] FrameDescription& frameOfFunction(CompiledCode& code, uint32_t codeIndex)
{
    REQUIRE(codeIndex < code.functionOffsets.size());
    return code.frames[frameStartingAt(code, code.functionOffsets[codeIndex])];
}

/// The first prologue record with @p operation of the own frame of @p code's function of code index
/// @p codeIndex.
[[nodiscard]] isoline::compiler::UnwindRecord& recordOfFunction(CompiledCode& code,
                                                                uint32_t codeIndex,
                                                                UnwindOperation operation)
{
    auto const& frame = frameOfFunction(code, codeIndex);
    auto records = std::span { code.unwindRecords }.subspan(frame.firstRecord, frame.recordCount);
    auto const found = std::ranges::find(records, operation, &isoline::compiler::UnwindRecord::operation);
    REQUIRE(found != records.end());
    return *found;
}

/// The first exception site of @p code without a handler.
[[nodiscard]] isoline::compiler::ExceptionSite& siteWithoutHandlerOf(CompiledCode& code)
{
    auto const found = std::ranges::find(code.exceptionSites,
                                         isoline::compiler::NoHandler,
                                         &isoline::compiler::ExceptionSite::innermostHandler);
    REQUIRE(found != code.exceptionSites.end());
    return *found;
}

/// Which module a defect is made in.
enum class DefectSample : uint8_t
{
    Plain,      ///< DefectModule, compiled without exception handling: no exception record.
    Exceptions, ///< ExceptionModule, compiled with it: sites, handlers, clauses, pads, maps and slots.
    Simd,       ///< SimdModule: a pool of vector constants (P5b D11).
    /// ContextSlotModule, compiled for ContextSlotModuleList: its functions 0 and 1 a get and a set,
    /// imported, function 2 a `() -> i32` of its own.
    ContextSlots,
};

/// One defect: the target its code is compiled for, what is broken in it (or in the target it is loaded for),
/// and the rule that refuses it, with its error.
struct DefectRow
{
    std::string_view defect;   ///< What is broken.
    Architecture architecture; ///< The code's architecture.
    OperatingSystemAbi abi;    ///< The code's operating system row.
    void (*apply)(CompiledCode& code, TargetDescription& target) = nullptr; ///< Breaks it.
    std::string_view rule;                                                  ///< The rule that refuses it.
    PayloadError error;                                                     ///< With this error.
    DefectSample sample = DefectSample::Plain;                              ///< The module it is made in.
};

constexpr auto X64 = Architecture::X64;
constexpr auto Arm64 = Architecture::Arm64;
constexpr auto SystemV = OperatingSystemAbi::SystemV;
constexpr auto Windows = OperatingSystemAbi::Windows;
constexpr auto Apple = OperatingSystemAbi::Apple;

/// Every defect, one per check of every rule.
constexpr auto Defects = std::to_array<DefectRow>({
    // function-offsets
    { "function offset == code.size()",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.functionOffsets.back() = sizeOf(code); },
      "function-offsets",
      PayloadError::OffsetOutOfCode },
    { "descending function offsets",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          std::swap(code.functionOffsets[0], code.functionOffsets[1]);
      },
      "function-offsets",
      PayloadError::NotAscending },
    { "function-count mismatch",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.functionOffsets.push_back(sizeOf(code) - 1); },
      "function-offsets",
      PayloadError::CountMismatch },
    { "function offset inside the leading pad",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.functionOffsets[0] = 15; },
      "function-offsets",
      PayloadError::OffsetOutOfCode },
    // per-function-rows
    { "frame costs one short",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frameCosts.pop_back(); },
      "per-function-rows",
      PayloadError::CountMismatch },
    { "adapter offsets one short",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.adapterOffsets.pop_back(); },
      "per-function-rows",
      PayloadError::CountMismatch },
    { "adapter areas one short",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.adapterAreaBytes.pop_back(); },
      "per-function-rows",
      PayloadError::CountMismatch },
    { "host scratch for an import too many",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.hostScratchValues.push_back(1); },
      "per-function-rows",
      PayloadError::CountMismatch },
    // module-values
    { "a frame cost the module does not derive, huge",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frameCosts[0] = uint64_t { 1 } << 40; },
      "module-values",
      PayloadError::ValueMismatch },
    { "host scratch the module does not derive",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.hostScratchValues[0] += 1; },
      "module-values",
      PayloadError::ValueMismatch },
    // The frame rule's rate follows from it: a grant checked at the narrow rate for a wide module, or the
    // wide one for a narrow module, is not the compile's. (No wide module compiles yet, v128 being deferred.)
    { "wide values the module does not involve",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.wideValues = isoline::compiler::machine::WideValues::Yes;
      },
      "module-values",
      PayloadError::ValueMismatch },
    // Its frames' context slot and its internal convention follow from it (P5b Decision D7): a module without
    // a cross-instance tail call never reloads its context.
    { "a context reload the module has no cross-instance tail call for",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.contextReload = isoline::compiler::machine::ContextReload::AfterEveryCall;
      },
      "module-values",
      PayloadError::ValueMismatch },
    // entry-offsets
    { "adapter offset == code.size()",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.adapterOffsets.back() = sizeOf(code); },
      "entry-offsets",
      PayloadError::OffsetOutOfCode },
    { "descending adapter offsets",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          std::swap(code.adapterOffsets[0], code.adapterOffsets[1]);
      },
      "entry-offsets",
      PayloadError::NotAscending },
    { "trampoline offset == code.size()",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.trampolineOffset = sizeOf(code); },
      "entry-offsets",
      PayloadError::OffsetOutOfCode },
    { "trap exit offset == code.size()",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.trapExitOffset = sizeOf(code); },
      "entry-offsets",
      PayloadError::OffsetOutOfCode },
    { "adapter offset inside the leading pad",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.adapterOffsets[0] = 15; },
      "entry-offsets",
      PayloadError::OffsetOutOfCode },
    { "trampoline offset inside the leading pad",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.trampolineOffset = 15; },
      "entry-offsets",
      PayloadError::OffsetOutOfCode },
    { "trampoline at the last function",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.trampolineOffset = code.functionOffsets.back(); },
      "entry-offsets",
      PayloadError::NotAscending },
    { "first adapter at the trampoline",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.adapterOffsets[0] = code.trampolineOffset; },
      "entry-offsets",
      PayloadError::NotAscending },
    // fault-sites
    { "fault site offset == code.size()",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { faultSitesOf(code).back().codeOffset = sizeOf(code); },
      "fault-sites",
      PayloadError::OffsetOutOfCode },
    { "fault sites not strictly ascending",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& sites = faultSitesOf(code);
          REQUIRE(sites.size() >= 2);
          sites[1].codeOffset = sites[0].codeOffset;
      },
      "fault-sites",
      PayloadError::NotAscending },
    { "fault-site memory == memory count",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { faultSitesOf(code)[0].memory = 1; },
      "fault-sites",
      PayloadError::MemoryOutOfRange },
    { "fault-site register 31 on x86-64",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          faultSitesOf(code)[0].stepCountdown = { .kind = FaultSiteLocationKind::Register,
                                                  .registerNumber = 31 };
      },
      "fault-sites",
      PayloadError::RegisterOutOfRange },
    { "fault-site register 32 on arm64",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) {
          faultSitesOf(code)[0].stepCountdown = { .kind = FaultSiteLocationKind::Register,
                                                  .registerNumber = 32 };
      },
      "fault-sites",
      PayloadError::RegisterOutOfRange },
    { "fault-site frame slot below its frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          faultSitesOf(code)[0].stepCountdown = { .kind = FaultSiteLocationKind::FrameSlot,
                                                  .frameDisplacement = std::numeric_limits<int32_t>::min() };
      },
      "fault-sites",
      PayloadError::SlotOutOfFrame },
    { "fault-site frame slot above its frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          faultSitesOf(code)[0].stepCountdown = { .kind = FaultSiteLocationKind::FrameSlot,
                                                  .frameDisplacement = std::numeric_limits<int32_t>::max() };
      },
      "fault-sites",
      PayloadError::SlotOutOfFrame },
    { "fault-site frame slot in no function",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& site = faultSitesOf(code).back();
          site.codeOffset = code.trampolineOffset;
          site.stepCountdown = { .kind = FaultSiteLocationKind::FrameSlot, .frameDisplacement = -8 };
      },
      "fault-sites",
      PayloadError::SlotOutOfFrame },
    { "fault site in the leading pad",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { faultSitesOf(code).front().codeOffset = 0; },
      "fault-sites",
      PayloadError::OffsetOutOfCode },
    { "fault site past the frames",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          faultSitesOf(code).back().codeOffset = code.unwindTableOffset;
      },
      "fault-sites",
      PayloadError::OffsetOutOfCode },
    // frames
    { "frame count off by one",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frames.pop_back(); },
      "frames",
      PayloadError::FrameMismatch },
    { "frame offset not a function's",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const index = frameStartingAt(code, code.functionOffsets[1]);
          code.frames[index].functionOffset += 1;
          code.frames[index].functionBytes -= 1;
          code.frames[index - 1].functionBytes += 1;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "trampoline starts no frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const index = frameStartingAt(code, code.trampolineOffset);
          code.frames[index].functionOffset += 1;
          code.frames[index].functionBytes -= 1;
          code.frames[index - 1].functionBytes += 1;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "adapter starts no frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const index = frameStartingAt(code, code.adapterOffsets.back());
          code.frames[index].functionOffset += 1;
          code.frames[index].functionBytes -= 1;
          code.frames[index - 1].functionBytes += 1;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "a frame after the trampoline's that starts no entry",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          // After the trap exit, which stays within the trampoline's own frame.
          auto const index = frameStartingAt(code, code.trampolineOffset);
          REQUIRE(code.trapExitOffset + 1
                  < code.frames[index].functionOffset + code.frames[index].functionBytes);
          splitFrameAfter(
              code, index, code.trapExitOffset + 1 - code.trampolineOffset, ReturnAddressSigning::None);
      },
      "frames",
      PayloadError::FrameMismatch },
    { "a frame after an adapter's that starts no entry",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          splitFrameAt(code, frameStartingAt(code, code.adapterOffsets.back()), ReturnAddressSigning::None);
      },
      "frames",
      PayloadError::FrameMismatch },
    { "two frames after a function's that start no entry",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const index = pollFrameOf(code);
          splitFrameAt(code, index, ReturnAddressSigning::None);
      },
      "frames",
      PayloadError::FrameMismatch },
    { "a frame before the first entry that starts no entry",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          // The first entry moves up a byte and frame 0 splits there: its first byte is a frame of no entry.
          auto const first = code.frames[0];
          REQUIRE(first.functionBytes > first.prologueBytes + 1);
          auto const entry = std::ranges::find(code.functionOffsets, first.functionOffset);
          REQUIRE(entry != code.functionOffsets.end());
          *entry += 1;
          code.frames[0].functionOffset += 1;
          code.frames[0].functionBytes -= 1;
          code.frames.insert(code.frames.begin(),
                             FrameDescription { .functionOffset = first.functionOffset, .functionBytes = 1 });
      },
      "frames",
      PayloadError::FrameMismatch },
    { "a signing frame after a function's that starts no entry",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames[pollFrameOf(code)].signing = ReturnAddressSigning::KeyASpModifier;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "a pad before a typed entry that is no pad",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          // Its first byte, before the zeros an entry's prefix is (call-targets): code no entry leads to.
          auto const pad = std::ranges::find_if(code.frames, [&](FrameDescription const& frame) {
              return frame.functionOffset + frame.functionBytes == code.callTargets.back();
          });
          REQUIRE(pad != code.frames.end());
          REQUIRE(pad->functionBytes > isoline::compiler::EntryPrefixBytes);
          code.code[pad->functionOffset] = std::byte { 0xcc };
      },
      "frames",
      PayloadError::FrameMismatch },
    // typed-entry-offsets
    { "a typed entry offset short",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.typedEntryOffsets.pop_back(); },
      "typed-entry-offsets",
      PayloadError::CountMismatch },
    { "a typed entry of another type",
      X64,
      SystemV,
      // $call's type is $load's: its arguments would be placed as $store's.
      [](CompiledCode& code, TargetDescription&) { code.typedEntryOffsets[2] = code.typedEntryOffsets[1]; },
      "typed-entry-offsets",
      PayloadError::ValueMismatch },
    { "a typed entry missing for a type that has one",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.typedEntryOffsets[1] = 0; },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    { "a typed entry offset at an adapter",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.typedEntryOffsets[0] = code.adapterOffsets[0];
          code.callTargets =
              isoline::compiler::hostCallTargetsOf(code.trampolineOffset, code.typedEntryOffsets);
      },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    { "no typed entries named where the code has them",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          std::ranges::fill(code.typedEntryOffsets, 0);
          code.callTargets = { code.trampolineOffset };
      },
      "frames",
      PayloadError::FrameMismatch },
    // frames: the typed leaf host adapters past the trampoline, ascending
    { "a host adapter offset at the trampoline",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          REQUIRE(code.hostAdapterOffsets.size() == 1);
          code.hostAdapterOffsets[0] = code.trampolineOffset;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "a host adapter offset twice",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          REQUIRE(code.hostAdapterOffsets.size() == 1);
          code.hostAdapterOffsets.push_back(code.hostAdapterOffsets[0]);
      },
      "frames",
      PayloadError::NotAscending },
    // tail-code-offsets
    { "a tail code offset short",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.tailCodeOffsets.pop_back(); },
      "tail-code-offsets",
      PayloadError::CountMismatch },
    { "a tail code offset at the next function's entry",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.tailCodeOffsets[0] = code.functionOffsets[1]; },
      "tail-code-offsets",
      PayloadError::OffsetOutOfCode },
    { "a tail code offset at its own function's entry",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.tailCodeOffsets[0] = code.functionOffsets[0]; },
      "tail-code-offsets",
      PayloadError::OffsetOutOfCode },
    { "a tail code offset inside a frame",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.tailCodeOffsets[0] += 4; },
      "tail-code-offsets",
      PayloadError::FrameMismatch },
    { "a tail code offset where the backend has no tail entries",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.tailCodeOffsets = { code.functionOffsets[0] + 4 }; },
      "tail-code-offsets",
      PayloadError::CountMismatch },
    { "frames overlap",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frames[0].functionBytes += 1; },
      "frames",
      PayloadError::FrameMismatch },
    { "an empty frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames.insert(code.frames.begin() + 1,
                             FrameDescription { .functionOffset = code.frames[1].functionOffset });
      },
      "frames",
      PayloadError::FrameMismatch },
    { "last frame past the code, its end overflowing uint32",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames.back().functionBytes = std::numeric_limits<uint32_t>::max();
      },
      "frames",
      PayloadError::FrameMismatch },
    { "frames stop short of the code's end",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frames.back().functionBytes -= 1; },
      "frames",
      PayloadError::FrameMismatch },
    { "frames stop short of the unwind table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.frames.back().functionBytes -= 4; },
      "frames",
      PayloadError::FrameMismatch },
    { "frames run into the unwind table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.frames.back().functionBytes += 4; },
      "frames",
      PayloadError::FrameMismatch },
    { "prologue longer than function",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames[0].prologueBytes = code.frames[0].functionBytes + 1;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "record range past the end",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames[0].recordCount = static_cast<uint32_t>(code.unwindRecords.size()) + 1;
      },
      "frames",
      PayloadError::RecordOutOfRange },
    { "record range overflowing uint32",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames[0].firstRecord = std::numeric_limits<uint32_t>::max();
          code.frames[0].recordCount = 2;
      },
      "frames",
      PayloadError::RecordOutOfRange },
    { "signing on x86-64",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames[0].signing = ReturnAddressSigning::KeyASpModifier;
      },
      "frames",
      PayloadError::SigningNotAllowed },
    { "key-B signing where the ABI signs with key A",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const found = std::ranges::find(
              code.frames, ReturnAddressSigning::KeyASpModifier, &FrameDescription::signing);
          REQUIRE(found != code.frames.end());
          found->signing = ReturnAddressSigning::KeyBSpModifier;
      },
      "frames",
      PayloadError::SigningNotAllowed },
    { "a gap between frames",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frames[0].functionBytes -= 1; },
      "frames",
      PayloadError::FrameMismatch },
    { "last frame past the code, the unwind table beyond it",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto& last = code.frames.back();
          code.unwindTableOffset = sizeOf(code) + 2;
          last.functionBytes = sizeOf(code) + 1 - last.functionOffset;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "no frames",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frames.clear(); },
      "frames",
      PayloadError::FrameMismatch },
    { "a frame inside the leading pad",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames.insert(code.frames.begin(),
                             FrameDescription { .functionOffset = 8, .functionBytes = 8 });
      },
      "frames",
      PayloadError::FrameMismatch },
    { "an entry past every frame's start",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.adapterOffsets.back() = code.frames.back().functionOffset + 1;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "trap exit past the trampoline's frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.trapExitOffset = code.adapterOffsets[0]; },
      "frames",
      PayloadError::FrameMismatch },
    { "trap exit before the trampoline's frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.trapExitOffset = code.functionOffsets[0]; },
      "frames",
      PayloadError::FrameMismatch },
    // unwind-records
    { "record register out of range",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          recordWith(code, UnwindOperation::PushNonvolatile).registerNumber = 16;
      },
      "unwind-records",
      PayloadError::RegisterOutOfRange },
    { "record register pair past the file",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) {
          auto& record = recordWith(code, UnwindOperation::SetFramePointer);
          record.operation = UnwindOperation::SaveRegisterPair;
          record.registerNumber = 31;
      },
      "unwind-records",
      PayloadError::RegisterOutOfRange },
    { "record of another frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const index = frameWithRecords(code);
          code.unwindRecords[code.frames[index].firstRecord].function = static_cast<uint32_t>(index + 1);
      },
      "unwind-records",
      PayloadError::RecordOutOfRange },
    { "record past its prologue",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const& frame = code.frames[frameWithRecords(code)];
          code.unwindRecords[frame.firstRecord].prologueOffset =
              static_cast<uint8_t>(frame.prologueBytes + 1);
      },
      "unwind-records",
      PayloadError::RecordOutOfRange },
    // unwind-table
    { "Windows table on SystemV",
      X64,
      Windows,
      [](CompiledCode&, TargetDescription& target) { target.abi = OperatingSystemAbi::SystemV; },
      "unwind-table",
      PayloadError::UnwindTableUnexpected },
    { "no table on Windows",
      X64,
      SystemV,
      [](CompiledCode&, TargetDescription& target) { target.abi = OperatingSystemAbi::Windows; },
      "unwind-table",
      PayloadError::UnwindTableUnexpected },
    { "unwind table offset without a table",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.unwindTableOffset = std::numeric_limits<uint32_t>::max();
      },
      "unwind-table",
      PayloadError::TableOutsideCode },
    { "unwind table one past the end",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.unwindTableBytes += 1; },
      "unwind-table",
      PayloadError::TableOutsideCode },
    { "unwind table far past the frames' end",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          code.unwindTableOffset = std::numeric_limits<uint32_t>::max() - 3;
      },
      "frames",
      PayloadError::FrameMismatch },
    { "unwind table bytes overflowing uint32",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          code.unwindTableBytes = std::numeric_limits<uint32_t>::max() - code.unwindTableOffset + 1;
      },
      "unwind-table",
      PayloadError::TableOutsideCode },
    { "bytes after the unwind table, inside the code",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          code.code.insert(code.code.end(), 8, std::byte { 0 });
          code.codeBytes += 8;
          code.dataRanges.back().size += 8;
      },
      "unwind-table",
      PayloadError::TableOutsideCode },
    { "bytes after the unwind table, the table's size short of them",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.unwindTableBytes -= 4; },
      "unwind-table",
      PayloadError::TableOutsideCode },
    { "unwind table misaligned",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          code.frames.back().functionBytes += 1;
          code.unwindTableOffset += 1;
          code.unwindTableBytes -= 1;
      },
      "unwind-table",
      PayloadError::TableOutsideCode },
    { "RUNTIME_FUNCTION entries unsorted",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const first = entryOffset(code, 0, X64EntryBytes);
          auto const second = entryOffset(code, 1, X64EntryBytes);
          for (auto const field: { uint32_t { 0 }, X64EndAddress })
          {
              auto const word = wordAt(code, first + field);
              putWordAt(code, first + field, wordAt(code, second + field));
              putWordAt(code, second + field, word);
          }
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "entry range outside the code",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = entryOffset(code, static_cast<uint32_t>(code.frames.size()) - 1, X64EntryBytes);
          putWordAt(code, last + X64EndAddress, sizeOf(code) + 1);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "entry range short of its frame",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const first = entryOffset(code, 0, X64EntryBytes);
          putWordAt(code, first + X64EndAddress, wordAt(code, first + X64EndAddress) - 1);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "an entry fewer than frames",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { eraseLastX64Entry(code); },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "first unwind-data RVA past the table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          putWordAt(code,
                    entryOffset(code, 0, X64EntryBytes) + X64UnwindData,
                    code.unwindTableOffset + code.unwindTableBytes);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "first unwind-data RVA before the table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          // 16 before it: the entries' bytes, the RVA less the table's offset, wrap to 2^64 − 16, a whole
          // number of 12-byte entries, so only the "before the table" clause refuses it.
          putWordAt(code, entryOffset(code, 0, X64EntryBytes) + X64UnwindData, code.unwindTableOffset - 16);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "a table shorter than one entry",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { cutUnwindTableTo(code, 4); },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "UNWIND_INFO padding cut by the table's end",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          // The trampoline's blob, which has codes: the last frame's may be a host adapter's, of none.
          auto const blob =
              x64BlobOf(code, static_cast<uint32_t>(frameStartingAt(code, code.trampolineOffset)));
          code.code[blob + 2] = std::byte { 1 };
          cutUnwindTableTo(code, blob - code.unwindTableOffset + 6);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "arm64 .xdata version 1",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const blob = wordAt(code, entryOffset(code, 0, Arm64EntryBytes) + Arm64UnwindData);
          putWordAt(code, blob, wordAt(code, blob) | (1U << 18));
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "first unwind-data RVA inside the first entry",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          putWordAt(code, entryOffset(code, 0, X64EntryBytes) + X64UnwindData, code.unwindTableOffset);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "first unwind-data RVA off an entry boundary",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const first = entryOffset(code, 0, X64EntryBytes);
          putWordAt(code, first + X64UnwindData, wordAt(code, first + X64UnwindData) - 4);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "unwind-data RVA outside the table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          putWordAt(code,
                    entryOffset(code, 1, X64EntryBytes) + X64UnwindData,
                    code.unwindTableOffset + code.unwindTableBytes);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "unwind-data RVA among the entries",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          putWordAt(code, entryOffset(code, 1, X64EntryBytes) + X64UnwindData, code.unwindTableOffset);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "UNWIND_INFO of another version",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const blob = wordAt(code, entryOffset(code, 0, X64EntryBytes) + X64UnwindData);
          code.code[blob] = std::byte { 2 };
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "UNWIND_INFO codes past the table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = entryOffset(code, static_cast<uint32_t>(code.frames.size()) - 1, X64EntryBytes);
          code.code[wordAt(code, last + X64UnwindData) + 2] = std::byte { 0xff };
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "packed arm64 entry",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const second = entryOffset(code, 1, Arm64EntryBytes) + Arm64UnwindData;
          putWordAt(code, second, wordAt(code, second) | 1U);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "arm64 function length off its frame",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const blob = wordAt(code, entryOffset(code, 0, Arm64EntryBytes) + Arm64UnwindData);
          putWordAt(code, blob, wordAt(code, blob) + 1);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "arm64 .xdata with exception data",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const blob = wordAt(code, entryOffset(code, 0, Arm64EntryBytes) + Arm64UnwindData);
          putWordAt(code, blob, wordAt(code, blob) | (1U << 20));
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "arm64 .xdata codes past the table",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = entryOffset(code, static_cast<uint32_t>(code.frames.size()) - 1, Arm64EntryBytes);
          auto const blob = wordAt(code, last + Arm64UnwindData);
          putWordAt(code, blob, wordAt(code, blob) | (31U << 27));
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "arm64 .xdata extended header past the table",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = entryOffset(code, static_cast<uint32_t>(code.frames.size()) - 1, Arm64EntryBytes);
          auto const blob = wordAt(code, last + Arm64UnwindData);
          putWordAt(code, blob, wordAt(code, blob) & 0x0003'ffffU);
          putWordAt(code, blob + 4, 0xffU << 16);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "unwind-data RVA off a DWORD boundary",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = entryOffset(code, static_cast<uint32_t>(code.frames.size()) - 1, X64EntryBytes);
          auto const tableEnd = code.unwindTableOffset + code.unwindTableBytes;
          auto const misaligned = ((tableEnd - 4) & ~uint32_t { 3 }) - 1; // a well-formed bare UNWIND_INFO
          putWordAt(code, misaligned, 1U);                                // version 1, nothing else
          putWordAt(code, last + X64UnwindData, misaligned);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "entry begins before its frame",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const first = entryOffset(code, 0, X64EntryBytes);
          putWordAt(code, first, wordAt(code, first) - 16);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "arm64 .xdata epilogue scopes past the table",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = entryOffset(code, static_cast<uint32_t>(code.frames.size()) - 1, Arm64EntryBytes);
          auto const blob = wordAt(code, last + Arm64UnwindData);
          putWordAt(code, blob, wordAt(code, blob) | (31U << 22));
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "an empty RUNTIME_FUNCTION entry",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          insertX64Entry(code, 0, code.frames[0].functionOffset, code.frames[0].functionOffset);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "a RUNTIME_FUNCTION entry past the last frame",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const end = code.frames.back().functionOffset + code.frames.back().functionBytes;
          insertX64Entry(code, std::numeric_limits<uint32_t>::max(), end, end + 1);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "UNWIND_INFO cut by the table's end",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = static_cast<uint32_t>(code.frames.size()) - 1;
          cutUnwindTableTo(code, x64BlobOf(code, last) - code.unwindTableOffset + 2);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    { "arm64 .xdata extension cut by the table's end",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          auto const last = entryOffset(code, static_cast<uint32_t>(code.frames.size()) - 1, Arm64EntryBytes);
          auto const blob = wordAt(code, last + Arm64UnwindData);
          putWordAt(code, blob, wordAt(code, blob) & 0x0003'ffffU);
          cutUnwindTableTo(code, blob - code.unwindTableOffset + 4);
      },
      "unwind-table",
      PayloadError::UnwindEntryInvalid },
    // constant-pool (P5b D11, D19)
    { "pool moved past its data range, into the trampoline",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.constantPoolOffset = code.trampolineOffset; },
      "constant-pool",
      PayloadError::PoolOutsideDataRange,
      DefectSample::Simd },
    { "pool off its 16-byte alignment",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) { code.constantPoolOffset += 4; },
      "constant-pool",
      PayloadError::PoolOutsideDataRange,
      DefectSample::Simd },
    { "pool not a whole number of constants",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.constantPoolBytes -= 8; },
      "constant-pool",
      PayloadError::PoolOutsideDataRange,
      DefectSample::Simd },
    { "an empty pool with an offset",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.constantPoolOffset = 16; },
      "constant-pool",
      PayloadError::PoolOutsideDataRange },
    // data-ranges
    { "data range past the code",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.dataRanges.back().size += 1; },
      "data-ranges",
      PayloadError::OffsetOutOfCode },
    { "data ranges overlapping",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.dataRanges.push_back(code.dataRanges.back()); },
      "data-ranges",
      PayloadError::NotAscending },
    { "no data range holds the unwind table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.dataRanges.clear(); },
      "data-ranges",
      PayloadError::TableOutsideCode },
    { "last data range short of the code's end",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { code.dataRanges.back().size -= 1; },
      "data-ranges",
      PayloadError::TableOutsideCode },
    { "last data range starting inside the last adapter",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          code.dataRanges.back().offset -= 1;
          code.dataRanges.back().size += 1;
      },
      "data-ranges",
      PayloadError::TableOutsideCode },
    { "last data range starting past the table's start",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          code.dataRanges.back() = { .offset = code.unwindTableOffset + 4,
                                     .size = sizeOf(code) - code.unwindTableOffset - 4 };
      },
      "data-ranges",
      PayloadError::TableOutsideCode },
    // target-values
    { "adapter area the target does not derive, huge",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.adapterAreaBytes[0] = std::numeric_limits<uint64_t>::max();
      },
      "target-values",
      PayloadError::ValueMismatch },
    { "a feature of another architecture",
      X64,
      SystemV,
      [](CompiledCode&, TargetDescription& target) {
          target.features = isoline::compiler::machine::featuresOf(Architecture::Arm64);
      },
      "target-values",
      PayloadError::ValueMismatch },
    { "landing pads on x86-64",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.branchTargets = isoline::compiler::BranchTargetEnforcement::ArmBti;
      },
      "target-values",
      PayloadError::ValueMismatch },
    // spill-ranges
    { "a spill range on the trampoline's frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.frames[frameStartingAt(code, code.trampolineOffset)].spillBytes = 8;
      },
      "spill-ranges",
      PayloadError::SlotOutOfFrame },
    { "a spill range over the context slot, in code without exception sites",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          // Without sites the frame-bodies rule checks only the frames with a spill range.
          code.exceptionSites.clear();
          auto& frame = frameOfFunction(code, 0);
          frame.spillOffset = -8;
          frame.spillBytes = 8;
      },
      "spill-ranges",
      PayloadError::SlotOutOfFrame },
    { "a spill range past its frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          frameHolding(code, mapWithSlotsOf(code).codeOffset).spillBytes = 1U << 30;
      },
      "spill-ranges",
      PayloadError::SlotOutOfFrame,
      DefectSample::Exceptions },
    { "a spill range below its frame",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) {
          frameHolding(code, mapWithSlotsOf(code).codeOffset).spillOffset =
              std::numeric_limits<int32_t>::min();
      },
      "spill-ranges",
      PayloadError::SlotOutOfFrame,
      DefectSample::Exceptions },
    { "a positive spill offset on x86-64: the return address, above the frame pointer",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          frameHolding(code, mapWithSlotsOf(code).codeOffset).spillOffset = 8;
      },
      "spill-ranges",
      PayloadError::SlotOutOfFrame,
      DefectSample::Exceptions },
    { "a spill range over the context slot",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          frameHolding(code, mapWithSlotsOf(code).codeOffset).spillOffset = -8;
      },
      "spill-ranges",
      PayloadError::SlotOutOfFrame,
      DefectSample::Exceptions },
    { "a spill range below a body whose allocation is gone",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const& map = mapWithSlotsOf(code);
          auto const function =
              static_cast<uint32_t>(std::ranges::upper_bound(code.functionOffsets, map.codeOffset)
                                    - code.functionOffsets.begin() - 1);
          recordOfFunction(code, function, UnwindOperation::AllocateSmall).size = 0;
      },
      "spill-ranges",
      PayloadError::SlotOutOfFrame,
      DefectSample::Exceptions },
    // frame-bodies
    { "an allocation past the frame its cost allows",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          recordOfFunction(code, nestedSiteOf(code).codeIndex, UnwindOperation::AllocateSmall).size =
              1U << 31;
      },
      "frame-bodies",
      PayloadError::FrameBodyInvalid,
      DefectSample::Exceptions },
    { "a frame pointer above where the stack pointer moved",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          recordOfFunction(code, nestedSiteOf(code).codeIndex, UnwindOperation::SetFramePointer).size = 1'000;
      },
      "frame-bodies",
      PayloadError::FrameBodyInvalid,
      DefectSample::Exceptions },
    { "an arm64 save past the frame",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) {
          recordOfFunction(code, nestedSiteOf(code).codeIndex, UnwindOperation::SaveRegisterPair).size =
              4'000;
      },
      "frame-bodies",
      PayloadError::FrameBodyInvalid,
      DefectSample::Exceptions },
    { "an arm64 frame whose frame pointer is never set",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) {
          recordOfFunction(code, nestedSiteOf(code).codeIndex, UnwindOperation::SetFramePointer).operation =
              UnwindOperation::SignReturnAddress;
      },
      "frame-bodies",
      PayloadError::FrameBodyInvalid,
      DefectSample::Exceptions },
    // handlers
    { "a handler its own parent",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& handler = nestedHandlerOf(code);
          handler.parent = static_cast<uint32_t>(&handler - code.handlers.data());
      },
      "handlers",
      PayloadError::ParentNotBeforeIndex,
      DefectSample::Exceptions },
    { "a handler's clauses past the clause table",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.handlers.front().clausesBegin = static_cast<uint32_t>(code.catches.size());
      },
      "handlers",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a handler's label depth not past its parent's",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& handler = nestedHandlerOf(code);
          handler.labelDepth = code.handlers[handler.parent].labelDepth;
      },
      "handlers",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a root handler of label depth 0",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.handlers.front().labelDepth = 0; },
      "handlers",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a clause's tag past the module's",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { taggedClauseOf(code).tag = 1; },
      "handlers",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a handler in code without a context slot",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.handlers.push_back({ .labelDepth = 1, .parent = isoline::compiler::NoHandler });
      },
      "handlers",
      PayloadError::ValueMismatch },
    // stack-maps
    { "stack maps out of order",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          REQUIRE(code.stackMaps.size() >= 2);
          std::swap(code.stackMaps[0], code.stackMaps[1]);
      },
      "stack-maps",
      PayloadError::NotAscending,
      DefectSample::Exceptions },
    { "a map's slots past the slot table",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          mapWithSlotsOf(code).firstSlot = static_cast<uint32_t>(code.stackMapSlots.size());
      },
      "stack-maps",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a slot of no map",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.stackMapSlots.push_back(code.stackMapSlots.back()); },
      "stack-maps",
      PayloadError::CountMismatch,
      DefectSample::Exceptions },
    { "a gap before a map's slots, inside the slot table",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& map = mapWithSlotsOf(code);
          code.stackMapSlots.insert(code.stackMapSlots.begin() + map.firstSlot,
                                    code.stackMapSlots[map.firstSlot]);
          ++map.firstSlot;
      },
      "stack-maps",
      PayloadError::CountMismatch,
      DefectSample::Exceptions },
    { "a map's items past its function's frame cost",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.stackMaps.front().opaqueCount = 1U << 30; },
      "stack-maps",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a safepoint in an adapter",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.stackMaps.back().codeOffset = code.adapterOffsets.back() + 1;
      },
      "stack-maps",
      PayloadError::SafepointOutsideFrame,
      DefectSample::Exceptions },
    { "a slot below its spill range",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const& map = mapWithSlotsOf(code);
          code.stackMapSlots[map.firstSlot] = frameHolding(code, map.codeOffset).spillOffset - 8;
      },
      "stack-maps",
      PayloadError::SlotOutsideSpillRange,
      DefectSample::Exceptions },
    // exception-sites
    { "sites out of order",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          REQUIRE(code.exceptionSites.size() >= 2);
          std::swap(code.exceptionSites[0], code.exceptionSites[1]);
      },
      "exception-sites",
      PayloadError::NotAscending,
      DefectSample::Exceptions },
    { "a site outside its function",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& site = nestedSiteOf(code);
          site.codeIndex = site.codeIndex == 0 ? 1 : 0;
      },
      "exception-sites",
      PayloadError::SafepointOutsideFrame,
      DefectSample::Exceptions },
    { "a site's function past the module's",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.exceptionSites.front().codeIndex = static_cast<uint32_t>(code.functionOffsets.size());
      },
      "exception-sites",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a site's handler past the handlers",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          nestedSiteOf(code).innermostHandler = static_cast<uint32_t>(code.handlers.size());
      },
      "exception-sites",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a site's stack map at another address",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& site = nestedSiteOf(code);
          site.stackMap = site.stackMap == 0 ? 1 : 0;
      },
      "exception-sites",
      PayloadError::ValueMismatch,
      DefectSample::Exceptions },
    { "a site one landing pad short of its chain",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { --nestedSiteOf(code).landingPadCount; },
      "exception-sites",
      PayloadError::CountMismatch,
      DefectSample::Exceptions },
    { "a site's label depth past what its function's body can open",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { nestedSiteOf(code).labelDepth = 1U << 30; },
      "exception-sites",
      PayloadError::IndexOutOfRange,
      DefectSample::Exceptions },
    { "a site with handlers marked Discarded",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          nestedSiteOf(code).kind = isoline::compiler::SiteKind::Discarded;
      },
      "exception-sites",
      PayloadError::ValueMismatch,
      DefectSample::Exceptions },
    { "a site with opaque items marked Discarded",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) {
          auto& site = siteWithoutHandlerOf(code);
          REQUIRE(code.stackMaps[site.stackMap].opaqueCount != 0);
          site.kind = isoline::compiler::SiteKind::Discarded;
      },
      "exception-sites",
      PayloadError::ValueMismatch,
      DefectSample::Exceptions },
    { "a site with landing pads but no handler marked Discarded",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& site = siteWithoutHandlerOf(code);
          site.kind = isoline::compiler::SiteKind::Discarded;
          site.labelDepth = 0;
          site.firstLandingPad = 0;
          site.landingPadCount = 1;
      },
      "exception-sites",
      PayloadError::ValueMismatch,
      DefectSample::Exceptions },
    { "a site with root slots marked Discarded",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const found = std::ranges::find_if(code.exceptionSites, [&](auto const& site) {
              return code.stackMaps[site.stackMap].slotCount != 0;
          });
          REQUIRE(found != code.exceptionSites.end());
          found->kind = isoline::compiler::SiteKind::Discarded;
          found->labelDepth = 0;
          found->innermostHandler = isoline::compiler::NoHandler;
          found->landingPadCount = 0;
      },
      "exception-sites",
      PayloadError::ValueMismatch,
      DefectSample::Exceptions },
    { "a site's return address past every frame, in the unwind table",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          REQUIRE(code.unwindTableBytes != 0);
          code.exceptionSites.back().returnOffset = static_cast<uint32_t>(code.code.size() - 1);
      },
      "exception-sites",
      PayloadError::SafepointOutsideFrame,
      DefectSample::Exceptions },
    { "a landing pad in its frame's last byte, its first word past the frame",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto& pad = code.landingPads[nestedSiteOf(code).firstLandingPad];
          auto const& frame = frameHolding(code, pad);
          pad = frame.functionOffset + frame.functionBytes - 1;
      },
      "exception-sites",
      PayloadError::LandingPadEntryMismatch,
      DefectSample::Exceptions },
    { "a gap before a site's landing pads, inside the pad table",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { ++nestedSiteOf(code).firstLandingPad; },
      "exception-sites",
      PayloadError::CountMismatch,
      DefectSample::Exceptions },
    { "a landing pad of no site",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.landingPads.push_back(code.landingPads.back()); },
      "exception-sites",
      PayloadError::CountMismatch,
      DefectSample::Exceptions },
    { "an x86-64 landing pad one byte past its endbr64",
      X64,
      Windows,
      [](CompiledCode& code, TargetDescription&) { ++code.landingPads[nestedSiteOf(code).firstLandingPad]; },
      "exception-sites",
      PayloadError::LandingPadEntryMismatch,
      DefectSample::Exceptions },
    { "an arm64 landing pad off its instruction alignment",
      Arm64,
      Apple,
      [](CompiledCode& code, TargetDescription&) {
          code.landingPads[nestedSiteOf(code).firstLandingPad] += 2;
      },
      "exception-sites",
      PayloadError::LandingPadEntryMismatch,
      DefectSample::Exceptions },
    { "an arm64 landing pad past its bti j",
      Arm64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.landingPads[nestedSiteOf(code).firstLandingPad] += 4;
      },
      "exception-sites",
      PayloadError::LandingPadEntryMismatch,
      DefectSample::Exceptions },
    { "an arm64 landing pad past its context reload",
      Arm64,
      Windows,
      [](CompiledCode& code, TargetDescription&) {
          code.landingPads[nestedSiteOf(code).firstLandingPad] += 4;
      },
      "exception-sites",
      PayloadError::LandingPadEntryMismatch,
      DefectSample::Exceptions },
    { "a landing pad in its function's prologue",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto const& site = nestedSiteOf(code);
          code.landingPads[site.firstLandingPad] = code.functionOffsets[site.codeIndex];
      },
      "exception-sites",
      PayloadError::LandingPadOutsideFunction,
      DefectSample::Exceptions },
    // call-targets
    { "call target mid-function",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.callTargets[0] = code.functionOffsets[0] + 1; },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    { "no call targets",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.callTargets.clear(); },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    { "call targets at a function's and an adapter's entry",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.callTargets = { code.functionOffsets[0], code.adapterOffsets[0] };
      },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    { "the trampoline twice",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.callTargets = { code.trampolineOffset, code.trampolineOffset };
      },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    { "trampoline off the call-target alignment",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.trampolineOffset += 4;
          code.callTargets = { code.trampolineOffset };
      },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    { "UBSan's function signature before the trampoline",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          // 0xc105cafe, little-endian, where a sanitized caller reads it (compiler::EntryPrefixBytes).
          static constexpr auto Signature = std::to_array(
              { std::byte { 0xfe }, std::byte { 0xca }, std::byte { 0x05 }, std::byte { 0xc1 } });
          auto const prefix = code.trampolineOffset - isoline::compiler::EntryPrefixBytes;
          std::ranges::copy(Signature, std::next(code.code.begin(), static_cast<std::ptrdiff_t>(prefix)));
      },
      "call-targets",
      PayloadError::CallTargetNotAnEntry },
    // context-slots
    { "context slot imports out of order",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { std::ranges::reverse(code.contextSlots); },
      "context-slots",
      PayloadError::NotAscending,
      DefectSample::ContextSlots },
    { "a context slot import listed twice",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.contextSlots[1] = code.contextSlots[0]; },
      "context-slots",
      PayloadError::NotAscending,
      DefectSample::ContextSlots },
    { "a context slot access of a function of the module's own",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.contextSlots[1] = code.contextSlots[0];
          code.contextSlots[1].function = 2;
      },
      "context-slots",
      PayloadError::ValueMismatch,
      DefectSample::ContextSlots },
    { "a context slot access of no function",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.contextSlots[1].function = std::numeric_limits<uint32_t>::max();
      },
      "context-slots",
      PayloadError::ValueMismatch,
      DefectSample::ContextSlots },
    { "a context slot set of an import of a get's type",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.contextSlots[0].access.direction = isoline::runtime::ContextSlotDirection::Set;
      },
      "context-slots",
      PayloadError::ValueMismatch,
      DefectSample::ContextSlots },
    { "a context slot access of another width than its import's",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.contextSlots[1].access.width = isoline::runtime::ContextSlotWidth::Bits64;
      },
      "context-slots",
      PayloadError::ValueMismatch,
      DefectSample::ContextSlots },
    { "a context slot past the last",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          code.contextSlots[0].access.slot = isoline::runtime::ContextSlotCount;
      },
      "context-slots",
      PayloadError::ValueMismatch,
      DefectSample::ContextSlots },
});

/// @p wat compiled in guard-page mode for (@p architecture, @p abi), and its module.
struct Sample
{
    std::shared_ptr<isoline::validate::ValidatedModule const> module; ///< The module.
    CompiledCode code;                                                ///< Its code.
};

/// @p wat compiled in guard-page mode for (@p architecture, @p abi), with exception handling where
/// @p sample says.
[[nodiscard]] Sample sampleFor(std::string_view wat,
                               Architecture architecture,
                               OperatingSystemAbi abi,
                               DefectSample sample = DefectSample::Plain)
{
    auto module = isoline::execution::testing::moduleOf(wat);
    auto config = configOf(architecture, abi, isoline::compiler::BoundsMode::GuardPages);
    if (sample == DefectSample::Exceptions)
        config = isoline::object::testing::withExceptionHandling(config);
    auto const list = sample == DefectSample::ContextSlots
                          ? std::span<isoline::runtime::ContextSlotImport const> { isoline::runtime::testing::
                                                                                       ContextSlotModuleList }
                          : std::span<isoline::runtime::ContextSlotImport const> {};
    auto code = compiled(*module, config, list);
    return Sample { .module = std::move(module), .code = std::move(code) };
}

/// The module @p row's defect is made in, compiled for its target.
[[nodiscard]] Sample sampleOf(DefectRow const& row)
{
    auto const wat = [&] {
        if (row.sample == DefectSample::Exceptions)
            return isoline::object::testing::ExceptionModule;
        if (row.sample == DefectSample::Simd)
            return isoline::object::testing::SimdModule;
        if (row.sample == DefectSample::ContextSlots)
            return isoline::runtime::testing::ContextSlotModule;
        return DefectModule;
    }();
    return sampleFor(wat, row.architecture, row.abi, row.sample);
}

/// ExceptionModule compiled with exception handling for (@p architecture, @p abi), accepted as it is.
[[nodiscard]] Sample exceptionSampleFor(Architecture architecture, OperatingSystemAbi abi)
{
    auto sample =
        sampleFor(isoline::object::testing::ExceptionModule, architecture, abi, DefectSample::Exceptions);
    auto const accepted = checkStructure(sample.code, *sample.module, sample.code.config.target);
    if (!accepted)
        FAIL("refused with " << isoline::object::toString(accepted.error()));
    REQUIRE_FALSE(sample.code.exceptionSites.empty());
    REQUIRE_FALSE(sample.code.stackMapSlots.empty());
    return sample;
}

/// @p wat compiled with garbage collection for (@p architecture, @p abi) in deterministic mode (P20b): every
/// call and allocation a safepoint whose map holds the abstract stack's moving roots.
[[nodiscard]] Sample gcSampleOf(std::string_view wat, Architecture architecture, OperatingSystemAbi abi)
{
    auto module = isoline::execution::testing::moduleOf(wat);
    auto const config = isoline::object::testing::withGarbageCollection(
        configOf(architecture, abi, isoline::compiler::BoundsMode::Explicit));
    auto code = isoline::object::testing::compiledWithGc(*module, config);
    return Sample { .module = std::move(module), .code = std::move(code) };
}

/// GcModule compiled as gcSampleOf() does, accepted as it is.
[[nodiscard]] Sample gcSampleFor(Architecture architecture, OperatingSystemAbi abi)
{
    auto sample = gcSampleOf(isoline::compiler::testing::GcModule, architecture, abi);
    auto const accepted = checkStructure(sample.code, *sample.module, sample.code.config.target);
    if (!accepted)
        FAIL("refused with " << isoline::object::toString(accepted.error()));
    REQUIRE(sample.code.stackMaps.size() > 1);
    REQUIRE_FALSE(sample.code.stackMapSlots.empty());
    return sample;
}

/// The error checkStructure() refuses @p sample with (REQUIRE: it refuses it).
[[nodiscard]] PayloadError refusalOf(Sample const& sample)
{
    auto const result = checkStructure(sample.code, *sample.module, sample.code.config.target);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

/// The name of the first rule that refuses @p code under @p module and @p target; empty where none does.
[[nodiscard]] std::string_view firstRefusingRule(CompiledCode const& code,
                                                 isoline::validate::ValidatedModule const& module,
                                                 TargetDescription const& target)
{
    auto const subject =
        isoline::object::StructureSubject { .code = code, .module = module, .target = target };
    for (auto const& rule: structureRules())
        if (!rule.check(subject))
            return rule.name;
    return {};
}

} // namespace

TEST_CASE("Structure.acceptsCompilerOutput")
{
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
        for (auto const boundsMode: isoline::object::testing::BoundsModes)
            for (auto const wat: isoline::object::testing::Modules)
            {
                INFO(wat << " for architecture " << std::to_underlying(architecture) << ", ABI "
                         << std::to_underlying(abi) << ", bounds mode " << std::to_underlying(boundsMode));
                auto const module = isoline::execution::testing::moduleOf(wat);
                auto const code = compiled(*module, configOf(architecture, abi, boundsMode));
                auto const result = checkStructure(code, *module, code.config.target);
                CHECK(firstRefusingRule(code, *module, code.config.target).empty());
                if (!result)
                    FAIL_CHECK("refused with " << isoline::object::toString(result.error()));
            }

    // The exception records of a module that throws and catches, compiled with exception handling.
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        INFO("exceptions for architecture " << std::to_underlying(architecture) << ", ABI "
                                            << std::to_underlying(abi));
        [[maybe_unused]] auto const sample = exceptionSampleFor(architecture, abi);
    }

    // A step countdown in a frame slot no compile records, within its function's frame.
    auto sample = sampleFor(DefectModule, Architecture::X64, OperatingSystemAbi::SystemV);
    REQUIRE_FALSE(sample.code.faultSites.empty());
    sample.code.faultSites[0].stepCountdown = { .kind = FaultSiteLocationKind::FrameSlot,
                                                .frameDisplacement = -8 };
    CHECK(checkStructure(sample.code, *sample.module, sample.code.config.target).has_value());

    // A step countdown in the last general register of the target's file.
    sample.code.faultSites[0].stepCountdown = { .kind = FaultSiteLocationKind::Register,
                                                .registerNumber = 15 };
    CHECK(checkStructure(sample.code, *sample.module, sample.code.config.target).has_value());

    // The compiler's own entry-poll frames, after their function's, start no entry and are accepted.
    CHECK(pollFrameOf(sample.code) < sample.code.frames.size());

    // A register byte in a record that names none.
    auto const allocation = std::ranges::find_if(sample.code.unwindRecords, [](auto const& record) {
        return record.operation == UnwindOperation::AllocateSmall
               || record.operation == UnwindOperation::AllocateLarge;
    });
    REQUIRE(allocation != sample.code.unwindRecords.end());
    allocation->registerNumber = 0xff;
    CHECK(checkStructure(sample.code, *sample.module, sample.code.config.target).has_value());

    // An arm64 .xdata header whose E bit packs its one epilogue: its Epilog Count is a code index, not
    // scopes.
    auto arm64 = sampleFor(DefectModule, Architecture::Arm64, OperatingSystemAbi::Windows);
    auto const last =
        entryOffset(arm64.code, static_cast<uint32_t>(arm64.code.frames.size()) - 1, Arm64EntryBytes);
    auto const blob = wordAt(arm64.code, last + Arm64UnwindData);
    putWordAt(arm64.code, blob, wordAt(arm64.code, blob) | (1U << 21) | (31U << 22));
    CHECK(checkStructure(arm64.code, *arm64.module, arm64.code.config.target).has_value());
}

TEST_CASE("Structure.typedEntryRuleRefusesOnItsOwn")
{
    // The typed-entry-offsets rule, called on its own as structureRules() offers it: what the rules before it
    // would refuse first (a target no backend creates, which target-values refuses) it refuses too, and each
    // of its own refusals: an entry missing for a type that has one, entries of two types not ascending, and
    // an entry where no frame starts.
    auto const rules = structureRules();
    auto const rule = std::ranges::find(
        rules, std::string_view { "typed-entry-offsets" }, &isoline::object::StructureRule::name);
    REQUIRE(rule != rules.end());
    auto const refusalOf = [&](CompiledCode const& code,
                               isoline::validate::ValidatedModule const& module,
                               TargetDescription const& target) {
        auto const checked = rule->check(
            isoline::object::StructureSubject { .code = code, .module = module, .target = target });
        REQUIRE_FALSE(checked.has_value());
        return checked.error();
    };
    auto const sample = sampleFor(DefectModule, Architecture::X64, OperatingSystemAbi::SystemV);
    auto const& offsets = sample.code.typedEntryOffsets;
    // $load and $call share a type, $store has its own: the entries are a, b, a, ascending.
    REQUIRE(offsets.size() == 3);
    REQUIRE(offsets[0] == offsets[2]);
    REQUIRE(offsets[0] < offsets[1]);
    REQUIRE(rule->check(isoline::object::StructureSubject { .code = sample.code,
                                                            .module = *sample.module,
                                                            .target = sample.code.config.target })
                .has_value());
    auto target = sample.code.config.target;
    target.features = target.features.with(isoline::compiler::machine::CpuFeature::Cssc);
    CHECK(refusalOf(sample.code, *sample.module, target) == PayloadError::ValueMismatch);
    auto code = sample.code;
    code.typedEntryOffsets = { 0, offsets[1], 0 };
    CHECK(refusalOf(code, *sample.module, sample.code.config.target) == PayloadError::ValueMismatch);
    code.typedEntryOffsets = { offsets[1], offsets[0], offsets[1] };
    CHECK(refusalOf(code, *sample.module, sample.code.config.target) == PayloadError::NotAscending);
    code.typedEntryOffsets = { offsets[0], offsets[1] + 1, offsets[0] };
    CHECK(refusalOf(code, *sample.module, sample.code.config.target) == PayloadError::FrameMismatch);
}

TEST_CASE("Structure.tailCallFramesAreBounded")
{
    // P5b Decisions D7 and D19: past its own frame, a function opens one frame for its entry poll's slow path
    // and two per tail call it holds (arm64's restored and resumed ranges, x86-64's link-only one), and on
    // arm64 its tail entry, so the loader admits up to that many, signed as the ABI allows, and refuses one
    // more.
    constexpr auto Wat = std::string_view { R"((module
  (func $g (param i32) (result i32) (local.get 0))
  (func $f (param i32) (result i32)
    (if (result i32) (local.get 0) (then (return_call $g (local.get 0))) (else (i32.const 7))))
))" };
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
    {
        INFO("architecture " << int { std::to_underlying(architecture) });
        auto sample = sampleFor(Wat, architecture, OperatingSystemAbi::SystemV);
        auto const& target = sample.code.config.target;
        REQUIRE(checkStructure(sample.code, *sample.module, target).has_value());
        auto& code = sample.code;
        auto const own = frameStartingAt(code, code.functionOffsets[1]);
        auto const next = [&] {
            auto const entry = std::ranges::find_if(
                code.frames.begin() + static_cast<std::ptrdiff_t>(own) + 1,
                code.frames.end(),
                [&](FrameDescription const& frame) {
                    return frame.functionOffset == code.trampolineOffset
                           || std::ranges::contains(code.adapterOffsets, frame.functionOffset);
                });
            return static_cast<std::size_t>(entry - code.frames.begin());
        };
        // One poll frame, two for the one tail call, and arm64's tail entries (machine::TailEntryKinds).
        auto const bound =
            std::size_t { 3 }
            + (architecture == Architecture::Arm64 ? isoline::compiler::machine::TailEntryKinds : 0);
        // A frame of no records split off the end of the function's own, its records where they were.
        auto const splitOwn = [&] {
            splitFrameAfter(code, own, code.frames[own].functionBytes - 1, ReturnAddressSigning::None);
            code.frames[own + 1].firstRecord = code.frames[own].firstRecord + code.frames[own].recordCount;
            for (auto& record: code.unwindRecords)
                if (record.function > own)
                    ++record.function;
        };
        REQUIRE(next() - own - 1 <= bound);
        while (next() - own - 1 < bound)
        {
            splitOwn();
            CHECK(firstRefusingRule(code, *sample.module, target).empty());
        }
        splitOwn();
        auto const result = checkStructure(code, *sample.module, target);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == PayloadError::FrameMismatch);
        CHECK(firstRefusingRule(code, *sample.module, target) == "frames");
    }
}

TEST_CASE("Structure.onlyTailEntriesFollowATailEntry")
{
    // P5b Decision D19: on arm64 a function's tail entries, which sign, come last among the frames it opens
    // past its own; an unsigned frame after one, though within the function's bound, is refused.
    auto sample = sampleFor(DefectModule, Architecture::Arm64, OperatingSystemAbi::SystemV);
    auto& code = sample.code;
    auto const& target = sample.code.config.target;
    REQUIRE(checkStructure(code, *sample.module, target).has_value());
    auto const startsEntry = [&](FrameDescription const& frame) {
        return frame.functionOffset == code.trampolineOffset
               || std::ranges::contains(code.functionOffsets, frame.functionOffset)
               || std::ranges::contains(code.adapterOffsets, frame.functionOffset);
    };
    auto const tailEntry = std::ranges::find_if(code.frames, [&](FrameDescription const& frame) {
        return frame.signing != ReturnAddressSigning::None && !startsEntry(frame);
    });
    REQUIRE(tailEntry != code.frames.end());
    splitFrameAfter(code,
                    static_cast<std::size_t>(tailEntry - code.frames.begin()),
                    tailEntry->functionBytes - 1,
                    ReturnAddressSigning::None);
    auto const result = checkStructure(code, *sample.module, target);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == PayloadError::FrameMismatch);
    CHECK(firstRefusingRule(code, *sample.module, target) == "frames");
}

TEST_CASE("Structure.aFrameSlotSiteInAModuleWithoutFunctions")
{
    // No function, so the trampoline's frame is the first: a forged frame-slot site there is below every
    // function, and refused as a value.
    auto sample = sampleFor("(module (memory 1))", Architecture::X64, OperatingSystemAbi::SystemV);
    auto const& target = sample.code.config.target;
    REQUIRE(sample.code.functionOffsets.empty());
    REQUIRE(checkStructure(sample.code, *sample.module, target).has_value());
    sample.code.faultSites = { isoline::compiler::FaultSite {
        .codeOffset = sample.code.trampolineOffset,
        .memory = 0,
        .stepCountdown = { .kind = FaultSiteLocationKind::FrameSlot, .frameDisplacement = -8 } } };
    auto const result = checkStructure(sample.code, *sample.module, target);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error() == PayloadError::SlotOutOfFrame);
    CHECK(firstRefusingRule(sample.code, *sample.module, target) == "fault-sites");
}

TEST_CASE("Structure.rules")
{
    auto const& row = GENERATE(from_range(Defects));
    INFO(row.defect);
    auto sample = sampleOf(row);
    auto target = sample.code.config.target;
    REQUIRE(checkStructure(sample.code, *sample.module, target).has_value());
    row.apply(sample.code, target);
    auto const result = checkStructure(sample.code, *sample.module, target);
    REQUIRE_FALSE(result.has_value());
    CHECK(isoline::object::toString(result.error()) == isoline::object::toString(row.error));
    CHECK(firstRefusingRule(sample.code, *sample.module, target) == row.rule);
}

TEST_CASE("Structure.refusesContextSlotsOfNoFunctionImport")
{
    // Function indices count function imports alone: the module's second import is function 0, and its
    // function 1, of a get's type too, is its own.
    auto sample = sampleFor(R"((module
  (import "env" "memory" (memory 1))
  (import "env" "get" (func (result i32)))
  (func (result i32) (call 0))))",
                            X64,
                            SystemV);
    auto const listed = [&](uint32_t function) {
        sample.code.contextSlots = { isoline::runtime::testing::ContextSlotModuleList[0] };
        sample.code.contextSlots[0].function = function;
        return checkStructure(sample.code, *sample.module, sample.code.config.target);
    };
    CHECK(listed(0).has_value());
    for (auto const function: { uint32_t { 1 }, uint32_t { 2 } })
    {
        CAPTURE(function);
        auto const result = listed(function);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == PayloadError::ValueMismatch);
    }
}

TEST_CASE("Structure.everyRuleIsExercised")
{
    auto exercised = std::set<std::string_view> {};
    for (auto const& row: Defects)
        exercised.insert(row.rule);
    auto named = std::set<std::string_view> {};
    for (auto const& rule: structureRules())
    {
        CHECK(rule.check != nullptr);
        CHECK(named.insert(rule.name).second);
        CHECK(exercised.contains(rule.name));
    }
    CHECK(exercised == named);

    // Every error past the codec's, which only the structure rules return, is some row's.
    auto const first = uint32_t { std::to_underlying(PayloadError::OffsetOutOfCode) };
    auto const last = uint32_t { std::to_underlying(isoline::object::LastPayloadError) };
    for (auto const error: std::views::iota(first, last + 1))
    {
        INFO(isoline::object::toString(static_cast<PayloadError>(error)));
        CHECK(std::ranges::contains(Defects, static_cast<PayloadError>(error), &DefectRow::error));
    }
}

// ---- the vector constants (P5b D11, D19)
// --------------------------------------------------------------------------------------

TEST_CASE("PoolValidation.everyPoolInsideADataRange")
{
    // Every target's code for SimdModule carries a pool of its constants, in either bounds mode, and the
    // pool lies inside one of its data ranges, aligned, whole constants: the load accepts it.
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        INFO("architecture " << std::to_underlying(architecture) << ", ABI " << std::to_underlying(abi));
        for (auto const mode: isoline::object::testing::BoundsModes)
        {
            auto const module = isoline::execution::testing::moduleOf(isoline::object::testing::SimdModule);
            auto const code = compiled(*module, configOf(architecture, abi, mode));
            // At least its three distinct constants, which no instruction writes.
            CHECK(code.constantPoolBytes >= 3 * isoline::compiler::machine::VectorConstantPool::EntryBytes);
            CHECK(code.constantPoolOffset % isoline::compiler::machine::VectorConstantPool::EntryBytes == 0);
            CHECK(std::ranges::any_of(code.dataRanges, [&](isoline::compiler::CodeRange const& range) {
                return range.offset <= code.constantPoolOffset
                       && code.constantPoolOffset + code.constantPoolBytes <= range.offset + range.size;
            }));
            CHECK(checkStructure(code, *module, code.config.target).has_value());
        }
    }
}

TEST_CASE("PoolValidation.poolOutsideDataRangeRefused")
{
    // A pool the loader cannot place inside one data range is refused, on every target: moved into
    // instructions (the trampoline), straddling its range's end, or reaching past the code; and a pool
    // whose data range is gone, so that its constants would be decoded as instructions.
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        INFO("architecture " << std::to_underlying(architecture) << ", ABI " << std::to_underlying(abi));
        auto const sample =
            sampleFor(isoline::object::testing::SimdModule, architecture, abi, DefectSample::Simd);
        REQUIRE(checkStructure(sample.code, *sample.module, sample.code.config.target).has_value());
        REQUIRE(sample.code.constantPoolBytes != 0);
        auto const range =
            std::ranges::find_if(sample.code.dataRanges, [&](isoline::compiler::CodeRange const& r) {
                return r.offset <= sample.code.constantPoolOffset
                       && sample.code.constantPoolOffset < r.offset + r.size;
            });
        REQUIRE(range != sample.code.dataRanges.end());
        auto const rangeIndex = static_cast<std::size_t>(range - sample.code.dataRanges.begin());

        auto inTrampoline = sample;
        inTrampoline.code.constantPoolOffset = inTrampoline.code.trampolineOffset;
        CHECK(refusalOf(inTrampoline) == PayloadError::PoolOutsideDataRange);

        auto straddling = sample;
        straddling.code.constantPoolBytes = range->offset + range->size - sample.code.constantPoolOffset + 16;
        CHECK(refusalOf(straddling) == PayloadError::PoolOutsideDataRange);

        auto pastCode = sample;
        pastCode.code.constantPoolOffset = (sizeOf(sample.code) + 15) / 16 * 16;
        CHECK(refusalOf(pastCode) == PayloadError::PoolOutsideDataRange);

        auto rangeGone = sample;
        rangeGone.code.dataRanges.erase(rangeGone.code.dataRanges.begin()
                                        + static_cast<std::ptrdiff_t>(rangeIndex));
        CHECK(refusalOf(rangeGone) == PayloadError::PoolOutsideDataRange);
    }
}

// ---- the exception records (P5b D19)
// --------------------------------------------------------------------------------------

TEST_CASE("StackMapValidation.everySafepointInARange")
{
    // Every safepoint the compiler records, a site's and its stack map's, lies strictly inside its function's
    // own frame, on every target; one moved out of it, into an adapter or the trampoline, is refused.
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        INFO("architecture " << std::to_underlying(architecture) << ", ABI " << std::to_underlying(abi));
        auto sample = exceptionSampleFor(architecture, abi);
        auto& code = sample.code;
        for (auto const& site: code.exceptionSites)
        {
            auto const& frame = frameOfFunction(code, site.codeIndex);
            CHECK(site.returnOffset > frame.functionOffset);
            CHECK(site.returnOffset < frame.functionOffset + frame.functionBytes);
            CHECK(code.stackMaps[site.stackMap].codeOffset == site.returnOffset);
        }

        auto inAdapter = sample;
        inAdapter.code.stackMaps.back().codeOffset = inAdapter.code.adapterOffsets.back() + 1;
        CHECK(refusalOf(inAdapter) == PayloadError::SafepointOutsideFrame);

        // A site and its map moved together into the trampoline, past every function.
        auto inTrampoline = sample;
        inTrampoline.code.exceptionSites.back().returnOffset = inTrampoline.code.trampolineOffset + 1;
        inTrampoline.code.stackMaps.back().codeOffset = inTrampoline.code.trampolineOffset + 1;
        CHECK(refusalOf(inTrampoline) == PayloadError::SafepointOutsideFrame);

        // A site at its function's first byte, where no return address lies.
        auto atEntry = sample;
        auto& site = atEntry.code.exceptionSites.front();
        auto const entry = atEntry.code.functionOffsets[site.codeIndex];
        site.returnOffset = entry;
        atEntry.code.stackMaps[site.stackMap].codeOffset = entry;
        CHECK(refusalOf(atEntry) == PayloadError::SafepointOutsideFrame);

        // A map in the leading pad, before every frame.
        auto inLeadingPad = sample;
        REQUIRE(inLeadingPad.code.frames.front().functionOffset > 0);
        inLeadingPad.code.stackMaps.front().codeOffset = 0;
        CHECK(refusalOf(inLeadingPad) == PayloadError::SafepointOutsideFrame);
        CHECK(firstRefusingRule(inLeadingPad.code, *inLeadingPad.module, inLeadingPad.code.config.target)
              == "stack-maps");
    }

    // P20b Task 25: a module with garbage collection, whose calls and allocations are all safepoints, keeps
    // every map strictly inside its function's frame, sorted and unique, its slots in that frame's spill
    // range; a map moved out of every frame, or two maps of one safepoint, are refused.
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        INFO("garbage collection, architecture " << std::to_underlying(architecture) << ", ABI "
                                                 << std::to_underlying(abi));
        auto sample = gcSampleFor(architecture, abi);
        auto& code = sample.code;
        CHECK(std::ranges::adjacent_find(
                  code.stackMaps, std::greater_equal {}, &isoline::compiler::StackMapEntry::codeOffset)
              == code.stackMaps.end());
        for (auto const& map: code.stackMaps)
        {
            auto const& frame = frameHolding(code, map.codeOffset);
            for (auto const slot: std::span { code.stackMapSlots }.subspan(map.firstSlot, map.slotCount))
            {
                CHECK(slot >= frame.spillOffset);
                CHECK(int64_t { slot } + 8 <= int64_t { frame.spillOffset } + frame.spillBytes);
            }
        }

        auto inTrampoline = sample;
        inTrampoline.code.stackMaps.back().codeOffset = inTrampoline.code.trampolineOffset + 1;
        CHECK(refusalOf(inTrampoline) == PayloadError::SafepointOutsideFrame);

        auto repeated = sample;
        auto& maps = repeated.code.stackMaps;
        maps[1].codeOffset = maps[0].codeOffset;
        CHECK(refusalOf(repeated) == PayloadError::NotAscending);
    }
}

TEST_CASE("StackMapValidation.slotOutsideFrameRefused")
{
    // P20b Task 25: a moving root's slot is a cell of its own frame's spill range, which a collection
    // rewrites; one above the frame pointer (the caller's frame, the return address) or below the frame's
    // own spill range is refused, as a load would write the collector's forwarded word there.
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        INFO("architecture " << std::to_underlying(architecture) << ", ABI " << std::to_underlying(abi));
        auto const sample = gcSampleFor(architecture, abi);
        auto with = [&](int32_t slot) {
            auto copy = sample;
            auto& map = mapWithSlotsOf(copy.code);
            copy.code.stackMapSlots[map.firstSlot] = slot;
            return copy;
        };
        auto copy = sample;
        auto const& frame = frameHolding(copy.code, mapWithSlotsOf(copy.code).codeOffset);
        CHECK(refusalOf(with(8)) == PayloadError::SlotOutsideSpillRange);
        CHECK(refusalOf(with(0)) == PayloadError::SlotOutsideSpillRange);
        CHECK(refusalOf(with(frame.spillOffset - 8)) == PayloadError::SlotOutsideSpillRange);
        CHECK(refusalOf(with(std::numeric_limits<int32_t>::min())) == PayloadError::SlotOutsideSpillRange);
    }
}

TEST_CASE("StackMapValidation.slotOutsideSpillRangeRefused")
{
    // A slot is one word, all of it inside its frame's spill range: one below it, one past its end and one
    // straddling its end are refused; the range's first and last words are not.
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
    {
        INFO("architecture " << std::to_underlying(architecture));
        auto const sample = exceptionSampleFor(architecture, OperatingSystemAbi::SystemV);
        auto with = [&](auto const& place) {
            auto copy = sample;
            auto& map = mapWithSlotsOf(copy.code);
            auto const& frame = frameHolding(copy.code, map.codeOffset);
            REQUIRE(frame.spillBytes >= 8);
            copy.code.stackMapSlots[map.firstSlot] =
                place(frame.spillOffset, static_cast<int32_t>(frame.spillOffset + frame.spillBytes));
            return copy;
        };
        CHECK(checkStructure(with([](int32_t begin, int32_t) { return begin; }).code,
                             *sample.module,
                             sample.code.config.target)
                  .has_value());
        CHECK(checkStructure(with([](int32_t, int32_t end) { return end - 8; }).code,
                             *sample.module,
                             sample.code.config.target)
                  .has_value());
        CHECK(refusalOf(with([](int32_t begin, int32_t) { return begin - 8; }))
              == PayloadError::SlotOutsideSpillRange);
        CHECK(refusalOf(with([](int32_t, int32_t end) { return end; }))
              == PayloadError::SlotOutsideSpillRange);
        CHECK(refusalOf(with([](int32_t, int32_t end) { return end - 4; }))
              == PayloadError::SlotOutsideSpillRange);
    }
}

TEST_CASE("StackMapValidation.slotsPastATailCallKeepTheirFrame")
{
    // A tail call ends its function's own range on arm64, and what follows its branch is a range the function
    // resumes with its frame built: the out-of-line path of an allocation before the tail call lies there, a
    // safepoint whose roots are the cells of the function's own frame. The compiler's output is accepted, and
    // a slot there is held to that frame's spill range as one in the function's own range is.
    constexpr auto Wat = std::string_view { R"((module
      (type $a (array (mut eqref)))
      (func $first (param (ref $a)) (result eqref) (array.get $a (local.get 0) (i32.const 0)))
      (func $wrap (param eqref) (result eqref)
        (return_call $first (array.new_fixed $a 1 (local.get 0)))))
    )" };
    constexpr auto Wrap = std::size_t { 1 };
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        INFO("architecture " << int { std::to_underlying(architecture) } << ", ABI "
                             << int { std::to_underlying(abi) });
        auto sample = gcSampleOf(Wat, architecture, abi);
        auto& code = sample.code;
        auto const accepted = checkStructure(code, *sample.module, code.config.target);
        if (!accepted)
            FAIL("refused with " << isoline::object::toString(accepted.error()));

        auto& map = mapWithSlotsOf(code);
        auto const own = frameStartingAt(code, code.functionOffsets[Wrap]);
        auto const& ownFrame = code.frames[own];
        REQUIRE(map.codeOffset > ownFrame.functionOffset);
        REQUIRE(ownFrame.spillBytes >= 8);
        auto& holding = frameHolding(code, map.codeOffset);
        // Only arm64 resumes a range past a tail call: x86-64's own range goes on.
        CHECK((&holding != &ownFrame) == (architecture == Architecture::Arm64));

        auto const with = [&](int32_t slot) {
            auto copy = sample;
            copy.code.stackMapSlots[map.firstSlot] = slot;
            return copy;
        };
        CHECK(refusalOf(with(0)) == PayloadError::SlotOutsideSpillRange);
        CHECK(refusalOf(with(ownFrame.spillOffset - 8)) == PayloadError::SlotOutsideSpillRange);
        CHECK(refusalOf(with(ownFrame.spillOffset + static_cast<int32_t>(ownFrame.spillBytes)))
              == PayloadError::SlotOutsideSpillRange);

        if (architecture != Architecture::Arm64)
            continue;
        // A range that does not describe the function's frame has no slot, whatever its function's has: one
        // of no records, as the range of a tail call's branch, and one of another body.
        auto const holdingIndex = static_cast<std::size_t>(&holding - code.frames.data());
        auto unbuilt = sample;
        unbuilt.code.frames[holdingIndex].recordCount = 0;
        CHECK(refusalOf(unbuilt) == PayloadError::SlotOutsideSpillRange);
        auto resized = sample;
        auto records =
            std::span { resized.code.unwindRecords }.subspan(holding.firstRecord, holding.recordCount);
        auto const allocation = std::ranges::find(
            records, UnwindOperation::AllocateStack, &isoline::compiler::UnwindRecord::operation);
        REQUIRE(allocation != records.end());
        allocation->size += 16;
        CHECK(refusalOf(resized) == PayloadError::SlotOutsideSpillRange);
    }
}

TEST_CASE("SiteValidation.landingPadOutsideFunctionRefused")
{
    // A landing pad lies in the body of its site's function, where resuming finds the frame built: one in
    // another function, one in its own prologue and one at its frame's end are refused.
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
    {
        INFO("architecture " << std::to_underlying(architecture));
        auto const sample = exceptionSampleFor(architecture, OperatingSystemAbi::SystemV);
        auto with = [&](auto const& place) {
            auto copy = sample;
            auto const& site = nestedSiteOf(copy.code);
            REQUIRE(site.landingPadCount != 0);
            copy.code.landingPads[site.firstLandingPad] =
                place(copy.code, frameOfFunction(copy.code, site.codeIndex));
            return copy;
        };
        CHECK(refusalOf(with([](CompiledCode const& code, FrameDescription const& frame) {
                  // The first function's body, which the site's function is not.
                  REQUIRE(frame.functionOffset != code.functionOffsets.front());
                  return code.functionOffsets.front() + 1;
              }))
              == PayloadError::LandingPadOutsideFunction);
        CHECK(refusalOf(with([](CompiledCode const&, FrameDescription const& frame) {
                  REQUIRE(frame.prologueBytes != 0);
                  return frame.functionOffset + frame.prologueBytes - 1;
              }))
              == PayloadError::LandingPadOutsideFunction);
        CHECK(refusalOf(with([](CompiledCode const&, FrameDescription const& frame) {
                  return frame.functionOffset + frame.functionBytes;
              }))
              == PayloadError::LandingPadOutsideFunction);
    }
}

TEST_CASE("HandlerValidation.parentNotBeforeIndexRefused")
{
    // A handler's parent is an index below its own, so that every chain ends: a handler its own parent, and
    // one whose parent comes after it, are refused.
    auto const sample = exceptionSampleFor(Architecture::X64, OperatingSystemAbi::SystemV);
    REQUIRE(sample.code.handlers.size() >= 2);

    auto own = sample;
    auto& nested = nestedHandlerOf(own.code);
    nested.parent = static_cast<uint32_t>(&nested - own.code.handlers.data());
    CHECK(refusalOf(own) == PayloadError::ParentNotBeforeIndex);

    auto later = sample;
    later.code.handlers.front().parent = static_cast<uint32_t>(later.code.handlers.size() - 1);
    CHECK(refusalOf(later) == PayloadError::ParentNotBeforeIndex);
}

TEST_CASE("SiteValidation.indexOutOfBoundsRefused")
{
    // Each index the unwinder follows lies inside what it indexes, or a label depth within the labels open
    // where it is read.
    struct IndexRow
    {
        std::string_view index;            ///< The index made out of bounds.
        void (*apply)(CompiledCode& code); ///< Makes it so.
    };
    auto const rows = std::to_array<IndexRow>({
        { "clause",
          [](CompiledCode& code) {
              nestedHandlerOf(code).clausesBegin = static_cast<uint32_t>(code.catches.size());
          } },
        { "tag", [](CompiledCode& code) { taggedClauseOf(code).tag = 1; } },
        { "labelDepth",
          [](CompiledCode& code) {
              auto& site = nestedSiteOf(code);
              site.labelDepth = code.handlers[site.innermostHandler].labelDepth - 1;
          } },
        { "landing pad",
          [](CompiledCode& code) {
              nestedSiteOf(code).firstLandingPad = static_cast<uint32_t>(code.landingPads.size());
          } },
        { "stack map",
          [](CompiledCode& code) {
              nestedSiteOf(code).stackMap = static_cast<uint32_t>(code.stackMaps.size());
          } },
    });
    auto const sample = exceptionSampleFor(Architecture::X64, OperatingSystemAbi::SystemV);
    for (auto const& row: rows)
    {
        INFO(row.index);
        auto defective = sample;
        row.apply(defective.code);
        CHECK(refusalOf(defective) == PayloadError::IndexOutOfRange);
    }
}
