// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/IdentityEncoding.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/ObjectError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpectreGuard.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/garbagecollection/CollectorTraits.hpp>
#include <isoline/interpreter/DispatchKind.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace isoline::cache
{

namespace
{

    using api::EngineIdentity;

    /// What decoding one field gives: nothing, or why the bytes are no identity.
    using FieldOutcome = std::expected<void, ObjectError>;

    /// The bytes a 64-bit LEB128 takes at the most: ten groups of seven bits, the last holding bit 63 alone.
    constexpr auto MaxVarintBytes = std::size_t { 10 };

    /// The bits of one LEB128 group that hold the value.
    constexpr auto VarintPayloadMask = uint8_t { 0x7F };

    /// The bit of one LEB128 group that says another group follows.
    constexpr auto VarintContinuation = uint8_t { 0x80 };

    /// How many value bits one LEB128 group holds.
    constexpr auto VarintPayloadBits = 7U;

    /// The presence byte of an optional field that holds no value.
    constexpr auto Absent = uint8_t { 0 };

    /// The presence byte of an optional field that holds a value, which follows.
    constexpr auto Present = uint8_t { 1 };

    /// Appends an encoding's bytes.
    class IdentityWriter
    {
      public:
        /// @param out Where the bytes go; outlives the writer.
        explicit IdentityWriter(std::vector<std::byte>& out) noexcept: _out { out } {}

        /// Appends one byte.
        /// @param value The byte.
        void u8(uint8_t value) { _out.push_back(std::byte { value }); }

        /// Appends @p value as an unsigned LEB128, as short as it can be.
        /// @param value The number.
        void varint(uint64_t value)
        {
            while (value > VarintPayloadMask)
            {
                u8(static_cast<uint8_t>((value & VarintPayloadMask) | VarintContinuation));
                value >>= VarintPayloadBits;
            }
            u8(static_cast<uint8_t>(value));
        }

      private:
        std::vector<std::byte>& _out;
    };

    /// Reads an encoding's bytes, every read refused BadIdentity where they do not hold what it reads.
    class IdentityReader
    {
      public:
        /// @param bytes The bytes; they outlive the reader.
        explicit IdentityReader(std::span<std::byte const> bytes) noexcept: _bytes { bytes } {}

        /// @return Whether every byte has been read.
        [[nodiscard]] bool atEnd() const noexcept { return _bytes.empty(); }

        /// @return The next byte; BadIdentity where none is left.
        [[nodiscard]] std::expected<uint8_t, ObjectError> u8() noexcept
        {
            if (_bytes.empty())
                return std::unexpected { ObjectError::BadIdentity };
            auto const value = std::to_integer<uint8_t>(_bytes.front());
            _bytes = _bytes.subspan(1);
            return value;
        }

        /// @return The next unsigned LEB128; BadIdentity where it is cut off, does not fit 64 bits, or is
        ///         overlong (a last group of zero after the first), so that one value has one encoding.
        [[nodiscard]] std::expected<uint64_t, ObjectError> varint() noexcept
        {
            auto value = uint64_t { 0 };
            for (auto const group: std::views::iota(0U, static_cast<unsigned>(MaxVarintBytes)))
            {
                auto const byte = u8();
                if (!byte)
                    return std::unexpected { byte.error() };
                auto const payload = static_cast<uint64_t>(*byte & VarintPayloadMask);
                // The tenth group holds bit 63 alone: anything above it would be dropped, decoding another
                // value.
                if (group == MaxVarintBytes - 1 && payload > 1)
                    return std::unexpected { ObjectError::BadIdentity };
                value |= payload << (group * VarintPayloadBits);
                if ((*byte & VarintContinuation) == 0)
                {
                    if (group != 0 && payload == 0)
                        return std::unexpected { ObjectError::BadIdentity };
                    return value;
                }
            }
            return std::unexpected { ObjectError::BadIdentity };
        }

        /// @return The next byte, a presence byte as the writer's u8() wrote it; BadIdentity where it is
        ///         neither Absent nor Present.
        [[nodiscard]] std::expected<uint64_t, ObjectError> presence() noexcept
        {
            return u8().and_then([](uint8_t value) -> std::expected<uint64_t, ObjectError> {
                if (value > Present)
                    return std::unexpected { ObjectError::BadIdentity };
                return value;
            });
        }

        /// @param last The largest value the field holds.
        /// @return The next unsigned LEB128; BadIdentity where it is no varint or exceeds @p last.
        [[nodiscard]] std::expected<uint64_t, ObjectError> varintUpTo(uint64_t last) noexcept
        {
            return varint().and_then([last](uint64_t value) -> std::expected<uint64_t, ObjectError> {
                if (value > last)
                    return std::unexpected { ObjectError::BadIdentity };
                return value;
            });
        }

      private:
        std::span<std::byte const> _bytes;
    };

    /// The type of the identity member @p Access reaches.
    template <auto Access>
    using MemberOf = std::remove_cvref_t<decltype(Access(std::declval<EngineIdentity&>()))>;

    /// Writes an enumerator member as its underlying value.
    template <auto Access, auto Last>
    void encodeEnumerator(EngineIdentity const& identity, IdentityWriter& out)
    {
        out.varint(std::to_underlying(Access(identity)));
    }

    /// Hands the value @p read decoded to @p assign. Spelled out, not `read.transform(assign)`: GCC at -O3
    /// reports that transform's void-valued result may be uninitialized.
    /// @param read What the reader decoded.
    /// @param assign Stores the value in the identity.
    /// @return @p read's error, or success after @p assign ran.
    template <typename Assign>
    FieldOutcome assigned(std::expected<uint64_t, ObjectError> const& read, Assign const& assign)
    {
        if (!read)
            return std::unexpected { read.error() };
        assign(*read);
        return {};
    }

    /// Reads an enumerator member, refusing a value past @p Last.
    template <auto Access, auto Last>
    FieldOutcome decodeEnumerator(IdentityReader& in, EngineIdentity& identity)
    {
        return assigned(in.varintUpTo(std::to_underlying(Last)), [&identity](uint64_t value) {
            Access(identity) = static_cast<decltype(Last)>(value);
        });
    }

    /// Writes an unsigned member.
    template <auto Access>
    void encodeUnsigned(EngineIdentity const& identity, IdentityWriter& out)
    {
        out.varint(Access(identity));
    }

    /// Reads an unsigned member, refusing a value its type does not hold.
    template <auto Access>
    FieldOutcome decodeUnsigned(IdentityReader& in, EngineIdentity& identity)
    {
        using Member = MemberOf<Access>;
        return assigned(in.varintUpTo(std::numeric_limits<Member>::max()),
                        [&identity](uint64_t value) { Access(identity) = static_cast<Member>(value); });
    }

    /// Whether @p set holds @p feature: FeatureSet's spelling.
    [[nodiscard]] constexpr bool holds(FeatureSet set, Feature feature) noexcept
    {
        return set.has(feature);
    }

    /// Whether @p set holds @p feature: CpuFeatures' spelling.
    [[nodiscard]] constexpr bool holds(compiler::machine::CpuFeatures set,
                                       compiler::machine::CpuFeature feature) noexcept
    {
        return set.contains(feature);
    }

    /// Writes a bit-set member as its bits: bit i for enumerator i of @p Element, of which there are @p
    /// Count.
    template <auto Access, typename Element, std::size_t Count>
    void encodeBitSet(EngineIdentity const& identity, IdentityWriter& out)
    {
        static_assert(Count < std::numeric_limits<uint64_t>::digits,
                      "one bit per element in a u64, and decodeBitSet's mask shifts by less than its width");
        auto bits = uint64_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, Count))
            if (holds(Access(identity), static_cast<Element>(index)))
                bits |= uint64_t { 1 } << index;
        out.varint(bits);
    }

    /// Reads a bit-set member, refusing a bit no enumerator of @p Element names.
    template <auto Access, typename Element, std::size_t Count>
    FieldOutcome decodeBitSet(IdentityReader& in, EngineIdentity& identity)
    {
        static_assert(Count < std::numeric_limits<uint64_t>::digits,
                      "one bit per element in a u64, and decodeBitSet's mask shifts by less than its width");
        auto const bits = in.varintUpTo((uint64_t { 1 } << Count) - 1);
        if (!bits)
            return std::unexpected { bits.error() };
        auto set = MemberOf<Access> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, Count))
            if (((*bits >> index) & 1U) != 0)
                set = set.with(static_cast<Element>(index));
        Access(identity) = set;
        return {};
    }

    /// Writes the guard-page layout: a presence byte, then its reservation and its guard.
    void encodeGuardLayout(EngineIdentity const& identity, IdentityWriter& out)
    {
        if (!identity.guardLayout)
        {
            out.u8(Absent);
            return;
        }
        out.u8(Present);
        out.varint(identity.guardLayout->reservationBytes);
        out.varint(identity.guardLayout->guardBytes);
    }

    /// Reads the guard-page layout.
    FieldOutcome decodeGuardLayout(IdentityReader& in, EngineIdentity& identity)
    {
        return in.presence().and_then([&](uint64_t presence) -> FieldOutcome {
            if (presence == Absent)
                return {};
            auto const reservation = in.varint();
            if (!reservation)
                return std::unexpected { reservation.error() };
            return assigned(in.varint(), [&](uint64_t guard) {
                identity.guardLayout =
                    runtime::MemoryLayout { .reservationBytes = *reservation, .guardBytes = guard };
            });
        });
    }

    /// Writes the dispatch: a presence byte, then the enumerator.
    void encodeDispatch(EngineIdentity const& identity, IdentityWriter& out)
    {
        if (!identity.dispatch)
        {
            out.u8(Absent);
            return;
        }
        out.u8(Present);
        out.varint(std::to_underlying(*identity.dispatch));
    }

    /// Reads the dispatch.
    FieldOutcome decodeDispatch(IdentityReader& in, EngineIdentity& identity)
    {
        return in.presence().and_then([&](uint64_t presence) -> FieldOutcome {
            if (presence == Absent)
                return {};
            return assigned(in.varintUpTo(std::to_underlying(interpreter::LastDispatch)),
                            [&identity](uint64_t value) {
                                identity.dispatch = static_cast<interpreter::Dispatch>(value);
                            });
        });
    }

    /// The field ids of the encoding: one byte each, in the order the fields are written. A field is added by
    /// appending an enumerator and its row; an id is never reused for another field.
    enum class FieldId : uint8_t
    {
        Engine,
        Mode,
        Features,
        Spectre,
        MaxFunctionBodyUnits,
        MaxFunctionInstructions,
        MaxBlockParameters,
        MaxTotalBlockParameters,
        MaxBranchArguments,
        MaxPoolEntries,
        MaxLiveInEntries,
        ArtifactBytesFloor,
        ArtifactBytesCeiling,
        ArtifactBytesPerMemoryAccess,
        Architecture,
        OperatingSystemAbi,
        CpuFeatures,
        GuardLayout,
        Dispatch,
        ObserverPolls,
        MaxExceptionEdges,
        MaxRootCells,
        MaxStackMapSlots,
        SpeculationBarrier,
        RowContextEntry,
        RootPolicy,
        CollectorMoves,
        CollectorBarrier,
        ObjectLayoutVersion,
        DebugCode,
    };

    /// The last FieldId enumerator; it must name whichever enumerator is listed last above.
    constexpr auto LastFieldId = FieldId::DebugCode;

    /// One field of the encoding.
    struct IdentityField
    {
        FieldId id;            ///< Its id, which precedes its value; equal to the row's index.
        std::string_view name; ///< Its name, as the identity spells it.
        void (*encode)(EngineIdentity const& identity, IdentityWriter& out);  ///< Writes its value.
        FieldOutcome (*decode)(IdentityReader& in, EngineIdentity& identity); ///< Reads its value.
    };

    /// A row of an enumerator member, @p Last its last enumerator.
    template <auto Access, auto Last>
    [[nodiscard]] consteval IdentityField enumeratorRow(FieldId id, std::string_view name) noexcept
    {
        return { .id = id,
                 .name = name,
                 .encode = &encodeEnumerator<Access, Last>,
                 .decode = &decodeEnumerator<Access, Last> };
    }

    /// A row of an unsigned member.
    template <auto Access>
    [[nodiscard]] consteval IdentityField unsignedRow(FieldId id, std::string_view name) noexcept
    {
        return {
            .id = id, .name = name, .encode = &encodeUnsigned<Access>, .decode = &decodeUnsigned<Access>
        };
    }

    /// A row of a bit-set member over @p Count enumerators of @p Element.
    template <auto Access, typename Element, std::size_t Count>
    [[nodiscard]] consteval IdentityField bitSetRow(FieldId id, std::string_view name) noexcept
    {
        return { .id = id,
                 .name = name,
                 .encode = &encodeBitSet<Access, Element, Count>,
                 .decode = &decodeBitSet<Access, Element, Count> };
    }

    /// Every field of the encoding, at its id's index, in the order it is written: each member of
    /// EngineIdentity that is a value, and each member of the ones that are structures (the compile limits,
    /// the target).
    constexpr auto IdentityFields = std::to_array<IdentityField>({
        enumeratorRow<[](auto& identity) -> auto& { return identity.engine; }, runtime::LastExecutionEngine>(
            FieldId::Engine, "engine"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.mode; }, runtime::LastExecutionMode>(
            FieldId::Mode, "mode"),
        bitSetRow<[](auto& identity) -> auto& { return identity.features; }, Feature, FeatureCount>(
            FieldId::Features, "features"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.spectre; }, compiler::LastSpectreGuard>(
            FieldId::Spectre, "spectre"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxFunctionBodyUnits;
        }>(FieldId::MaxFunctionBodyUnits, "compileLimits.maxFunctionBodyUnits"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxFunctionInstructions;
        }>(FieldId::MaxFunctionInstructions, "compileLimits.maxFunctionInstructions"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxBlockParameters;
        }>(FieldId::MaxBlockParameters, "compileLimits.maxBlockParameters"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxTotalBlockParameters;
        }>(FieldId::MaxTotalBlockParameters, "compileLimits.maxTotalBlockParameters"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxBranchArguments;
        }>(FieldId::MaxBranchArguments, "compileLimits.maxBranchArguments"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxPoolEntries;
        }>(FieldId::MaxPoolEntries, "compileLimits.maxPoolEntries"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxLiveInEntries;
        }>(FieldId::MaxLiveInEntries, "compileLimits.maxLiveInEntries"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.artifactBytesFloor;
        }>(FieldId::ArtifactBytesFloor, "compileLimits.artifactBytesFloor"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.artifactBytesCeiling;
        }>(FieldId::ArtifactBytesCeiling, "compileLimits.artifactBytesCeiling"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.artifactBytesPerMemoryAccess;
        }>(FieldId::ArtifactBytesPerMemoryAccess, "compileLimits.artifactBytesPerMemoryAccess"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.target.architecture; },
                      compiler::machine::LastArchitecture>(FieldId::Architecture, "target.architecture"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.target.abi; },
                      compiler::machine::LastOperatingSystemAbi>(FieldId::OperatingSystemAbi, "target.abi"),
        bitSetRow<[](auto& identity) -> auto& { return identity.target.features; },
                  compiler::machine::CpuFeature,
                  compiler::machine::CpuFeatureCount>(FieldId::CpuFeatures, "target.features"),
        IdentityField { .id = FieldId::GuardLayout,
                        .name = "guardLayout",
                        .encode = &encodeGuardLayout,
                        .decode = &decodeGuardLayout },
        IdentityField { .id = FieldId::Dispatch,
                        .name = "dispatch",
                        .encode = &encodeDispatch,
                        .decode = &decodeDispatch },
        enumeratorRow<[](auto& identity) -> auto& { return identity.observerPolls; },
                      compiler::LastObserverPolls>(FieldId::ObserverPolls, "observerPolls"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxExceptionEdges;
        }>(FieldId::MaxExceptionEdges, "compileLimits.maxExceptionEdges"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxRootCells;
        }>(FieldId::MaxRootCells, "compileLimits.maxRootCells"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.compileLimits.maxStackMapSlots;
        }>(FieldId::MaxStackMapSlots, "compileLimits.maxStackMapSlots"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.speculationBarrier; },
                      compiler::LastSpeculationBarrier>(FieldId::SpeculationBarrier, "speculationBarrier"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.rowContextEntry; },
                      compiler::LastRowContextEntry>(FieldId::RowContextEntry, "rowContextEntry"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.rootPolicy; }, compiler::LastRootPolicy>(
            FieldId::RootPolicy, "rootPolicy"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.collectorMoves; },
                      garbagecollection::LastMovesObjects>(FieldId::CollectorMoves, "collectorMoves"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.collectorBarrier; },
                      garbagecollection::LastBarrierKind>(FieldId::CollectorBarrier, "collectorBarrier"),
        unsignedRow<[](auto& identity) -> auto& {
            return identity.objectLayoutVersion;
        }>(FieldId::ObjectLayoutVersion, "objectLayoutVersion"),
        enumeratorRow<[](auto& identity) -> auto& { return identity.debugCode; }, runtime::LastDebugCode>(
            FieldId::DebugCode, "debugCode"),
    });
    static_assert(meta::firstMisplacedRow<LastFieldId>(IdentityFields, &IdentityField::id)
                      == meta::NoMisplacedRow,
                  "IdentityFields has one row per FieldId, at its index");

    /// The inputs api::identityOf() builds @p identity from, where it is one it builds.
    /// @param identity A decoded identity.
    /// @return Its inputs; an absent dispatch as Switch, which an interpreter's identity never omits.
    [[nodiscard]] api::IdentityInputs inputsOf(EngineIdentity const& identity) noexcept
    {
        // Exact arity (P8 D2): a field added to EngineIdentity fails to compile here until it is placed.
        auto const& [engine,
                     mode,
                     features,
                     spectre,
                     compileLimits,
                     target,
                     guardLayout,
                     dispatch,
                     observerPolls,
                     speculationBarrier,
                     rowContextEntry,
                     rootPolicy,
                     collectorMoves,
                     collectorBarrier,
                     objectLayoutVersion,
                     debugCode] = identity;
        // The root policy, the collector's rows and the layout's version are no inputs: identityOf() derives
        // them, and isCanonical() holds a decoded identity to what it derives.
        static_cast<void>(rootPolicy);
        static_cast<void>(collectorMoves);
        static_cast<void>(collectorBarrier);
        static_cast<void>(objectLayoutVersion);
        return api::IdentityInputs {
            .engine = engine,
            .mode = mode,
            .features = features,
            .spectre = spectre,
            .compileLimits = compileLimits,
            .target = target,
            .guardLayout = guardLayout,
            .dispatch = dispatch.value_or(interpreter::Dispatch::Switch),
            .observerPolls = observerPolls,
            .speculationBarrier = speculationBarrier,
            .rowContextEntry = rowContextEntry,
            .debugCode = debugCode,
        };
    }

    /// Whether @p identity is one an engine can have: its feature set closed, its layout well-formed, and
    /// api::identityOf() building exactly it from its own inputs.
    [[nodiscard]] bool isCanonical(EngineIdentity const& identity) noexcept
    {
        return identity.features.checkPrerequisites().has_value()
               && (!identity.guardLayout || runtime::isWellFormed(*identity.guardLayout))
               && compiler::machine::extendsOnly(identity.target.features, identity.target.architecture)
               && api::identityOf(inputsOf(identity)) == identity;
    }

} // namespace

bool isCanonicalIdentity(EngineIdentity const& identity) noexcept
{
    return isCanonical(identity);
}

std::vector<std::byte> encodeIdentity(EngineIdentity const& identity)
{
    // Exact arity (P8 D2): a member added to EngineIdentity, to its compile limits, its target or its layout
    // fails to compile here until IdentityFields has a row for it, and this binding names it.
    [[maybe_unused]] auto const& [engine,
                                  mode,
                                  features,
                                  spectre,
                                  compileLimits,
                                  target,
                                  guardLayout,
                                  dispatch,
                                  observerPolls,
                                  speculationBarrier,
                                  rowContextEntry,
                                  rootPolicy,
                                  collectorMoves,
                                  collectorBarrier,
                                  objectLayoutVersion,
                                  debugCode] = identity;
    [[maybe_unused]] auto const& [maxFunctionBodyUnits,
                                  maxFunctionInstructions,
                                  maxBlockParameters,
                                  maxTotalBlockParameters,
                                  maxBranchArguments,
                                  maxPoolEntries,
                                  maxLiveInEntries,
                                  artifactBytesFloor,
                                  artifactBytesCeiling,
                                  artifactBytesPerMemoryAccess,
                                  maxExceptionEdges,
                                  maxRootCells,
                                  maxStackMapSlots] = compileLimits;
    [[maybe_unused]] auto const& [architecture, abi, cpuFeatures] = target;
    [[maybe_unused]] auto const [reservationBytes, guardBytes] = runtime::MemoryLayout {};
    // The rows: the sixteen members, less the two structures, plus their thirteen and three members.
    static_assert(IdentityFields.size() == 16 - 2 + 13 + 3, "IdentityFields has one row per bound member");

    auto bytes = std::vector<std::byte> {};
    auto out = IdentityWriter { bytes };
    for (auto const& field: IdentityFields)
    {
        out.u8(std::to_underlying(field.id));
        field.encode(identity, out);
    }
    return bytes;
}

std::expected<EngineIdentity, ObjectError> decodeIdentity(std::span<std::byte const> bytes)
{
    auto in = IdentityReader { bytes };
    auto identity = EngineIdentity {};
    for (auto const& field: IdentityFields)
    {
        auto const id = in.u8();
        if (!id)
            return std::unexpected { id.error() };
        if (*id != std::to_underlying(field.id))
            return std::unexpected { ObjectError::BadIdentity };
        if (auto const decoded = field.decode(in, identity); !decoded)
            return std::unexpected { decoded.error() };
    }
    if (!in.atEnd() || !isCanonical(identity))
        return std::unexpected { ObjectError::BadIdentity };
    return identity;
}

} // namespace isoline::cache
