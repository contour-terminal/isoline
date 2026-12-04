// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <limits>
#include <memory_resource>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/ByteReader.hpp>
#include <isoline/binary/ByteWriter.hpp>
#include <isoline/cache/Digest.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/object/Sections.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Trap.hpp>

using isoline::binary::Bytes;
using isoline::cache::Digest;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompiledCode;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::object::decodePayload;
using isoline::object::encodePayload;
using isoline::object::PayloadError;
using isoline::object::PayloadLimits;
using isoline::object::PayloadSections;
using isoline::object::SectionId;

namespace
{

/// Modules over what the compiler emits rows for: calls, imports (host scratch), memory accesses (fault sites
/// in guard-page mode), tables, jump tables (data ranges) and loops.
constexpr auto Modules = std::to_array<std::string_view>({
    R"((module))",
    R"((module
  (import "host" "f" (func $host (param i32 i64) (result i32)))
  (memory 1) (table 2 funcref) (global $g (mut i64) (i64.const 7))
  (type $t (func (param i32) (result i32)))
  (elem (i32.const 0) $square $square)
  (func $square (type $t) (i32.mul (local.get 0) (local.get 0)))
  (func $sum (param i32) (result i32) (local i32)
    (loop $l
      (local.set 1 (i32.add (local.get 1) (call_indirect (type $t) (local.get 0) (i32.rem_u (local.get 0) (i32.const 2)))))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
    (i32.store (i32.const 8) (local.get 1))
    (global.set $g (i64.extend_i32_u (local.get 1)))
    (drop (call $host (local.get 1) (i64.const 3)))
    (i32.load (i32.const 8)))
  (func $switch (param i32) (result i32)
    (block $c (block $b (block $a (br_table $a $b $c (local.get 0)))
      (return (i32.const 10))) (return (i32.const 20))) (i32.const 30)))
)",
    R"((module
  (memory 1)
  (func (export "copy") (param i32 i32) (result f64)
    (i64.store offset=16 (local.get 0) (i64.load8_s (local.get 1)))
    (f64.store (local.get 1) (f64.load offset=8 (local.get 0)))
    (f64.load (local.get 1))))
)",
});

/// The targets a payload is written for: every operating system row of every backend.
constexpr auto Targets = std::to_array<std::pair<Architecture, OperatingSystemAbi>>({
    { Architecture::X64, OperatingSystemAbi::SystemV },
    { Architecture::X64, OperatingSystemAbi::Windows },
    { Architecture::Arm64, OperatingSystemAbi::SystemV },
    { Architecture::Arm64, OperatingSystemAbi::Apple },
    { Architecture::Arm64, OperatingSystemAbi::Windows },
});

/// The layout guard-page code relies on.
constexpr auto Layout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                         .guardBytes = uint64_t { 1 } << 16 };

/// A module hash no module has: its bytes count up.
[[nodiscard]] Digest sampleHash()
{
    auto hash = Digest {};
    for (auto const index: std::views::iota(std::size_t { 0 }, hash.size()))
        hash[index] = static_cast<std::byte>(index + 1);
    return hash;
}

/// A configuration for @p architecture and @p abi in @p boundsMode.
[[nodiscard]] CompileConfig configOf(Architecture architecture,
                                     OperatingSystemAbi abi,
                                     isoline::compiler::BoundsMode boundsMode)
{
    auto const base = isoline::execution::testing::configFor(
        architecture, isoline::runtime::ExecutionMode::Deterministic, {});
    auto target = base.target;
    target.abi = abi;
    auto const layout =
        boundsMode == isoline::compiler::BoundsMode::GuardPages ? Layout : isoline::runtime::MemoryLayout {};
    return CompileConfig { target, base.mode, base.spectre, base.limits, boundsMode, layout };
}

/// The code of @p wat compiled for @p config.
[[nodiscard]] CompiledCode compiled(std::string_view wat, CompileConfig const& config)
{
    auto const target = isoline::compiler::machine::createTarget(config.target);
    REQUIRE(target.has_value());
    auto arena = isoline::runtime::CountingArena { uint64_t { 1 } << 32, *std::pmr::new_delete_resource() };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto code = isoline::compiler::Compiler { config, **target, arena, cancellation }.compile(
        *isoline::execution::testing::moduleOf(wat));
    REQUIRE(code.has_value());
    return std::move(*code);
}

/// A hand-made code with one row in every section, its values not those of any compile.
[[nodiscard]] CompiledCode sampleCode()
{
    return CompiledCode {
        .config = configOf(
            Architecture::X64, OperatingSystemAbi::Windows, isoline::compiler::BoundsMode::GuardPages),
        .code = std::vector<std::byte>(64, std::byte { 0xcc }),
        .codeBytes = 64,
        .functionOffsets = { 16 },
        .adapterOffsets = { 48 },
        .trampolineOffset = 32,
        .trapExitOffset = 40,
        .frameCosts = { uint64_t { 1 } << 40 },
        .hostScratchValues = { 3 },
        .adapterAreaBytes = { 24 },
        .dataRanges = { { .offset = 20, .size = 8 } },
        .faultSites = { { .codeOffset = 18,
                          .memory = 1,
                          .trap = isoline::runtime::TrapCode::OutOfBoundsMemoryAccess,
                          .stepCountdown = { .kind =
                                                 isoline::compiler::machine::FaultSiteLocationKind::FrameSlot,
                                             .registerNumber = 5,
                                             .frameDisplacement = -24 } } },
        .frames = { { .functionOffset = 16,
                      .functionBytes = 48,
                      .prologueBytes = 4,
                      .firstRecord = 0,
                      .recordCount = 1,
                      .signing = isoline::compiler::ReturnAddressSigning::KeyBSpModifier } },
        .unwindRecords = { { .function = 0,
                             .prologueOffset = 4,
                             .operation = isoline::compiler::UnwindOperation::SaveFloat,
                             .registerNumber = 8,
                             .size = 16 } },
        .callTargets = { 32 },
        .unwindTableOffset = 56,
        .unwindTableBytes = 8,
        .branchTargets = isoline::compiler::BranchTargetEnforcement::ArmBti,
    };
}

/// One section of a payload, as written: its id and its bytes.
struct Section
{
    uint8_t id = 0;   ///< Its id.
    Bytes bytes = {}; ///< Its bytes.
};

/// The sections of the well-formed @p payload, in order.
[[nodiscard]] std::vector<Section> sectionsOf(std::span<std::byte const> payload)
{
    auto reader = isoline::binary::ByteReader { payload };
    auto const count = reader.readU32();
    REQUIRE(count.has_value());
    auto sections = std::vector<Section> {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, *count))
    {
        auto const id = reader.readByte();
        REQUIRE(id.has_value());
        auto const length = reader.readU32();
        REQUIRE(length.has_value());
        auto const bytes = reader.readBytes(*length);
        REQUIRE(bytes.has_value());
        sections.push_back(
            { .id = std::to_integer<uint8_t>(*id), .bytes = Bytes(bytes->begin(), bytes->end()) });
    }
    REQUIRE(reader.atEnd());
    return sections;
}

/// A payload of @p sections, in their order, stating @p count of them.
[[nodiscard]] Bytes payloadOf(std::span<Section const> sections, std::size_t count)
{
    auto payload = Bytes {};
    isoline::binary::writeUnsigned(payload, count);
    for (auto const& section: sections)
    {
        isoline::binary::writeByte(payload, section.id);
        isoline::binary::writeUnsigned(payload, section.bytes.size());
        isoline::binary::writeBytes(payload, section.bytes);
    }
    return payload;
}

/// A payload of @p sections, in their order, stating their number.
[[nodiscard]] Bytes payloadOf(std::span<Section const> sections)
{
    return payloadOf(sections, sections.size());
}

/// The index into the sections of a payload of the section @p id.
[[nodiscard]] std::size_t indexOf(SectionId id)
{
    return std::size_t { std::to_underlying(id) } - 1;
}

/// @p payload decoded under @p limits for the sample's configuration.
[[nodiscard]] std::expected<isoline::object::DecodedPayload, PayloadError> decoded(
    std::span<std::byte const> payload, PayloadLimits limits = {})
{
    return decodePayload(payload, sampleCode().config, limits);
}

/// The error decoding @p payload under @p limits fails with (Require: it fails).
[[nodiscard]] PayloadError refusalOf(std::span<std::byte const> payload, PayloadLimits limits = {})
{
    auto const result = decoded(payload, limits);
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

/// The sample's sections, with the section @p id's bytes replaced by @p bytes.
[[nodiscard]] Bytes sampleWith(SectionId id, Bytes bytes)
{
    auto sections = sectionsOf(encodePayload(sampleCode(), sampleHash()));
    sections[indexOf(id)].bytes = std::move(bytes);
    return payloadOf(sections);
}

/// The bytes of a row-vector section stating @p count rows over @p zeros zero bytes: its count, then those.
/// Built at its final size, never grown after the count's write (GCC 14 misreads such a fill as
/// out of bounds, -Warray-bounds).
[[nodiscard]] Bytes countOverZeros(uint64_t count, std::size_t zeros)
{
    auto countBytes = Bytes {};
    isoline::binary::writeUnsigned(countBytes, count);
    auto bytes = Bytes(countBytes.size() + zeros, std::byte { 0 });
    std::ranges::copy(countBytes, bytes.begin());
    return bytes;
}

/// The bytes of one row-vector section of a single row: its count, then @p row.
[[nodiscard]] Bytes oneRow(std::initializer_list<uint8_t> row)
{
    auto bytes = Bytes { std::byte { 1 } };
    for (auto const value: row)
        bytes.push_back(std::byte { value });
    return bytes;
}

/// The vector sections, whose bytes start with a row count.
constexpr auto RowSections = std::to_array<SectionId>({
    SectionId::FunctionOffsets,
    SectionId::AdapterOffsets,
    SectionId::FrameCosts,
    SectionId::HostScratchValues,
    SectionId::FaultSites,
    SectionId::Frames,
    SectionId::UnwindRecords,
    SectionId::CallTargets,
    SectionId::AdapterAreaBytes,
    SectionId::DataRanges,
});

} // namespace

TEST_CASE("Payload.roundTripsCompiledSpecModules")
{
    // Every backend's every operating system row, in both bounds modes: what P6 and P7 add to CompiledCode
    // for arm64 and Windows (pointer authentication, landing pads, unwind tables) comes back as written.
    auto sawFaultSites = false;
    auto sawUnwindTable = false;
    auto sawSigning = false;
    for (auto const& [architecture, abi]: Targets)
        for (auto const boundsMode:
             { isoline::compiler::BoundsMode::Explicit, isoline::compiler::BoundsMode::GuardPages })
            for (auto const wat: Modules)
            {
                auto const code = compiled(wat, configOf(architecture, abi, boundsMode));
                auto const result =
                    decodePayload(encodePayload(code, sampleHash()), code.config, PayloadLimits {});
                REQUIRE(result.has_value());
                CHECK(result->code == code);
                CHECK(result->moduleHash == sampleHash());
                sawFaultSites = sawFaultSites || !code.faultSites.empty();
                sawUnwindTable = sawUnwindTable || code.unwindTableBytes != 0;
                sawSigning = sawSigning || std::ranges::any_of(code.frames, [](auto const& frame) {
                                 return frame.signing != isoline::compiler::ReturnAddressSigning::None;
                             });
            }
    CHECK(sawFaultSites);
    CHECK(sawUnwindTable);
    CHECK(sawSigning);

    // A row of every section, each field past one LEB128 byte or signed, comes back as written.
    auto const sample = sampleCode();
    auto const result = decoded(encodePayload(sample, sampleHash()));
    REQUIRE(result.has_value());
    CHECK(result->code == sample);
}

TEST_CASE("Payload.everySectionIsRequired")
{
    auto const sections = sectionsOf(encodePayload(sampleCode(), sampleHash()));
    REQUIRE(sections.size() == PayloadSections.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, sections.size()))
    {
        auto dropped = sections;
        dropped.erase(dropped.begin() + static_cast<std::ptrdiff_t>(index));
        CHECK(refusalOf(payloadOf(dropped)) == PayloadError::MissingSection);
    }
    CHECK(refusalOf(payloadOf(std::span<Section const> {})) == PayloadError::MissingSection);
}

TEST_CASE("Payload.refusesOrderAndDuplicates")
{
    auto const sections = sectionsOf(encodePayload(sampleCode(), sampleHash()));

    auto swapped = sections;
    std::swap(swapped[indexOf(SectionId::FunctionOffsets)], swapped[indexOf(SectionId::AdapterOffsets)]);
    CHECK(refusalOf(payloadOf(swapped)) == PayloadError::SectionOrder);

    auto repeated = sections;
    repeated.insert(repeated.begin() + static_cast<std::ptrdiff_t>(indexOf(SectionId::Frames)),
                    sections[indexOf(SectionId::Frames)]);
    CHECK(refusalOf(payloadOf(repeated)) == PayloadError::SectionOrder);

    for (auto const id: { uint8_t { 0 },
                          uint8_t { 99 },
                          uint8_t { std::to_underlying(isoline::object::LastSectionId) + 1 } })
    {
        auto unknown = sections;
        unknown.back().id = id;
        CHECK(refusalOf(payloadOf(unknown)) == PayloadError::UnknownSection);
    }
}

TEST_CASE("Payload.sectionMustConsumeItsLength")
{
    auto const payload = encodePayload(sampleCode(), sampleHash());
    auto const sections = sectionsOf(payload);

    auto longer = sections;
    longer[indexOf(SectionId::FunctionOffsets)].bytes.push_back(std::byte { 0 });
    CHECK(refusalOf(payloadOf(longer)) == PayloadError::SectionLength);

    auto trailing = payload;
    trailing.push_back(std::byte { 0 });
    CHECK(refusalOf(trailing) == PayloadError::TrailingBytes);

    // A section shorter than its fields, and a payload shorter than a section's length.
    auto shortHash = sections;
    shortHash[indexOf(SectionId::ModuleHash)].bytes.pop_back();
    CHECK(refusalOf(payloadOf(shortHash)) == PayloadError::Truncated);
    auto truncated = payload;
    truncated.pop_back();
    CHECK(refusalOf(truncated) == PayloadError::Truncated);
    CHECK(refusalOf(Bytes {}) == PayloadError::Truncated);

    // A section count with no section id, with an id and no length, and a row section with no count.
    CHECK(refusalOf(Bytes { std::byte { 1 } }) == PayloadError::Truncated);
    CHECK(refusalOf(Bytes { std::byte { 1 }, std::byte { 1 } }) == PayloadError::Truncated);
    CHECK(refusalOf(sampleWith(SectionId::FaultSites, Bytes {})) == PayloadError::Truncated);

    // An overlong LEB128 count, and a u32 field past 32 bits.
    CHECK(refusalOf(Bytes(6, std::byte { 0x80 })) == PayloadError::BadVarint);
    auto wide = Bytes { std::byte { 1 } };
    isoline::binary::writeUnsigned(wide, uint64_t { 1 } << 32);
    CHECK(refusalOf(sampleWith(SectionId::FunctionOffsets, wide)) == PayloadError::BadVarint);
}

TEST_CASE("Payload.refusesLyingCounts")
{
    // A count of 2^32 - 1 rows over 10 bytes: refused before anything is reserved for it, even with no row
    // cap (without the check, the reservation alone is tens of GiB).
    auto const unlimited = PayloadLimits { .maxRowsPerSection = std::numeric_limits<uint32_t>::max() };
    for (auto const id: RowSections)
    {
        auto lying = Bytes {};
        isoline::binary::writeUnsigned(lying, std::numeric_limits<uint32_t>::max());
        lying.resize(lying.size() + 10, std::byte { 0 });
        CHECK(refusalOf(sampleWith(id, lying), unlimited) == PayloadError::CountExceedsBytes);
    }

    // The caps: rows past maxRowsPerSection, and a payload past maxPayloadBytes.
    auto const payload = encodePayload(sampleCode(), sampleHash());
    CHECK(refusalOf(payload, PayloadLimits { .maxRowsPerSection = 0 }) == PayloadError::LimitExceeded);
    CHECK(refusalOf(payload, PayloadLimits { .maxPayloadBytes = payload.size() - 1 })
          == PayloadError::LimitExceeded);
    CHECK(decoded(payload, PayloadLimits { .maxPayloadBytes = payload.size(), .maxRowsPerSection = 1 })
              .has_value());
}

TEST_CASE("Payload.refusesBadEnumerators")
{
    constexpr auto TrapLast = std::to_underlying(isoline::runtime::LastTrapCode);
    constexpr auto KindLast = std::to_underlying(isoline::compiler::machine::LastFaultSiteLocationKind);
    constexpr auto OperationLast = std::to_underlying(isoline::compiler::LastUnwindOperation);
    constexpr auto SigningLast = std::to_underlying(isoline::compiler::LastReturnAddressSigning);
    constexpr auto TargetsLast = std::to_underlying(isoline::compiler::LastBranchTargetEnforcement);
    constexpr auto TrapPast = uint8_t { TrapLast + 1 };
    constexpr auto KindPast = uint8_t { KindLast + 1 };
    constexpr auto OperationPast = uint8_t { OperationLast + 1 };
    constexpr auto SigningPast = uint8_t { SigningLast + 1 };
    constexpr auto TargetsPast = uint8_t { TargetsLast + 1 };

    // A fault site: codeOffset, memory, trap, location kind, register, displacement.
    CHECK(
        decoded(sampleWith(SectionId::FaultSites, oneRow({ 16, 0, TrapLast, KindLast, 0, 0 }))).has_value());
    CHECK(refusalOf(sampleWith(SectionId::FaultSites, oneRow({ 16, 0, TrapPast, 0, 0, 0 })))
          == PayloadError::BadEnumerator);
    CHECK(refusalOf(sampleWith(SectionId::FaultSites, oneRow({ 16, 0, 0, KindPast, 0, 0 })))
          == PayloadError::BadEnumerator);

    // An unwind record: frame, prologue offset, operation, register, size.
    CHECK(decoded(sampleWith(SectionId::UnwindRecords, oneRow({ 0, 4, OperationLast, 0, 0 }))).has_value());
    CHECK(refusalOf(sampleWith(SectionId::UnwindRecords, oneRow({ 0, 4, OperationPast, 0, 0 })))
          == PayloadError::BadEnumerator);

    // A frame: offset, bytes, prologue, first record, record count, signing.
    CHECK(decoded(sampleWith(SectionId::Frames, oneRow({ 16, 48, 4, 0, 1, SigningLast }))).has_value());
    CHECK(refusalOf(sampleWith(SectionId::Frames, oneRow({ 16, 48, 4, 0, 1, SigningPast })))
          == PayloadError::BadEnumerator);

    CHECK(decoded(sampleWith(SectionId::BranchTargets, Bytes { std::byte { TargetsLast } })).has_value());
    CHECK(refusalOf(sampleWith(SectionId::BranchTargets, Bytes { std::byte { TargetsPast } }))
          == PayloadError::BadEnumerator);
}

TEST_CASE("Payload.refusesCountsBeyondWholeRows")
{
    // A count of 10 over 10 bytes left: one byte per row would fit it, but a row of several fields takes
    // several bytes, so such a section is refused as a lying count rather than being read until its bytes
    // run out. Rows of a single field do fit, and are read.
    auto refused = std::size_t { 0 };
    for (auto const id: RowSections)
    {
        auto bytes = Bytes {};
        isoline::binary::writeUnsigned(bytes, 10);
        bytes.resize(bytes.size() + 10, std::byte { 0 });
        auto const result = decoded(sampleWith(id, bytes), PayloadLimits {});
        if (result.has_value())
            continue;
        CHECK(result.error() == PayloadError::CountExceedsBytes);
        ++refused;
    }
    CHECK(refused > 0);
}

TEST_CASE("Payload.isDeterministic")
{
    auto const sample = sampleCode();
    auto const payload = encodePayload(sample, sampleHash());
    CHECK(encodePayload(sample, sampleHash()) == payload);
    auto const sections = sectionsOf(payload);
    REQUIRE(sections.size() == PayloadSections.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, sections.size()))
        CHECK(sections[index].id == std::to_underlying(PayloadSections[index].id));
}

TEST_CASE("Payload.namesEveryError")
{
    for (auto const& row: isoline::object::PayloadErrorTable)
        CHECK(isoline::object::toString(row.error) == row.name);
    CHECK(isoline::object::toString(PayloadError::CountExceedsBytes) == "CountExceedsBytes");
}
