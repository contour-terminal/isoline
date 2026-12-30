// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/ByteReader.hpp>
#include <isoline/binary/ByteWriter.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cache/Digest.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/WideValues.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/object/Sections.hpp>
#include <isoline/object/testing/CompiledSamples.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/testing/ContextSlotSample.hpp>

using isoline::binary::Bytes;
using isoline::cache::Digest;
using isoline::compiler::CompiledCode;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::object::decodePayload;
using isoline::object::encodePayload;
using isoline::object::PayloadError;
using isoline::object::PayloadLimits;
using isoline::object::PayloadSections;
using isoline::object::SectionId;
using isoline::object::testing::compiled;
using isoline::object::testing::configOf;

namespace
{

/// A module hash no module has: its bytes count up.
[[nodiscard]] Digest sampleHash()
{
    auto hash = Digest {};
    for (auto const index: std::views::iota(std::size_t { 0 }, hash.size()))
        hash[index] = static_cast<std::byte>(index + 1);
    return hash;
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
        .tailCodeOffsets = { 24 },
        .typedEntryOffsets = { 96 },
        .hostAdapterOffsets = {},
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
                      .signing = isoline::compiler::ReturnAddressSigning::KeyBSpModifier,
                      .spillOffset = -40,
                      .spillBytes = 24 } },
        .unwindRecords = { { .function = 0,
                             .prologueOffset = 4,
                             .operation = isoline::compiler::UnwindOperation::SaveFloat,
                             .registerNumber = 8,
                             .size = 16 } },
        .callTargets = { 32 },
        .unwindTableOffset = 56,
        .unwindTableBytes = 8,
        .branchTargets = isoline::compiler::BranchTargetEnforcement::ArmBti,
        .exceptionSites = { { .returnOffset = 24,
                              .codeIndex = 0,
                              .labelDepth = 300,
                              .innermostHandler = 0,
                              .firstLandingPad = 0,
                              .landingPadCount = 0,
                              .stackMap = 0,
                              .kind = isoline::compiler::SiteKind::Discarded } },
        .handlers = { { .labelDepth = 2,
                        .parent = isoline::compiler::NoHandler,
                        .clausesBegin = 0,
                        .clausesCount = 1 } },
        .catches = { { .kind = isoline::binary::CatchKind::CatchAllRef, .tag = 200 } },
        .landingPads = { 28 },
        .stackMaps = { { .codeOffset = 24, .firstSlot = 0, .slotCount = 1, .opaqueCount = 1'000 } },
        .stackMapSlots = { -32 },
        .wideValues = isoline::compiler::machine::WideValues::Yes,
        .contextReload = isoline::compiler::machine::ContextReload::AfterEveryCall,
        .contextSlots = { { .function = 300,
                            .access = { .direction = isoline::runtime::ContextSlotDirection::Set,
                                        .width = isoline::runtime::ContextSlotWidth::Bits64,
                                        .slot = 1 } } },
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

/// A vector section, whose bytes start with a row count, and the fewest bytes one of its rows takes.
struct RowSection
{
    SectionId id {};                 ///< The section.
    std::size_t minimumRowBytes = 0; ///< Its rows' MinimumRowBytes.
};

/// The row section @p id, of CompiledCode's vector @p Member.
template <auto Member>
[[nodiscard]] constexpr RowSection rowSection(SectionId id)
{
    using Row = isoline::object::detail::RowOf<Member>;
    return RowSection { .id = id, .minimumRowBytes = isoline::object::detail::MinimumRowBytes<Row> };
}

/// The vector sections.
constexpr auto RowSections = std::to_array<RowSection>({
    rowSection<&CompiledCode::functionOffsets>(SectionId::FunctionOffsets),
    rowSection<&CompiledCode::adapterOffsets>(SectionId::AdapterOffsets),
    rowSection<&CompiledCode::frameCosts>(SectionId::FrameCosts),
    rowSection<&CompiledCode::hostScratchValues>(SectionId::HostScratchValues),
    rowSection<&CompiledCode::faultSites>(SectionId::FaultSites),
    rowSection<&CompiledCode::frames>(SectionId::Frames),
    rowSection<&CompiledCode::unwindRecords>(SectionId::UnwindRecords),
    rowSection<&CompiledCode::callTargets>(SectionId::CallTargets),
    rowSection<&CompiledCode::adapterAreaBytes>(SectionId::AdapterAreaBytes),
    rowSection<&CompiledCode::dataRanges>(SectionId::DataRanges),
    rowSection<&CompiledCode::exceptionSites>(SectionId::ExceptionSites),
    rowSection<&CompiledCode::handlers>(SectionId::Handlers),
    rowSection<&CompiledCode::catches>(SectionId::Catches),
    rowSection<&CompiledCode::landingPads>(SectionId::LandingPads),
    rowSection<&CompiledCode::stackMaps>(SectionId::StackMaps),
    rowSection<&CompiledCode::stackMapSlots>(SectionId::StackMapSlots),
    rowSection<&CompiledCode::tailCodeOffsets>(SectionId::TailCodeOffsets),
    rowSection<&CompiledCode::typedEntryOffsets>(SectionId::TypedEntryOffsets),
    rowSection<&CompiledCode::contextSlots>(SectionId::ContextSlots),
});

/// The sample with one row in every vector section, each field at its widest encoding: every integer at its
/// extreme, so that a row takes more bytes than its MinimumRowBytes and can be cut short after each field.
[[nodiscard]] CompiledCode widestCode()
{
    constexpr auto U32 = std::numeric_limits<uint32_t>::max();
    constexpr auto U64 = std::numeric_limits<uint64_t>::max();
    auto code = sampleCode();
    code.functionOffsets = { U32 };
    code.adapterOffsets = { U32 };
    code.frameCosts = { U64 };
    code.tailCodeOffsets = { U32 };
    code.typedEntryOffsets = { U32 };
    code.hostScratchValues = { U32 };
    code.adapterAreaBytes = { U64 };
    code.dataRanges = { { .offset = U32, .size = U32 } };
    code.faultSites = { { .codeOffset = U32,
                          .memory = U32,
                          .trap = isoline::runtime::TrapCode::OutOfBoundsMemoryAccess,
                          .stepCountdown = { .kind =
                                                 isoline::compiler::machine::FaultSiteLocationKind::FrameSlot,
                                             .registerNumber = 0xff,
                                             .frameDisplacement = std::numeric_limits<int32_t>::min() } } };
    code.frames = { { .functionOffset = U32,
                      .functionBytes = U32,
                      .prologueBytes = U32,
                      .firstRecord = U32,
                      .recordCount = U32,
                      .signing = isoline::compiler::ReturnAddressSigning::None,
                      .spillOffset = std::numeric_limits<int32_t>::min(),
                      .spillBytes = U32 } };
    code.unwindRecords = { { .function = U32,
                             .prologueOffset = 0xff,
                             .operation = isoline::compiler::UnwindOperation::PushNonvolatile,
                             .registerNumber = 0xff,
                             .size = U32 } };
    code.callTargets = { U32 };
    code.exceptionSites = { { .returnOffset = U32,
                              .codeIndex = U32,
                              .labelDepth = U32,
                              .innermostHandler = U32,
                              .firstLandingPad = U32,
                              .landingPadCount = U32,
                              .stackMap = U32,
                              .kind = isoline::compiler::SiteKind::Call } };
    code.handlers = { { .labelDepth = U32, .parent = U32, .clausesBegin = U32, .clausesCount = U32 } };
    code.catches = { { .kind = isoline::binary::CatchKind::Catch, .tag = U32 } };
    code.landingPads = { U32 };
    code.stackMaps = { { .codeOffset = U32, .firstSlot = U32, .slotCount = U32, .opaqueCount = U32 } };
    code.stackMapSlots = { std::numeric_limits<int32_t>::min() };
    code.contextSlots = { { .function = U32,
                            .access = { .direction = isoline::runtime::ContextSlotDirection::Get,
                                        .width = isoline::runtime::ContextSlotWidth::Bits32,
                                        .slot = 0xff } } };
    return code;
}

} // namespace

TEST_CASE("Payload.roundTripsCompiledSpecModules")
{
    // Every backend's every operating system row, in both bounds modes: what P6 and P7 add to CompiledCode
    // for arm64 and Windows (pointer authentication, landing pads, unwind tables) comes back as written.
    // Each row a compile produces is seen at least once, so that the round trip is not of empty sections.
    auto sawFaultSites = false;
    auto sawUnwindTable = false;
    auto sawSigning = false;
    auto sawCallTargets = false;
    auto sawDataRanges = false;
    auto sawHostScratch = false;
    auto sawAdapterAreas = false;
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
        for (auto const boundsMode: isoline::object::testing::BoundsModes)
            for (auto const wat: isoline::object::testing::Modules)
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
                sawCallTargets = sawCallTargets || !code.callTargets.empty();
                sawDataRanges = sawDataRanges || !code.dataRanges.empty();
                sawHostScratch = sawHostScratch || !code.hostScratchValues.empty();
                sawAdapterAreas = sawAdapterAreas || !code.adapterAreaBytes.empty();
            }
    CHECK(sawFaultSites);
    CHECK(sawUnwindTable);
    CHECK(sawSigning);
    CHECK(sawCallTargets);
    CHECK(sawDataRanges);
    CHECK(sawHostScratch);
    CHECK(sawAdapterAreas);

    // A row of every section, each field past one LEB128 byte or signed, comes back as written.
    auto const sample = sampleCode();
    auto const result = decoded(encodePayload(sample, sampleHash()));
    REQUIRE(result.has_value());
    CHECK(result->code == sample);
}

TEST_CASE("Payload.contextSlotsRoundTrip")
{
    // Every access, and the code a compile makes for a list, on every target.
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    auto code = sampleCode();
    code.contextSlots.clear();
    for (auto const direction: { Get, Set })
        for (auto const width: { Bits32, Bits64 })
            for (auto const slot: { uint8_t { 0 }, uint8_t { 1 } })
                code.contextSlots.push_back(
                    { .function = static_cast<uint32_t>(100 * code.contextSlots.size()),
                      .access = { .direction = direction, .width = width, .slot = slot } });
    auto const result = decoded(encodePayload(code, sampleHash()));
    REQUIRE(result.has_value());
    CHECK(result->code == code);

    auto const module = isoline::execution::testing::moduleOf(isoline::runtime::testing::ContextSlotModule);
    auto const& list = isoline::runtime::testing::ContextSlotModuleList;
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
    {
        auto const listed =
            compiled(*module, configOf(architecture, abi, isoline::compiler::BoundsMode::Explicit), list);
        REQUIRE(std::ranges::equal(listed.contextSlots, list));
        auto const again =
            decodePayload(encodePayload(listed, sampleHash()), listed.config, PayloadLimits {});
        REQUIRE(again.has_value());
        CHECK(again->code == listed);
    }

    // A direction or a width that is no enumerator, and more imports than the bytes hold.
    CHECK(refusalOf(sampleWith(SectionId::ContextSlots, oneRow({ 0, 2, 0, 0 })))
          == PayloadError::BadEnumerator);
    CHECK(refusalOf(sampleWith(SectionId::ContextSlots, oneRow({ 0, 0, 2, 0 })))
          == PayloadError::BadEnumerator);
    CHECK(refusalOf(sampleWith(SectionId::ContextSlots, countOverZeros(1'000'000, 8)))
          == PayloadError::CountExceedsBytes);
}

TEST_CASE("Payload.wideValuesAndContextReloadRoundTrip")
{
    // P5b Decision D19: the two per-module bits of P5b-a come back from the payload as written, each of the
    // four combinations of them: whether the module's frames take the wide rate (D5) and whether it reloads
    // its context after every call (D6, D7).
    using isoline::compiler::machine::ContextReload;
    using isoline::compiler::machine::WideValues;
    for (auto const wideValues: { WideValues::No, WideValues::Yes })
        for (auto const contextReload: { ContextReload::None, ContextReload::AfterEveryCall })
        {
            CAPTURE(std::to_underlying(wideValues), std::to_underlying(contextReload));
            auto code = sampleCode();
            code.wideValues = wideValues;
            code.contextReload = contextReload;
            auto const result = decoded(encodePayload(code, sampleHash()));
            REQUIRE(result.has_value());
            CHECK(result->code.wideValues == wideValues);
            CHECK(result->code.contextReload == contextReload);
            CHECK(result->code == code);
        }

    // And as P5b-a's compiles make them, on every target: a cross-instance tail call reloads its context, a
    // module without one does not, and wide arithmetic, whose 128-bit values are pairs of i64 halves, keeps
    // the narrow rate, which only a v128 takes.
    struct Row
    {
        std::string_view wat;        ///< The module.
        WideValues wideValues;       ///< What its compile records.
        ContextReload contextReload; ///< Likewise.
    };
    auto const rows = std::to_array<Row>({
        { .wat = "(module (func (export \"f\") (param i64 i64 i64 i64) (result i64 i64)"
                 " (i64.add128 (local.get 0) (local.get 1) (local.get 2) (local.get 3))))",
          .wideValues = WideValues::No,
          .contextReload = ContextReload::None },
        { .wat = "(module (type $t (func (param i32) (result i32)))"
                 " (import \"theirs\" \"f\" (func $theirs (type $t)))"
                 " (func (export \"f\") (param i32) (result i32) (return_call $theirs (local.get 0))))",
          .wideValues = WideValues::No,
          .contextReload = ContextReload::AfterEveryCall },
        { .wat = "(module (type $t (func (param i32) (result i32))) (func $f (type $t) (local.get 0))"
                 " (func (export \"f\") (param i32) (result i32) (return_call $f (local.get 0))))",
          .wideValues = WideValues::No,
          .contextReload = ContextReload::None },
    });
    for (auto const& [architecture, abi]: isoline::object::testing::Targets)
        for (auto const& row: rows)
        {
            CAPTURE(std::to_underlying(architecture), std::to_underlying(abi), row.wat);
            auto const code =
                compiled(row.wat, configOf(architecture, abi, isoline::compiler::BoundsMode::Explicit));
            REQUIRE(code.wideValues == row.wideValues);
            REQUIRE(code.contextReload == row.contextReload);
            auto const result =
                decodePayload(encodePayload(code, sampleHash()), code.config, PayloadLimits {});
            REQUIRE(result.has_value());
            CHECK(result->code.contextReload == row.contextReload);
            CHECK(result->code == code);
        }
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
    for (auto const& section: RowSections)
    {
        CHECK(refusalOf(sampleWith(section.id, countOverZeros(std::numeric_limits<uint32_t>::max(), 10)),
                        unlimited)
              == PayloadError::CountExceedsBytes);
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
    constexpr auto SiteKindLast = std::to_underlying(isoline::compiler::LastSiteKind);
    constexpr auto CatchKindLast = std::to_underlying(isoline::binary::LastCatchKind);
    constexpr auto TrapPast = uint8_t { TrapLast + 1 };
    constexpr auto KindPast = uint8_t { KindLast + 1 };
    constexpr auto OperationPast = uint8_t { OperationLast + 1 };
    constexpr auto SigningPast = uint8_t { SigningLast + 1 };
    constexpr auto TargetsPast = uint8_t { TargetsLast + 1 };
    constexpr auto SiteKindPast = uint8_t { SiteKindLast + 1 };
    constexpr auto CatchKindPast = uint8_t { CatchKindLast + 1 };
    constexpr auto WideLast = std::to_underlying(isoline::compiler::machine::LastWideValues);
    constexpr auto WidePast = uint8_t { WideLast + 1 };
    constexpr auto ReloadLast = std::to_underlying(isoline::compiler::machine::LastContextReload);
    constexpr auto ReloadPast = uint8_t { ReloadLast + 1 };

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

    // A frame: offset, bytes, prologue, first record, record count, signing, spill offset, spill bytes.
    CHECK(decoded(sampleWith(SectionId::Frames, oneRow({ 16, 48, 4, 0, 1, SigningLast, 0, 0 }))).has_value());
    CHECK(refusalOf(sampleWith(SectionId::Frames, oneRow({ 16, 48, 4, 0, 1, SigningPast, 0, 0 })))
          == PayloadError::BadEnumerator);

    // An exception site: return offset, code index, label depth, handler, landing pad, its pad count, stack
    // map, kind.
    CHECK(decoded(sampleWith(SectionId::ExceptionSites, oneRow({ 24, 0, 0, 0, 0, 0, 0, SiteKindLast })))
              .has_value());
    CHECK(refusalOf(sampleWith(SectionId::ExceptionSites, oneRow({ 24, 0, 0, 0, 0, 0, 0, SiteKindPast })))
          == PayloadError::BadEnumerator);

    // A catch clause: kind, tag.
    CHECK(decoded(sampleWith(SectionId::Catches, oneRow({ CatchKindLast, 0 }))).has_value());
    CHECK(refusalOf(sampleWith(SectionId::Catches, oneRow({ CatchKindPast, 0 })))
          == PayloadError::BadEnumerator);

    CHECK(decoded(sampleWith(SectionId::BranchTargets, Bytes { std::byte { TargetsLast } })).has_value());
    CHECK(refusalOf(sampleWith(SectionId::BranchTargets, Bytes { std::byte { TargetsPast } }))
          == PayloadError::BadEnumerator);

    CHECK(decoded(sampleWith(SectionId::WideValues, Bytes { std::byte { WideLast } })).has_value());
    CHECK(refusalOf(sampleWith(SectionId::WideValues, Bytes { std::byte { WidePast } }))
          == PayloadError::BadEnumerator);

    CHECK(decoded(sampleWith(SectionId::ContextReload, Bytes { std::byte { ReloadLast } })).has_value());
    CHECK(refusalOf(sampleWith(SectionId::ContextReload, Bytes { std::byte { ReloadPast } }))
          == PayloadError::BadEnumerator);
}

TEST_CASE("Payload.refusesCountsBeyondWholeRows")
{
    // A count of 10 over 10 bytes left: one byte per row would fit it, but a row of several fields takes
    // several bytes, so such a section is refused as a lying count rather than being read until its bytes
    // run out. Rows of a single field do fit, and are read.
    for (auto const& [id, minimumRowBytes]: RowSections)
    {
        INFO("section " << std::to_underlying(id));
        auto const result = decoded(sampleWith(id, countOverZeros(10, 10)), PayloadLimits {});
        if (minimumRowBytes > 1)
        {
            REQUIRE_FALSE(result.has_value());
            CHECK(result.error() == PayloadError::CountExceedsBytes);
        }
        else
            CHECK(result.has_value());
    }
}

TEST_CASE("Payload.refusesRowsCutShort")
{
    // One row whose count fits its bytes (each field at its widest takes more than one), cut short after
    // every byte of it: the field it ends inside is truncated, whichever field that is.
    auto const sections = sectionsOf(encodePayload(widestCode(), sampleHash()));
    for (auto const& [id, minimumRowBytes]: RowSections)
    {
        auto const& whole = sections[indexOf(id)].bytes;
        REQUIRE(whole.size() > 1 + minimumRowBytes);
        CHECK(decoded(sampleWith(id, whole)).has_value());
        for (auto const length: std::views::iota(1 + minimumRowBytes, whole.size()))
        {
            INFO("section " << std::to_underlying(id) << ", " << length << " of " << whole.size()
                            << " bytes");
            CHECK(refusalOf(sampleWith(
                      id, Bytes(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(length))))
                  == PayloadError::Truncated);
        }
    }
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
