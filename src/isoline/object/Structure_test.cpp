// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <ranges>
#include <set>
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
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/object/RegisterFiles.hpp>
#include <isoline/object/Structure.hpp>
#include <isoline/object/testing/CompiledSamples.hpp>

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
          auto const blob = x64BlobOf(code, static_cast<uint32_t>(code.frames.size()) - 1);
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
    // exception-records: refused whole until D19's checks read them
    { "an exception site",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.exceptionSites.emplace_back(); },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
    { "a handler that is its own parent",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto handler = isoline::compiler::HandlerRecord {};
          handler.parent = 0;
          code.handlers.push_back(handler);
      },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
    { "a catch clause",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.catches.emplace_back(); },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
    { "a landing pad",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.landingPads.push_back(code.functionOffsets[0]); },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
    { "a stack map past its slots",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) {
          auto map = isoline::compiler::StackMapEntry {};
          map.slotCount = 1'000;
          code.stackMaps.push_back(map);
      },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
    { "a stack-map slot",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.stackMapSlots.push_back(-8); },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
    { "a spill range's offset",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frames.back().spillOffset = -16; },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
    { "a spill range's bytes",
      X64,
      SystemV,
      [](CompiledCode& code, TargetDescription&) { code.frames.front().spillBytes = 8; },
      "exception-records",
      PayloadError::ExceptionRecordsUnchecked },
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
});

/// @p wat compiled in guard-page mode for (@p architecture, @p abi), and its module.
struct Sample
{
    std::shared_ptr<isoline::validate::ValidatedModule const> module; ///< The module.
    CompiledCode code;                                                ///< Its code.
};

/// The defect module compiled in guard-page mode for (@p architecture, @p abi).
[[nodiscard]] Sample sampleFor(std::string_view wat, Architecture architecture, OperatingSystemAbi abi)
{
    auto module = isoline::execution::testing::moduleOf(wat);
    auto code = compiled(*module, configOf(architecture, abi, isoline::compiler::BoundsMode::GuardPages));
    return Sample { .module = std::move(module), .code = std::move(code) };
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
    auto sample = sampleFor(DefectModule, row.architecture, row.abi);
    auto target = sample.code.config.target;
    REQUIRE(checkStructure(sample.code, *sample.module, target).has_value());
    row.apply(sample.code, target);
    auto const result = checkStructure(sample.code, *sample.module, target);
    REQUIRE_FALSE(result.has_value());
    CHECK(isoline::object::toString(result.error()) == isoline::object::toString(row.error));
    CHECK(firstRefusingRule(sample.code, *sample.module, target) == row.rule);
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
