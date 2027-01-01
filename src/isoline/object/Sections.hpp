// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <isoline/binary/ByteReader.hpp>
#include <isoline/binary/ByteWriter.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/cache/Digest.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/IndirectTargets.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FaultSiteLocation.hpp>
#include <isoline/compiler/machine/WideValues.hpp>
#include <isoline/object/PayloadError.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::object
{

/// The caps a payload is decoded under, on top of every count being checked against the bytes left.
struct PayloadLimits
{
    uint64_t maxPayloadBytes = uint64_t { 256 } << 20; ///< The largest payload decoded, in bytes.
    uint32_t maxRowsPerSection = 4'000'000;            ///< The most rows one section may hold.
};

/// A section of a payload, by its id: the u8 each section starts with. Ids ascend in a payload, each present
/// exactly once (PayloadSections).
enum class SectionId : uint8_t
{
    Reserved = 0,       ///< Never on the wire and in no row of PayloadSections: id 0 names no section.
    ModuleHash,         ///< The SHA-256 of the core module the code was compiled from.
    Code,               ///< The code's bytes (CompiledCode::code; its size is CompiledCode::codeBytes).
    FunctionOffsets,    ///< CompiledCode::functionOffsets.
    AdapterOffsets,     ///< CompiledCode::adapterOffsets.
    Trampoline,         ///< CompiledCode::trampolineOffset, then CompiledCode::trapExitOffset.
    FrameCosts,         ///< CompiledCode::frameCosts.
    HostScratchValues,  ///< CompiledCode::hostScratchValues.
    FaultSites,         ///< CompiledCode::faultSites.
    Frames,             ///< CompiledCode::frames.
    UnwindRecords,      ///< CompiledCode::unwindRecords.
    UnwindTable,        ///< CompiledCode::unwindTableOffset, then CompiledCode::unwindTableBytes.
    CallTargets,        ///< CompiledCode::callTargets.
    AdapterAreaBytes,   ///< CompiledCode::adapterAreaBytes.
    DataRanges,         ///< CompiledCode::dataRanges.
    BranchTargets,      ///< CompiledCode::branchTargets.
    ExceptionSites,     ///< CompiledCode::exceptionSites.
    Handlers,           ///< CompiledCode::handlers.
    Catches,            ///< CompiledCode::catches.
    LandingPads,        ///< CompiledCode::landingPads.
    StackMaps,          ///< CompiledCode::stackMaps.
    StackMapSlots,      ///< CompiledCode::stackMapSlots.
    WideValues,         ///< CompiledCode::wideValues.
    ContextReload,      ///< CompiledCode::contextReload.
    ConstantPool,       ///< CompiledCode::constantPoolOffset, then CompiledCode::constantPoolBytes.
    TailCodeOffsets,    ///< CompiledCode::tailCodeOffsets.
    TypedEntryOffsets,  ///< CompiledCode::typedEntryOffsets.
    HostAdapterOffsets, ///< CompiledCode::hostAdapterOffsets.
    ContextSlots,       ///< CompiledCode::contextSlots.
};

/// The last SectionId enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSectionId = SectionId::ContextSlots;

/// Appends one section's bytes (without its id and length) for @p code compiled from the module @p moduleHash
/// names.
using SectionEncoder = void (*)(compiler::CompiledCode const& code,
                                cache::Digest const& moduleHash,
                                binary::Bytes& out);

/// Decodes one section's bytes, all of @p reader's, into @p code or @p moduleHash, under @p limits.
using SectionDecoder = std::expected<void, PayloadError> (*)(binary::ByteReader& reader,
                                                             PayloadLimits const& limits,
                                                             compiler::CompiledCode& code,
                                                             cache::Digest& moduleHash);

/// One row of PayloadSections: a section and how its bytes are written and read.
struct SectionRow
{
    SectionId id;          ///< The section; equal to its row's index plus one.
    std::string_view name; ///< Its name, as the enumerator spells it.
    SectionEncoder encode; ///< Writes its bytes.
    SectionDecoder decode; ///< Reads its bytes.
};

namespace detail
{
    /// A decoded value, or why it is none.
    template <typename T>
    using Decoded = std::expected<T, PayloadError>;

    /// The payload error a field's decode error is: the end of the bytes, or a malformed LEB128.
    [[nodiscard]] constexpr PayloadError payloadErrorOf(binary::DecodeError const& error) noexcept
    {
        return error.code == binary::DecodeErrorCode::UnexpectedEnd ? PayloadError::Truncated
                                                                    : PayloadError::BadVarint;
    }

    /// The last enumerator of each enumeration a row holds, which its decode is range-checked against.
    template <typename Enum>
    inline constexpr auto LastEnumeratorOf = nullptr;
    template <>
    inline constexpr auto LastEnumeratorOf<runtime::TrapCode> = runtime::LastTrapCode;
    template <>
    inline constexpr auto LastEnumeratorOf<compiler::machine::FaultSiteLocationKind> =
        compiler::machine::LastFaultSiteLocationKind;
    template <>
    inline constexpr auto LastEnumeratorOf<compiler::UnwindOperation> = compiler::LastUnwindOperation;
    template <>
    inline constexpr auto LastEnumeratorOf<compiler::ReturnAddressSigning> =
        compiler::LastReturnAddressSigning;
    template <>
    inline constexpr auto LastEnumeratorOf<compiler::BranchTargetEnforcement> =
        compiler::LastBranchTargetEnforcement;
    template <>
    inline constexpr auto LastEnumeratorOf<compiler::SiteKind> = compiler::LastSiteKind;
    template <>
    inline constexpr auto LastEnumeratorOf<binary::CatchKind> = binary::LastCatchKind;
    template <>
    inline constexpr auto LastEnumeratorOf<compiler::machine::WideValues> = compiler::machine::LastWideValues;
    template <>
    inline constexpr auto LastEnumeratorOf<compiler::machine::ContextReload> =
        compiler::machine::LastContextReload;
    template <>
    inline constexpr auto LastEnumeratorOf<runtime::ContextSlotDirection> = runtime::LastContextSlotDirection;
    template <>
    inline constexpr auto LastEnumeratorOf<runtime::ContextSlotWidth> = runtime::LastContextSlotWidth;

    /// An enumeration a field may hold: one whose last enumerator is listed above.
    template <typename Enum>
    concept CheckedEnumeration =
        std::is_enum_v<Enum> && std::same_as<decltype(LastEnumeratorOf<Enum>), Enum const>;

    // One overload per field type: an unsigned integer as LEB128, a byte as itself, a signed integer as
    // signed LEB128, an enumerator as its u8, range-checked on decode.

    inline void writeField(binary::Bytes& out, uint32_t value)
    {
        binary::writeUnsigned(out, value);
    }

    inline void writeField(binary::Bytes& out, uint64_t value)
    {
        binary::writeUnsigned(out, value);
    }

    inline void writeField(binary::Bytes& out, uint8_t value)
    {
        binary::writeByte(out, value);
    }

    inline void writeField(binary::Bytes& out, int32_t value)
    {
        binary::writeSigned(out, value);
    }

    template <CheckedEnumeration Enum>
    void writeField(binary::Bytes& out, Enum value)
    {
        binary::writeByte(out, std::to_underlying(value));
    }

    [[nodiscard]] inline Decoded<void> readField(binary::ByteReader& reader, uint32_t& field)
    {
        return reader.readU32()
            .transform([&](uint32_t value) { field = value; })
            .transform_error(payloadErrorOf);
    }

    [[nodiscard]] inline Decoded<void> readField(binary::ByteReader& reader, uint64_t& field)
    {
        return reader.readU64()
            .transform([&](uint64_t value) { field = value; })
            .transform_error(payloadErrorOf);
    }

    [[nodiscard]] inline Decoded<void> readField(binary::ByteReader& reader, uint8_t& field)
    {
        return reader.readByte()
            .transform([&](std::byte value) { field = std::to_integer<uint8_t>(value); })
            .transform_error(payloadErrorOf);
    }

    [[nodiscard]] inline Decoded<void> readField(binary::ByteReader& reader, int32_t& field)
    {
        return reader.readS32()
            .transform([&](int32_t value) { field = value; })
            .transform_error(payloadErrorOf);
    }

    template <CheckedEnumeration Enum>
    [[nodiscard]] Decoded<void> readField(binary::ByteReader& reader, Enum& field)
    {
        auto value = uint8_t { 0 };
        return readField(reader, value).and_then([&]() -> Decoded<void> {
            if (value > std::to_underlying(LastEnumeratorOf<Enum>))
                return std::unexpected { PayloadError::BadEnumerator };
            field = static_cast<Enum>(value);
            return {};
        });
    }

    /// Reads no field.
    /// @return Success.
    [[nodiscard]] inline Decoded<void> readFields(binary::ByteReader& /*reader*/)
    {
        return {};
    }

    /// Reads @p first and then @p rest in order, stopping at the first that fails.
    template <typename First, typename... Rest>
    [[nodiscard]] Decoded<void> readFields(binary::ByteReader& reader, First& first, Rest&... rest)
    {
        return readField(reader, first).and_then([&]() { return readFields(reader, rest...); });
    }

    // Each row type's fields, in the order they are written. Each binds the row with every member named, so
    // that a member added to the row fails to compile here until it is written (D2).

    template <typename Value>
        requires std::same_as<std::remove_const_t<Value>, uint32_t>
                 || std::same_as<std::remove_const_t<Value>, uint64_t>
                 || std::same_as<std::remove_const_t<Value>, int32_t>
    [[nodiscard]] constexpr auto fieldsOf(Value& value) noexcept
    {
        return std::tie(value);
    }

    template <typename Range>
        requires std::same_as<std::remove_const_t<Range>, compiler::CodeRange>
    [[nodiscard]] constexpr auto fieldsOf(Range& range) noexcept
    {
        auto& [offset, size] = range;
        return std::tie(offset, size);
    }

    template <typename Site>
        requires std::same_as<std::remove_const_t<Site>, compiler::FaultSite>
    [[nodiscard]] constexpr auto fieldsOf(Site& site) noexcept
    {
        auto& [codeOffset, memory, trap, stepCountdown] = site;
        auto& [kind, registerNumber, frameDisplacement] = stepCountdown;
        return std::tie(codeOffset, memory, trap, kind, registerNumber, frameDisplacement);
    }

    template <typename Frame>
        requires std::same_as<std::remove_const_t<Frame>, compiler::FrameDescription>
    [[nodiscard]] constexpr auto fieldsOf(Frame& frame) noexcept
    {
        auto& [functionOffset,
               functionBytes,
               prologueBytes,
               firstRecord,
               recordCount,
               signing,
               spillOffset,
               spillBytes] = frame;
        return std::tie(functionOffset,
                        functionBytes,
                        prologueBytes,
                        firstRecord,
                        recordCount,
                        signing,
                        spillOffset,
                        spillBytes);
    }

    template <typename Record>
        requires std::same_as<std::remove_const_t<Record>, compiler::UnwindRecord>
    [[nodiscard]] constexpr auto fieldsOf(Record& record) noexcept
    {
        auto& [function, prologueOffset, operation, registerNumber, size] = record;
        return std::tie(function, prologueOffset, operation, registerNumber, size);
    }

    template <typename Site>
        requires std::same_as<std::remove_const_t<Site>, compiler::ExceptionSite>
    [[nodiscard]] constexpr auto fieldsOf(Site& site) noexcept
    {
        auto& [returnOffset,
               codeIndex,
               labelDepth,
               innermostHandler,
               firstLandingPad,
               landingPadCount,
               stackMap,
               kind] = site;
        return std::tie(returnOffset,
                        codeIndex,
                        labelDepth,
                        innermostHandler,
                        firstLandingPad,
                        landingPadCount,
                        stackMap,
                        kind);
    }

    template <typename Handler>
        requires std::same_as<std::remove_const_t<Handler>, compiler::HandlerRecord>
    [[nodiscard]] constexpr auto fieldsOf(Handler& handler) noexcept
    {
        auto& [labelDepth, parent, clausesBegin, clausesCount] = handler;
        return std::tie(labelDepth, parent, clausesBegin, clausesCount);
    }

    template <typename Clause>
        requires std::same_as<std::remove_const_t<Clause>, compiler::CatchRecord>
    [[nodiscard]] constexpr auto fieldsOf(Clause& clause) noexcept
    {
        auto& [kind, tag] = clause;
        return std::tie(kind, tag);
    }

    template <typename Entry>
        requires std::same_as<std::remove_const_t<Entry>, compiler::StackMapEntry>
    [[nodiscard]] constexpr auto fieldsOf(Entry& entry) noexcept
    {
        auto& [codeOffset, firstSlot, slotCount, opaqueCount] = entry;
        return std::tie(codeOffset, firstSlot, slotCount, opaqueCount);
    }

    template <typename Import>
        requires std::same_as<std::remove_const_t<Import>, runtime::ContextSlotImport>
    [[nodiscard]] constexpr auto fieldsOf(Import& import) noexcept
    {
        auto& [function, access] = import;
        auto& [direction, width, slot] = access;
        return std::tie(function, direction, width, slot);
    }

    /// The fewest bytes a row of @p Row takes: one per field, as no field encodes in fewer.
    template <typename Row>
    inline constexpr auto MinimumRowBytes = std::tuple_size_v<decltype(fieldsOf(std::declval<Row&>()))>;

    /// The rows of CompiledCode's vector @p Member.
    template <auto Member>
    using RowOf =
        std::remove_cvref_t<decltype(std::declval<compiler::CompiledCode const&>().*Member)>::value_type;

    /// Writes the vector @p Member: its row count, then each row's fields.
    template <auto Member>
    void writeRows(compiler::CompiledCode const& code,
                   cache::Digest const& /*moduleHash*/,
                   binary::Bytes& out)
    {
        auto const& rows = code.*Member;
        binary::writeUnsigned(out, rows.size());
        for (auto const& row: rows)
            std::apply([&](auto const&... fields) { (writeField(out, fields), ...); }, fieldsOf(row));
    }

    /// Reads the vector @p Member, its count checked against the bytes left and @p limits before anything is
    /// reserved.
    template <auto Member>
    [[nodiscard]] Decoded<void> readRows(binary::ByteReader& reader,
                                         PayloadLimits const& limits,
                                         compiler::CompiledCode& code,
                                         cache::Digest& /*moduleHash*/)
    {
        using Row = RowOf<Member>;
        auto count = uint32_t { 0 };
        if (auto const read = readField(reader, count); !read)
            return read;
        if (count > reader.remaining() / MinimumRowBytes<Row>)
            return std::unexpected { PayloadError::CountExceedsBytes };
        if (count > limits.maxRowsPerSection)
            return std::unexpected { PayloadError::LimitExceeded };
        auto& rows = code.*Member;
        rows.clear();
        rows.reserve(count);
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        {
            auto row = Row {};
            if (auto const read =
                    std::apply([&](auto&... fields) { return readFields(reader, fields...); }, fieldsOf(row));
                !read)
                return std::unexpected { read.error() };
            rows.push_back(row);
        }
        return {};
    }

    /// Writes the scalar members @p Members, in order.
    template <auto... Members>
    void writeMembers(compiler::CompiledCode const& code,
                      cache::Digest const& /*moduleHash*/,
                      binary::Bytes& out)
    {
        (writeField(out, code.*Members), ...);
    }

    /// Reads the scalar members @p Members, in order.
    template <auto... Members>
    [[nodiscard]] Decoded<void> readMembers(binary::ByteReader& reader,
                                            PayloadLimits const& /*limits*/,
                                            compiler::CompiledCode& code,
                                            cache::Digest& /*moduleHash*/)
    {
        return readFields(reader, (code.*Members)...);
    }

    /// Writes the module hash's bytes.
    inline void writeModuleHash(compiler::CompiledCode const& /*code*/,
                                cache::Digest const& moduleHash,
                                binary::Bytes& out)
    {
        binary::writeBytes(out, moduleHash);
    }

    /// Reads the module hash's bytes.
    [[nodiscard]] inline Decoded<void> readModuleHash(binary::ByteReader& reader,
                                                      PayloadLimits const& /*limits*/,
                                                      compiler::CompiledCode& /*code*/,
                                                      cache::Digest& moduleHash)
    {
        return reader.readBytes(moduleHash.size())
            .transform(
                [&](std::span<std::byte const> bytes) { std::ranges::copy(bytes, moduleHash.begin()); })
            .transform_error(payloadErrorOf);
    }

    /// Writes the code's bytes: the whole section, so it states no length of its own.
    inline void writeCode(compiler::CompiledCode const& code,
                          cache::Digest const& /*moduleHash*/,
                          binary::Bytes& out)
    {
        binary::writeBytes(out, code.code);
    }

    /// Reads the code's bytes, the whole section, and its size.
    [[nodiscard]] inline Decoded<void> readCode(binary::ByteReader& reader,
                                                PayloadLimits const& /*limits*/,
                                                compiler::CompiledCode& code,
                                                cache::Digest& /*moduleHash*/)
    {
        if (reader.remaining() > std::numeric_limits<uint32_t>::max())
            return std::unexpected { PayloadError::LimitExceeded }; // uncovered(code-past-u32)
        return reader.readBytes(reader.remaining())
            .transform([&](std::span<std::byte const> bytes) {
                code.code.assign(bytes.begin(), bytes.end());
                code.codeBytes = static_cast<uint32_t>(bytes.size());
            })
            .transform_error(payloadErrorOf);
    }

    /// Whether @p rows hold one row per SectionId, in ascending order from the first.
    [[nodiscard]] consteval bool coversEverySectionInOrder(std::span<SectionRow const> rows) noexcept
    {
        if (rows.size() != std::to_underlying(LastSectionId))
            return false;
        return std::ranges::all_of(std::views::iota(std::size_t { 0 }, rows.size()), [&](std::size_t index) {
            return std::to_underlying(rows[index].id) == index + 1;
        });
    }
} // namespace detail

/// Every section of a payload, in the order a payload holds them: each is required, exactly once, and decoded
/// in full. Adding a section is appending a row (and its SectionId).
inline constexpr auto PayloadSections = std::to_array<SectionRow>({
    { .id = SectionId::ModuleHash,
      .name = "ModuleHash",
      .encode = &detail::writeModuleHash,
      .decode = &detail::readModuleHash },
    { .id = SectionId::Code, .name = "Code", .encode = &detail::writeCode, .decode = &detail::readCode },
    { .id = SectionId::FunctionOffsets,
      .name = "FunctionOffsets",
      .encode = &detail::writeRows<&compiler::CompiledCode::functionOffsets>,
      .decode = &detail::readRows<&compiler::CompiledCode::functionOffsets> },
    { .id = SectionId::AdapterOffsets,
      .name = "AdapterOffsets",
      .encode = &detail::writeRows<&compiler::CompiledCode::adapterOffsets>,
      .decode = &detail::readRows<&compiler::CompiledCode::adapterOffsets> },
    { .id = SectionId::Trampoline,
      .name = "Trampoline",
      .encode = &detail::writeMembers<&compiler::CompiledCode::trampolineOffset,
                                      &compiler::CompiledCode::trapExitOffset>,
      .decode = &detail::readMembers<&compiler::CompiledCode::trampolineOffset,
                                     &compiler::CompiledCode::trapExitOffset> },
    { .id = SectionId::FrameCosts,
      .name = "FrameCosts",
      .encode = &detail::writeRows<&compiler::CompiledCode::frameCosts>,
      .decode = &detail::readRows<&compiler::CompiledCode::frameCosts> },
    { .id = SectionId::HostScratchValues,
      .name = "HostScratchValues",
      .encode = &detail::writeRows<&compiler::CompiledCode::hostScratchValues>,
      .decode = &detail::readRows<&compiler::CompiledCode::hostScratchValues> },
    { .id = SectionId::FaultSites,
      .name = "FaultSites",
      .encode = &detail::writeRows<&compiler::CompiledCode::faultSites>,
      .decode = &detail::readRows<&compiler::CompiledCode::faultSites> },
    { .id = SectionId::Frames,
      .name = "Frames",
      .encode = &detail::writeRows<&compiler::CompiledCode::frames>,
      .decode = &detail::readRows<&compiler::CompiledCode::frames> },
    { .id = SectionId::UnwindRecords,
      .name = "UnwindRecords",
      .encode = &detail::writeRows<&compiler::CompiledCode::unwindRecords>,
      .decode = &detail::readRows<&compiler::CompiledCode::unwindRecords> },
    { .id = SectionId::UnwindTable,
      .name = "UnwindTable",
      .encode = &detail::writeMembers<&compiler::CompiledCode::unwindTableOffset,
                                      &compiler::CompiledCode::unwindTableBytes>,
      .decode = &detail::readMembers<&compiler::CompiledCode::unwindTableOffset,
                                     &compiler::CompiledCode::unwindTableBytes> },
    { .id = SectionId::CallTargets,
      .name = "CallTargets",
      .encode = &detail::writeRows<&compiler::CompiledCode::callTargets>,
      .decode = &detail::readRows<&compiler::CompiledCode::callTargets> },
    { .id = SectionId::AdapterAreaBytes,
      .name = "AdapterAreaBytes",
      .encode = &detail::writeRows<&compiler::CompiledCode::adapterAreaBytes>,
      .decode = &detail::readRows<&compiler::CompiledCode::adapterAreaBytes> },
    { .id = SectionId::DataRanges,
      .name = "DataRanges",
      .encode = &detail::writeRows<&compiler::CompiledCode::dataRanges>,
      .decode = &detail::readRows<&compiler::CompiledCode::dataRanges> },
    { .id = SectionId::BranchTargets,
      .name = "BranchTargets",
      .encode = &detail::writeMembers<&compiler::CompiledCode::branchTargets>,
      .decode = &detail::readMembers<&compiler::CompiledCode::branchTargets> },
    { .id = SectionId::ExceptionSites,
      .name = "ExceptionSites",
      .encode = &detail::writeRows<&compiler::CompiledCode::exceptionSites>,
      .decode = &detail::readRows<&compiler::CompiledCode::exceptionSites> },
    { .id = SectionId::Handlers,
      .name = "Handlers",
      .encode = &detail::writeRows<&compiler::CompiledCode::handlers>,
      .decode = &detail::readRows<&compiler::CompiledCode::handlers> },
    { .id = SectionId::Catches,
      .name = "Catches",
      .encode = &detail::writeRows<&compiler::CompiledCode::catches>,
      .decode = &detail::readRows<&compiler::CompiledCode::catches> },
    { .id = SectionId::LandingPads,
      .name = "LandingPads",
      .encode = &detail::writeRows<&compiler::CompiledCode::landingPads>,
      .decode = &detail::readRows<&compiler::CompiledCode::landingPads> },
    { .id = SectionId::StackMaps,
      .name = "StackMaps",
      .encode = &detail::writeRows<&compiler::CompiledCode::stackMaps>,
      .decode = &detail::readRows<&compiler::CompiledCode::stackMaps> },
    { .id = SectionId::StackMapSlots,
      .name = "StackMapSlots",
      .encode = &detail::writeRows<&compiler::CompiledCode::stackMapSlots>,
      .decode = &detail::readRows<&compiler::CompiledCode::stackMapSlots> },
    { .id = SectionId::WideValues,
      .name = "WideValues",
      .encode = &detail::writeMembers<&compiler::CompiledCode::wideValues>,
      .decode = &detail::readMembers<&compiler::CompiledCode::wideValues> },
    { .id = SectionId::ContextReload,
      .name = "ContextReload",
      .encode = &detail::writeMembers<&compiler::CompiledCode::contextReload>,
      .decode = &detail::readMembers<&compiler::CompiledCode::contextReload> },
    { .id = SectionId::ConstantPool,
      .name = "ConstantPool",
      .encode = &detail::writeMembers<&compiler::CompiledCode::constantPoolOffset,
                                      &compiler::CompiledCode::constantPoolBytes>,
      .decode = &detail::readMembers<&compiler::CompiledCode::constantPoolOffset,
                                     &compiler::CompiledCode::constantPoolBytes> },
    { .id = SectionId::TailCodeOffsets,
      .name = "TailCodeOffsets",
      .encode = &detail::writeRows<&compiler::CompiledCode::tailCodeOffsets>,
      .decode = &detail::readRows<&compiler::CompiledCode::tailCodeOffsets> },
    { .id = SectionId::TypedEntryOffsets,
      .name = "TypedEntryOffsets",
      .encode = &detail::writeRows<&compiler::CompiledCode::typedEntryOffsets>,
      .decode = &detail::readRows<&compiler::CompiledCode::typedEntryOffsets> },
    { .id = SectionId::HostAdapterOffsets,
      .name = "HostAdapterOffsets",
      .encode = &detail::writeRows<&compiler::CompiledCode::hostAdapterOffsets>,
      .decode = &detail::readRows<&compiler::CompiledCode::hostAdapterOffsets> },
    { .id = SectionId::ContextSlots,
      .name = "ContextSlots",
      .encode = &detail::writeRows<&compiler::CompiledCode::contextSlots>,
      .decode = &detail::readRows<&compiler::CompiledCode::contextSlots> },
});

static_assert(detail::coversEverySectionInOrder(PayloadSections),
              "PayloadSections must hold one row per SectionId, in ascending order from ModuleHash");

} // namespace isoline::object
