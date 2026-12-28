// SPDX-License-Identifier: Apache-2.0
#include <isoline/binary/Decoder.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/BranchHints.hpp>
#include <isoline/binary/ByteReader.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/Encodings.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::binary
{

namespace
{

    /// The limit of a vector DecodeLimits does not bound: the bytes left still do.
    constexpr auto Unlimited = std::numeric_limits<uint32_t>::max();

    /// How many items readVector() reserves before reading the first; push_back grows beyond.
    constexpr auto MaxUpFrontReservation = std::size_t { 4096 };

    /// The bit of a signed LEB128 byte that says another byte follows.
    constexpr auto LebContinuation = uint8_t { 0x80 };

    /// What a byte read where an instruction starts is.
    enum class OpcodeByteRole : uint8_t
    {
        Opcode, ///< A single-byte opcode, or none.
        Prefix, ///< A prefix: the sub-opcode follows as a u32.
    };

    /// The role of every byte, derived from OpcodeTable's prefixes once, at compile time.
    constexpr auto OpcodeByteRoles = [] {
        auto roles = std::array<OpcodeByteRole, 256> {};
        for (auto const& row: OpcodeTable)
            if (row.prefix != NoPrefix)
                roles[row.prefix] = OpcodeByteRole::Prefix;
        return roles;
    }();

    /// The prefixes whose unknown sub-opcodes the interpreter names alone, without the prefix byte:
    /// its vector decoder reports "illegal opcode 9a" where 0xFC's reports "illegal opcode fc 12".
    constexpr auto PrefixesNamedBySubOpcode = std::to_array<uint8_t>({ 0xFD });

    /// The subject of an IllegalOpcode error for the opcode read, spelled as the interpreter does.
    [[nodiscard]] constexpr uint64_t illegalOpcodeSubject(uint8_t prefix, uint32_t code) noexcept
    {
        if (std::ranges::find(PrefixesNamedBySubOpcode, prefix) != PrefixesNamedBySubOpcode.end())
            return opcodeSubject(NoPrefix, code);
        return opcodeSubject(prefix, code);
    }

    /// What limits are read for: a table's flags admit no page size.
    enum class LimitsOf : uint8_t
    {
        Table,
        Memory,
    };

    /// Which grammar a table's or memory's limits follow.
    enum class LimitsGrammar : uint8_t
    {
        FlagBitU32,  ///< A one-bit LEB128 flag, 0x00 or 0x01, and u32 bounds.
        FlagByteU32, ///< A flag byte of a LimitsFlagTable row whose proposals are on, and u32 bounds.
        FlagByteU64, ///< A flag byte of a LimitsFlagTable row whose proposals are on, and u64 bounds.
    };

    /// The grammar limits follow under @p features. A proposal a LimitsFlagTable row needs reads the
    /// flags as a byte: memory64 and custom-page-sizes, which build on 3.0, and threads, whose
    /// interpreter reads a byte too. The bounds are u64s only where an unshared row's proposal is on
    /// (3.0's, which memory64 widened); threads alone keeps its interpreter's u32 bounds. Otherwise, as
    /// for 2.0 and for 3.0 without memory64, 2.0's grammar.
    [[nodiscard]] constexpr LimitsGrammar limitsGrammarOf(FeatureSet features) noexcept
    {
        auto const enabled = [features](LimitsFlagRow const& row) {
            return row.required != FeatureSet::none() && features.includes(row.required);
        };
        if (std::ranges::any_of(LimitsFlagTable, [&](LimitsFlagRow const& row) {
                return enabled(row) && row.sharing == Sharing::Unshared;
            }))
            return LimitsGrammar::FlagByteU64;
        if (std::ranges::any_of(LimitsFlagTable, enabled))
            return LimitsGrammar::FlagByteU32;
        return LimitsGrammar::FlagBitU32;
    }

    /// Limits as the binary format encodes them: the bounds and, for a memory, its page size.
    struct EncodedLimits
    {
        Limits limits;                              ///< The bounds and address type.
        uint8_t pageSizeLog2 = DefaultPageSizeLog2; ///< The page size's base-2 logarithm.
        Sharing sharing = Sharing::Unshared;        ///< Whether a memory is shared (threads).
    };

    /// Whether limits of @p of may take @p row's flags: a table's admit no page size and no sharing,
    /// which are a memory's (shared tables belong to shared-everything threads, which Isoline does not
    /// decode).
    [[nodiscard]] constexpr bool admits(LimitsOf of, LimitsFlagRow const& row) noexcept
    {
        return of == LimitsOf::Memory
               || (row.pageSize == PageSizeField::Default && row.sharing == Sharing::Unshared);
    }

    /// Where a memarg's malformed flags are reported; the two interpreters' memop differ.
    enum class FlagsErrorPosition : uint8_t
    {
        LastByte,  ///< At the flags' last byte, as WebAssembly 2.0's memop does.
        FirstByte, ///< At the flags' first byte, as WebAssembly 3.0's memop does.
    };

    /// How a memarg's flags field splits into an alignment exponent and a memory index (spec
    /// decode.ml memop).
    struct MemArgGrammar
    {
        uint32_t flagsLimit;        ///< Flags at or above this are malformed memop flags.
        uint32_t memoryIndexBit;    ///< The flag saying a u32 memory index follows; 0 if none can.
        FlagsErrorPosition errorAt; ///< Where malformed flags are reported.
    };

    /// WebAssembly 2.0's memarg: the flags are the alignment exponent, below 32, of memory 0.
    constexpr auto MemArgGrammar2 =
        MemArgGrammar { .flagsLimit = 32, .memoryIndexBit = 0, .errorAt = FlagsErrorPosition::LastByte };

    /// Multi-memory's, as WebAssembly 3.0 has it: bit 6 says a memory index follows, the six bits
    /// below it are the alignment exponent, which the validator bounds, and no higher bit is set.
    constexpr auto MemArgGrammar3 = MemArgGrammar { .flagsLimit = 0x80,
                                                    .memoryIndexBit = MemArgMemoryIndexFlag,
                                                    .errorAt = FlagsErrorPosition::FirstByte };

    /// The proposal that brought memory indices: MemArgGrammar3, and a u32 index in memory.size,
    /// memory.grow, memory.fill, memory.copy and memory.init where 2.0 has the reserved zero byte.
    constexpr auto MemoryIndexFeature = Feature::MultiMemory;

    /// Where decoded instructions go: a body, and the side tables its instructions index.
    struct CodeSink
    {
        std::vector<Instruction>& body;         ///< The instructions, in order.
        std::vector<uint32_t>& brTableLabels;   ///< br_table labels (Function::brTableLabels).
        std::vector<ValueType>& selectTypes;    ///< Typed select operand types (Function::selectTypes).
        std::vector<CatchClause>& catchClauses; ///< try_table catch clauses (Function::catchClauses).
        std::vector<BranchSite>& branchSites;   ///< Every if and br_if (Function::branchSites).
        std::size_t siteBase;                   ///< The module offset branch site offsets count from.
    };

    /// Records no instruction's offset: what ModuleDecoder::readExpression() calls where none is asked for.
    struct NoOffsets
    {
        void operator()(std::size_t /*offset*/) const noexcept {}
    };

    /// The instructions a branch hint may attach to, which CodeSink::branchSites records.
    constexpr auto BranchSiteOpcodes = std::to_array<Opcode>({ Opcode::If, Opcode::BrIf });

    /// Whether an instruction of @p immediate opens a block that an end closes: block, loop, if and
    /// try_table.
    [[nodiscard]] constexpr bool opensBlock(ImmediateKind immediate) noexcept
    {
        return immediate == ImmediateKind::BlockType || immediate == ImmediateKind::TryTable;
    }

    /// A block, loop or if whose end has not been read yet.
    struct OpenBlock
    {
        uint32_t opener;                   ///< The index of its block, loop, if or try_table.
        std::optional<uint32_t> elseIndex; ///< The index of its else, once read.
    };

    /// Decodes one module, front to back, as the spec reference interpreter reads it.
    class ModuleDecoder
    {
      public:
        ModuleDecoder(std::span<std::byte const> bytes,
                      FeatureSet features,
                      DecodeLimits const& limits,
                      InstructionOffsets offsets):
            ModuleDecoder { ByteReader { bytes }, features, limits, offsets }
        {
        }

        /// A decoder reading from where @p reader stands, its offsets those of @p reader.
        ModuleDecoder(ByteReader reader,
                      FeatureSet features,
                      DecodeLimits const& limits,
                      InstructionOffsets offsets):
            _reader { reader },
            _moduleSize { reader.offset() + reader.remaining() },
            _features { features },
            _limitsGrammar { limitsGrammarOf(features) },
            _limits { limits },
            _offsets { offsets }
        {
        }

        [[nodiscard]] std::expected<Module, DecodeError> decode();

        /// Reads one function type, its form byte first, from where the reader stands, for
        /// decodeEmbeddedFuncType(): any other form is a malformed function type.
        [[nodiscard]] std::expected<FuncType, DecodeError> embeddedFuncType()
        {
            auto const formOffset = _reader.offset();
            auto const form = readTypeByte();
            if (!form)
                return std::unexpected { form.error() };
            if (*form != FuncTypeForm)
                return std::unexpected { DecodeError { DecodeErrorCode::MalformedFunctionType, formOffset } };
            return readFuncType();
        }

        /// Reads one value type from where the reader stands, for decodeEmbeddedValueType().
        [[nodiscard]] std::expected<ValueType, DecodeError> embeddedValueType() { return readValueType(); }

        /// Reads one extern type from where the reader stands, for decodeEmbeddedExternType().
        [[nodiscard]] std::expected<Import, DecodeError> embeddedExternType() { return readExternType(); }

        /// The reader, past what the decoder has read.
        [[nodiscard]] ByteReader const& reader() const noexcept { return _reader; }

        // The section decoders, one per row of SectionEncodings.
        [[nodiscard]] std::expected<void, DecodeError> typeSection();
        [[nodiscard]] std::expected<void, DecodeError> importSection();
        [[nodiscard]] std::expected<void, DecodeError> functionSection();
        [[nodiscard]] std::expected<void, DecodeError> tableSection();
        [[nodiscard]] std::expected<void, DecodeError> memorySection();
        [[nodiscard]] std::expected<void, DecodeError> tagSection();
        [[nodiscard]] std::expected<void, DecodeError> globalSection();
        [[nodiscard]] std::expected<void, DecodeError> exportSection();
        [[nodiscard]] std::expected<void, DecodeError> startSection();
        [[nodiscard]] std::expected<void, DecodeError> elementSection();
        [[nodiscard]] std::expected<void, DecodeError> dataCountSection();
        [[nodiscard]] std::expected<void, DecodeError> codeSection();
        [[nodiscard]] std::expected<void, DecodeError> dataSection();

        /// Reads the rest of a compact import entry, whose items all import from the module name at
        /// the given index of Module::importModules.
        using ImportGroupDecoder = std::expected<void, DecodeError> (ModuleDecoder::*)(uint32_t);

        // The compact import group decoders, one per row of CompactImportGroupings.
        /// Reads the rest of a 0x7F entry from the module @p moduleIndex names: a vector of item names, each
        /// with its extern type.
        [[nodiscard]] std::expected<void, DecodeError> readNamedTypesGroup(uint32_t moduleIndex);
        /// Reads the rest of a 0x7E entry from the module @p moduleIndex names: one extern type, then a
        /// vector of item names that all import it.
        [[nodiscard]] std::expected<void, DecodeError> readSharedTypeGroup(uint32_t moduleIndex);

      private:
        [[nodiscard]] std::expected<void, DecodeError> preamble();
        [[nodiscard]] std::expected<void, DecodeError> customSection();
        [[nodiscard]] std::expected<void, DecodeError> checkConsistency() const;

        [[nodiscard]] std::expected<uint8_t, DecodeError> readByte();
        [[nodiscard]] std::expected<uint32_t, DecodeError> readCount(uint32_t limit);

        /// Reads a vector: a count bounded by the bytes left and by @p limit, then that many items,
        /// appended to @p items. Nothing is reserved before the count passes both bounds.
        ///
        /// Only an empty @p items is reserved for, and for at most MaxUpFrontReservation items: an
        /// item may take many times the byte that bounds its count, so reserving a claimed count
        /// whole would let junk input allocate far more than its size before its first item fails.
        /// The rest grows by push_back's geometric steps, as does a side table that many
        /// instructions append to: reserving its exact new size on each append would copy the
        /// whole table every time and make decoding quadratic.
        /// @param readOne Reads the item at the index it is given.
        template <typename T, typename ReadOne>
        [[nodiscard]] std::expected<void, DecodeError> readVector(uint32_t limit,
                                                                  std::vector<T>& items,
                                                                  ReadOne readOne)
        {
            auto const count = readCount(limit);
            if (!count)
                return std::unexpected { count.error() };
            if (items.empty())
                items.reserve(std::min<std::size_t>(*count, MaxUpFrontReservation));
            for (auto const index: std::views::iota(uint32_t { 0 }, *count))
            {
                auto item = readOne(index);
                if (!item)
                    return std::unexpected { item.error() };
                items.push_back(std::move(*item));
            }
            return {};
        }
        [[nodiscard]] std::expected<uint8_t, DecodeError> readTypeByte();
        [[nodiscard]] std::expected<ValueType, DecodeError> readTypeFrom(
            std::span<TypeEncoding const> encodings);
        /// Reads a heap type: a non-negative s33 type index under typed function references, or
        /// an abstract heap's code; anything else is a malformed reference type at its start.
        [[nodiscard]] std::expected<HeapType, DecodeError> readHeapType();
        /// Reads an abstract heap type's one-byte code, reporting its errors at @p heapOffset.
        [[nodiscard]] std::expected<HeapType, DecodeError> readAbstractHeapType(std::size_t heapOffset);
        [[nodiscard]] std::expected<ValueType, DecodeError> readValueType();
        [[nodiscard]] std::expected<ValueType, DecodeError> readRefType();
        [[nodiscard]] std::expected<std::vector<ValueType>, DecodeError> readResultType(uint32_t limit);
        [[nodiscard]] std::expected<FuncType, DecodeError> readFuncType();
        /// Reads one entry of the type section, a recursion group or a sub type standing alone, appending
        /// its types and its group to the module; @p typesLeft bounds the types it may hold, what
        /// DecodeLimits::maxTypes leaves after the groups before it.
        [[nodiscard]] std::expected<void, DecodeError> readRecursionGroup(uint32_t typesLeft);
        /// Reads a sub type: `sub final? x*` before a composite type, or a composite type alone.
        [[nodiscard]] std::expected<SubType, DecodeError> readSubType();
        /// Reads a composite type: a function, struct or array type, by its form byte.
        [[nodiscard]] std::expected<CompositeType, DecodeError> readCompositeType();
        /// Reads a struct field's or an array element's type: a storage type and its mutability byte.
        [[nodiscard]] std::expected<FieldType, DecodeError> readFieldType();
        /// Reads a storage type: a packed type's code, or a value type.
        [[nodiscard]] std::expected<StorageType, DecodeError> readStorageType();
        /// Reads a table's or memory's limits, in the grammar _limitsGrammar names.
        [[nodiscard]] std::expected<EncodedLimits, DecodeError> readLimits(LimitsOf of);
        /// Reads limits in WebAssembly 3.0's grammar: flags of a LimitsFlagTable row whose
        /// proposals are on, u64 bounds, then the page size a memory's flags announce.
        [[nodiscard]] std::expected<EncodedLimits, DecodeError> readLimits3(LimitsOf of);
        /// Reads a custom page size's exponent; one of PageSizeLog2Limit or more is malformed.
        [[nodiscard]] std::expected<uint8_t, DecodeError> readPageSizeLog2();
        [[nodiscard]] std::expected<MemoryType, DecodeError> readMemoryType();
        /// Reads the bounds @p row's flags announce, each with @p readBound.
        template <typename ReadBound>
        [[nodiscard]] std::expected<Limits, DecodeError> readBounds(LimitsFlagRow const& row,
                                                                    ReadBound readBound);
        [[nodiscard]] std::expected<TableType, DecodeError> readTableType();
        /// Reads a table section entry: a table type, or 0x40 0x00, a table type and its initializer.
        [[nodiscard]] std::expected<Table, DecodeError> readTable();
        [[nodiscard]] std::expected<GlobalType, DecodeError> readGlobalType();
        [[nodiscard]] std::expected<ExternKind, DecodeError> readExternKind(DecodeErrorCode malformed);
        /// Reads one import section entry and appends every import it declares.
        [[nodiscard]] std::expected<void, DecodeError> readImportEntry();
        /// The compact group an entry whose item name is @p name announces, if any: only when the
        /// name is empty, the proposal is on and a discriminator follows, which is then consumed.
        /// @return The group's decoder, or nothing for a single import.
        [[nodiscard]] std::optional<ImportGroupDecoder> readImportGrouping(std::string_view name);
        /// Reads an extern type: a kind byte and its description, into an Import with no names.
        [[nodiscard]] std::expected<Import, DecodeError> readExternType();
        /// Reads the item count of a compact entry, bounded by the bytes left and by what the
        /// entries before have left of DecodeLimits::maxImports, so that nothing is read or
        /// allocated for a count that would exceed it.
        [[nodiscard]] std::expected<uint32_t, DecodeError> readImportGroupCount();
        /// Appends @p import, counting it towards DecodeLimits::maxImports, and an imported table
        /// or memory towards maxTables or maxMemories.
        /// @param offset Where the import's entry or item starts, at which a refusal is reported.
        [[nodiscard]] std::expected<void, DecodeError> appendImport(Import import, std::size_t offset);
        [[nodiscard]] std::expected<Global, DecodeError> readGlobal();
        [[nodiscard]] std::expected<Export, DecodeError> readExport();
        [[nodiscard]] std::expected<std::string, DecodeError> readName();
        [[nodiscard]] std::expected<ConstExpr, DecodeError> readConstExpr();
        [[nodiscard]] std::optional<uint8_t> peekByte() const;
        /// Reads the byte @p expected, as a byte and not as a LEB128; any other is ZeroByteExpected, as
        /// every such byte is zero, naming @p proposal when it is one the decoder's set lacks that would
        /// read an index there.
        [[nodiscard]] std::expected<void, DecodeError> expectByte(uint8_t expected,
                                                                  std::optional<Feature> proposal = {});
        /// Reads ReservedZeroByte, naming @p proposal as expectByte does.
        [[nodiscard]] std::expected<void, DecodeError> expectZeroByte(std::optional<Feature> proposal = {})
        {
            return expectByte(ReservedZeroByte, proposal);
        }
        [[nodiscard]] std::expected<void, DecodeError> readIndex(uint32_t& index);
        /// Reads a memory index immediate into @p index: a u32 under multi-memory, else the reserved
        /// zero byte, which names memory 0.
        [[nodiscard]] std::expected<void, DecodeError> readMemoryIndex(uint32_t& index);
        /// Counts one more imported table or memory in @p count, refusing one past @p limit.
        /// @param offset Where the import starts, at which a refusal is reported.
        [[nodiscard]] static std::expected<void, DecodeError> countImport(uint32_t& count,
                                                                          uint32_t limit,
                                                                          std::size_t offset);
        /// Reads an expression into @p sink, up to the end that closes it.
        /// @param onInstruction Told each instruction's module offset, in order; the last call's instruction
        ///                      may then fail to decode.
        template <typename OnInstruction>
        [[nodiscard]] std::expected<void, DecodeError> readExpression(CodeSink sink,
                                                                      OnInstruction onInstruction);
        /// Reads the instruction whose first byte, @p byte, readExpression has peeked already.
        [[nodiscard]] std::expected<Instruction, DecodeError> readInstruction(uint8_t byte, CodeSink sink);
        [[nodiscard]] std::expected<void, DecodeError> readImmediates(Instruction& instruction,
                                                                      CodeSink sink);
        [[nodiscard]] std::expected<void, DecodeError> readBlockType(Instruction& instruction);
        /// Reads br_on_cast's or br_on_cast_fail's flags byte, label and two heap types into @p instruction:
        /// the label into a, the target type into type and the source type packed into c.
        [[nodiscard]] std::expected<void, DecodeError> readCastBranch(Instruction& instruction);
        /// Reads a try_table's catch clauses into @p sink and points @p instruction's c and b at them.
        [[nodiscard]] std::expected<void, DecodeError> readCatchClauses(Instruction& instruction,
                                                                        CodeSink sink);
        [[nodiscard]] std::expected<CatchClause, DecodeError> readCatchClause();
        /// Reads a tag type: the attribute byte, which must be 0 (an exception), and a type index.
        [[nodiscard]] std::expected<uint32_t, DecodeError> readTagType();
        [[nodiscard]] std::expected<void, DecodeError> readMemArg(Instruction& instruction);
        /// Reads 16 raw bytes into Module::v128Literals and points @p instruction's a at them.
        [[nodiscard]] std::expected<void, DecodeError> readV128Literal(Instruction& instruction);
        /// Reads a lane index byte into @p instruction's lane.
        [[nodiscard]] std::expected<void, DecodeError> readLane(Instruction& instruction);
        [[nodiscard]] std::expected<ElementSegment, DecodeError> readElementSegment();
        [[nodiscard]] std::expected<DataSegment, DecodeError> readDataSegment();
        [[nodiscard]] std::expected<Function, DecodeError> readFunction(uint32_t index);
        /// The locals of a function body: its runs and their total.
        struct Locals
        {
            std::vector<LocalRun> runs;
            uint32_t count = 0;
        };

        [[nodiscard]] std::expected<Locals, DecodeError> readLocals();

        /// The first feature of @p required, in FeatureTable order, that the decoder's set lacks.
        [[nodiscard]] std::optional<Feature> firstMissingFeature(FeatureSet required) const noexcept
        {
            // What every instruction of an enabled proposal takes: one test, not a walk of FeatureTable.
            if (_features.includes(required))
                return std::nullopt;
            auto const missing = std::ranges::find_if(FeatureTable, [&](FeatureRow const& row) {
                return required.has(row.feature) && !_features.has(row.feature);
            });
            ISOLINE_INVARIANT(missing != FeatureTable.end()); // a feature without a row has no bit to miss
            return missing->feature;
        }

        /// @p required, when it is a proposal the decoder's set lacks: what a refused byte's error names
        /// (DecodeError::disabled) when a row of the proposal would have decoded it.
        [[nodiscard]] std::optional<Feature> missingFeature(std::optional<Feature> required) const noexcept
        {
            if (required && !_features.has(*required))
                return required;
            return std::nullopt;
        }

        /// The first proposal the decoder's set lacks of those a LimitsFlagTable row of @p flags needs,
        /// for limits of @p of: what a refused limits flag names, when a row would have decoded it.
        [[nodiscard]] std::optional<Feature> limitsFlagFeature(uint8_t flags, LimitsOf of) const noexcept
        {
            auto const row = std::ranges::find(LimitsFlagTable, flags, &LimitsFlagRow::flags);
            if (row == LimitsFlagTable.end() || !admits(of, *row))
                return std::nullopt;
            return firstMissingFeature(row->required);
        }

        /// @p result, its error naming @p feature (DecodeError::disabled): for a reading a disabled
        /// proposal changes, whose error without it is the spec's, at a byte the proposal would have
        /// read otherwise. Precondition: the decoder's set lacks @p feature.
        template <typename T>
        [[nodiscard]] static std::expected<T, DecodeError> naming(std::expected<T, DecodeError> const& result,
                                                                  Feature feature)
        {
            return result.transform_error([feature](DecodeError error) {
                error.disabled = feature;
                return error;
            });
        }

        ByteReader _reader;
        std::size_t _moduleSize;
        FeatureSet _features;
        LimitsGrammar _limitsGrammar; ///< The grammar of limits under _features.
        DecodeLimits _limits;
        InstructionOffsets _offsets; ///< Whether the functions' instruction offsets are recorded.
        Module _module;
        /// The tables and memories the import section has declared, which count towards
        /// DecodeLimits::maxTables and maxMemories with those the module defines.
        uint32_t _importedTables = 0;
        uint32_t _importedMemories = 0;
        /// The last non-custom section read, which a custom section read next is anchored to.
        SectionAnchor _lastSection = SectionAnchor::BeforeFirst;

        /// The side tables of the constant expression being read. No valid constant expression
        /// uses them, so they only take what an invalid one holds, and are cleared for the next.
        std::vector<uint32_t> _constBrTableLabels;
        std::vector<ValueType> _constSelectTypes;
        std::vector<CatchClause> _constCatchClauses;
        std::vector<BranchSite> _constBranchSites;

        /// Where the branch hint section's payload lies, once one is read under
        /// Feature::BranchHinting; only the first such section is interpreted, and every later one
        /// is refused (CustomErrorCode::BranchHintDuplicateSection) with whatever hints it holds.
        struct BranchHintSection
        {
            std::size_t custom;        ///< Its index in Module::customs.
            std::size_t payloadOffset; ///< The module offset of its payload.
        };
        std::optional<BranchHintSection> _branchHintSection;
    };

    /// One non-custom section's decoder, at the index of its row in SectionEncodings.
    using SectionDecoder = std::expected<void, DecodeError> (ModuleDecoder::*)();

    /// The decoder of every row of SectionEncodings, in its order.
    constexpr auto SectionDecoders = std::to_array<SectionDecoder>({
        &ModuleDecoder::typeSection,
        &ModuleDecoder::importSection,
        &ModuleDecoder::functionSection,
        &ModuleDecoder::tableSection,
        &ModuleDecoder::memorySection,
        &ModuleDecoder::tagSection,
        &ModuleDecoder::globalSection,
        &ModuleDecoder::exportSection,
        &ModuleDecoder::startSection,
        &ModuleDecoder::elementSection,
        &ModuleDecoder::dataCountSection,
        &ModuleDecoder::codeSection,
        &ModuleDecoder::dataSection,
    });

    static_assert(SectionDecoders.size() == SectionEncodings.size(),
                  "SectionDecoders holds one decoder per row of SectionEncodings");

    /// A compact import encoding: the discriminator byte that takes the kind byte's place after an
    /// empty item name, and the decoder of the entry's remainder.
    struct ImportGroupingRow
    {
        uint8_t discriminator;                    ///< The byte, read as is and never as LEB128.
        ModuleDecoder::ImportGroupDecoder decode; ///< Reads the entry's remainder.
    };

    /// The compact import encodings, each available under Feature::CompactImports.
    constexpr auto CompactImportGroupings = std::to_array<ImportGroupingRow>({
        { .discriminator = 0x7F, .decode = &ModuleDecoder::readNamedTypesGroup },
        { .discriminator = 0x7E, .decode = &ModuleDecoder::readSharedTypeGroup },
    });

    std::expected<Module, DecodeError> ModuleDecoder::decode()
    {
        if (auto result = preamble(); !result)
            return std::unexpected { result.error() };

        // The rank in SectionEncodings of the last non-custom section read.
        auto lastRank = std::optional<std::size_t> {};
        while (auto const id = peekByte())
        {
            auto const idOffset = _reader.offset();
            std::ignore = readByte(); // id, peeked
            if (*id == CustomSectionId)
            {
                if (auto result = customSection(); !result)
                    return std::unexpected { result.error() };
                continue;
            }

            auto const row = std::ranges::find(SectionEncodings, *id, &SectionEncoding::id);
            if (row == SectionEncodings.end() || missingFeature(row->required))
                return std::unexpected { DecodeError {
                    DecodeErrorCode::MalformedSectionId,
                    idOffset,
                    std::nullopt,
                    row == SectionEncodings.end() ? std::nullopt : missingFeature(row->required) } };
            auto const rank = static_cast<std::size_t>(row - SectionEncodings.begin());
            if (lastRank && rank == *lastRank)
                return std::unexpected { DecodeError { DecodeErrorCode::DuplicateSection, idOffset } };
            if (lastRank && rank < *lastRank)
                return std::unexpected { DecodeError { DecodeErrorCode::SectionOutOfOrder, idOffset } };
            lastRank = rank;
            _lastSection = row->anchor;

            auto const size = _reader.readLength();
            if (!size)
                return std::unexpected { size.error() };
            auto const start = _reader.offset();
            if (auto result = (this->*SectionDecoders[rank])(); !result)
                return std::unexpected { result.error() };
            if (_reader.offset() != start + *size)
                return std::unexpected { DecodeError { DecodeErrorCode::SectionSizeMismatch, start } };
        }

        if (auto result = checkConsistency(); !result)
            return std::unexpected { result.error() };
        // Branch hints name code offsets, so they are read once the code section has been, even
        // though their section precedes it.
        if (_branchHintSection)
            decodeBranchHints(_module,
                              _module.customs[_branchHintSection->custom].bytes,
                              _branchHintSection->payloadOffset);
        return std::move(_module);
    }

    std::expected<void, DecodeError> ModuleDecoder::preamble()
    {
        auto const magic = _reader.readFixedU32();
        if (!magic)
            return std::unexpected { magic.error() };
        if (*magic != ModuleMagic)
            return std::unexpected { DecodeError { DecodeErrorCode::MagicHeaderNotDetected, 0 } };
        auto const version = _reader.readFixedU32();
        if (!version)
            return std::unexpected { version.error() };
        if (*version != BinaryVersion)
            return std::unexpected { DecodeError { DecodeErrorCode::UnknownBinaryVersion, 4 } };
        return {};
    }

    std::expected<void, DecodeError> ModuleDecoder::customSection()
    {
        auto const size = _reader.readLength();
        if (!size)
            return std::unexpected { size.error() };
        auto const start = _reader.offset();
        auto name = readName();
        if (!name)
            return std::unexpected { name.error() };
        // A name longer than the section leaves a negative payload, which the interpreter reports
        // as running out.
        auto const consumed = _reader.offset() - start;
        if (consumed > *size)
            return std::unexpected { DecodeError { DecodeErrorCode::UnexpectedEnd, _moduleSize } };
        if (*name == BranchHintSectionName && _features.has(Feature::BranchHinting))
        {
            if (_branchHintSection)
                _module.customErrors.emplace_back(CustomErrorCode::BranchHintDuplicateSection,
                                                  _reader.offset());
            else
                _branchHintSection =
                    BranchHintSection { .custom = _module.customs.size(), .payloadOffset = _reader.offset() };
        }
        return _reader.readBytes(*size - consumed).transform([&](std::span<std::byte const> payload) {
            _module.customs.push_back(
                CustomSection { .name = std::move(*name),
                                .bytes = std::vector<std::byte>(payload.begin(), payload.end()),
                                .after = _lastSection });
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::checkConsistency() const
    {
        // The interpreter checks these once the module is read, and reports them at its end.
        if (_module.functions.size() != _module.code.size())
            return std::unexpected { DecodeError { DecodeErrorCode::FunctionAndCodeSectionInconsistent,
                                                   _moduleSize } };
        if (_module.dataCount && *_module.dataCount != _module.data.size())
            return std::unexpected { DecodeError { DecodeErrorCode::DataCountAndDataSectionInconsistent,
                                                   _moduleSize } };
        // Code that names a data segment needs the data count section, so that a single pass can
        // validate it; initializers are not code here, as in the interpreter.
        if (!_module.dataCount && codeNamesDataSegment(_module))
            return std::unexpected { DecodeError { DecodeErrorCode::DataCountSectionRequired, _moduleSize } };
        return {};
    }

    std::expected<uint8_t, DecodeError> ModuleDecoder::readByte()
    {
        return _reader.readByte().transform([](std::byte byte) { return std::to_integer<uint8_t>(byte); });
    }

    std::expected<uint32_t, DecodeError> ModuleDecoder::readCount(uint32_t limit)
    {
        auto const countOffset = _reader.offset();
        return _reader.readLength().and_then(
            [countOffset, limit](uint32_t count) -> std::expected<uint32_t, DecodeError> {
                if (count > limit)
                    return std::unexpected { DecodeError { DecodeErrorCode::ImplementationLimitExceeded,
                                                           countOffset } };
                return count;
            });
    }

    std::expected<uint8_t, DecodeError> ModuleDecoder::readTypeByte()
    {
        // The grammar reads a type as an s7: a byte with its continuation bit set is a longer
        // encoding than seven bits allow, reported past that byte.
        return readByte().and_then([this](uint8_t byte) -> std::expected<uint8_t, DecodeError> {
            if ((byte & LebContinuation) != 0)
                return std::unexpected { DecodeError { DecodeErrorCode::IntegerRepresentationTooLong,
                                                       _reader.offset() } };
            return byte;
        });
    }

    std::expected<ValueType, DecodeError> ModuleDecoder::readTypeFrom(std::span<TypeEncoding const> encodings)
    {
        auto const typeOffset = _reader.offset();
        return readTypeByte().and_then([&](uint8_t byte) -> std::expected<ValueType, DecodeError> {
            auto const encoding = std::ranges::find(encodings, byte, &TypeEncoding::byte);
            if (encoding == encodings.end())
                return std::unexpected { DecodeError { DecodeErrorCode::MalformedReferenceType,
                                                       typeOffset } };
            if (auto const missing = missingFeature(encoding->required))
                return std::unexpected { DecodeError {
                    DecodeErrorCode::MalformedReferenceType, typeOffset, std::nullopt, missing } };
            if (encoding->form == TypeForm::Complete)
                return encoding->type;
            return readHeapType().transform([&](HeapType const& heap) {
                auto type = encoding->type;
                type.heap = heap;
                return type;
            });
        });
    }

    std::expected<HeapType, DecodeError> ModuleDecoder::readHeapType()
    {
        // The interpreter tries a type index first, then an abstract heap's one-byte code, each from
        // the heap type's start, and reports the second's error.
        auto const heapOffset = _reader.offset();
        if (_features.has(Feature::TypedFunctionReferences))
        {
            auto probe = _reader;
            // An s33 type index from 2^31 to 2^32 - 1 decodes here and fails validation as an unknown
            // type: the reference interpreter wraps the s33 to an i32 and calls it malformed, wasm-tools an
            // implementation limit. No module can have that many types (DecodeLimits::maxTypes), so no
            // valid module changes meaning, and no imported assertion tells the two apart.
            if (auto const index = probe.readS33(); index && *index >= 0)
            {
                _reader = probe;
                return HeapType { .kind = AbstractHeapType::Concrete,
                                  .typeIndex = static_cast<uint32_t>(*index) };
            }
        }
        else if (auto probe = _reader; probe.readS33().value_or(-1) >= 0)
        {
            // A type index, which only typed function references give a heap type: refused as the
            // byte it reads as without them, naming the proposal.
            return naming(readAbstractHeapType(heapOffset), Feature::TypedFunctionReferences);
        }
        return readAbstractHeapType(heapOffset);
    }

    std::expected<HeapType, DecodeError> ModuleDecoder::readAbstractHeapType(std::size_t heapOffset)
    {
        return readTypeByte().and_then([&](uint8_t byte) -> std::expected<HeapType, DecodeError> {
            auto const encoding = std::ranges::find(AbstractHeapEncodings, byte, &HeapEncoding::byte);
            if (encoding == AbstractHeapEncodings.end())
                return std::unexpected { DecodeError { DecodeErrorCode::MalformedReferenceType,
                                                       heapOffset } };
            if (auto const missing = missingFeature(encoding->required))
                return std::unexpected { DecodeError {
                    DecodeErrorCode::MalformedReferenceType, heapOffset, std::nullopt, missing } };
            return HeapType { .kind = encoding->kind, .typeIndex = 0 };
        });
    }

    std::expected<ValueType, DecodeError> ModuleDecoder::readValueType()
    {
        // An unknown value type is reported as the interpreter's last alternative, a reference
        // type, reports it.
        return readTypeFrom(ValueTypeEncodings);
    }

    std::expected<ValueType, DecodeError> ModuleDecoder::readRefType()
    {
        return readTypeFrom(RefTypeEncodings);
    }

    std::expected<std::vector<ValueType>, DecodeError> ModuleDecoder::readResultType(uint32_t limit)
    {
        auto types = std::vector<ValueType> {};
        return readVector(limit, types, [this](uint32_t) { return readValueType(); }).transform([&] {
            return std::move(types);
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::readRecursionGroup(uint32_t typesLeft)
    {
        auto const first = static_cast<uint32_t>(_module.types.size());
        auto const readOne = [this](uint32_t) {
            return readSubType();
        };
        auto read = std::expected<void, DecodeError> {};
        if (_features.has(Feature::GarbageCollection) && peekByte() == RecursionGroupForm)
        {
            std::ignore = readByte();
            read = readVector(typesLeft, _module.types, readOne);
        }
        else if (typesLeft == 0)
        {
            // A sub type standing alone is a group of one: past the limit unless a type is left.
            return std::unexpected { DecodeError { DecodeErrorCode::ImplementationLimitExceeded,
                                                   _reader.offset() } };
        }
        else
        {
            read =
                readSubType().transform([this](SubType type) { _module.types.push_back(std::move(type)); });
        }
        return read.transform([&] {
            _module.recursionGroups.push_back(RecursionGroup {
                .first = first, .count = static_cast<uint32_t>(_module.types.size()) - first });
        });
    }

    std::expected<SubType, DecodeError> ModuleDecoder::readSubType()
    {
        auto const form = peekByte();
        auto const finality = form == FinalSubTypeForm ? Finality::Final : Finality::Open;
        if (!_features.has(Feature::GarbageCollection)
            || (form != OpenSubTypeForm && form != FinalSubTypeForm))
            return readCompositeType().transform(
                [](CompositeType composite) { return SubType { .composite = std::move(composite) }; });
        std::ignore = readByte();
        auto supertypes = std::vector<uint32_t> {};
        if (auto read =
                readVector(_limits.maxSupertypes, supertypes, [this](uint32_t) { return _reader.readU32(); });
            !read)
            return std::unexpected { read.error() };
        return readCompositeType().transform([&](CompositeType composite) {
            auto type = SubType { .finality = finality, .composite = std::move(composite) };
            if (!supertypes.empty())
            {
                type.supertype = supertypes.front();
                type.furtherSupertypes.assign(supertypes.begin() + 1, supertypes.end());
            }
            return type;
        });
    }

    std::expected<CompositeType, DecodeError> ModuleDecoder::readCompositeType()
    {
        // Without GC only a function type's form is one; its error is the interpreter's for any other.
        auto const formOffset = _reader.offset();
        auto const form = readTypeByte();
        if (!form)
            return std::unexpected { form.error() };
        if (*form == FuncTypeForm)
            return readFuncType();
        if (!_features.has(Feature::GarbageCollection) || (*form != StructTypeForm && *form != ArrayTypeForm))
        {
            auto const isGarbageCollectionForm =
                std::ranges::find(GarbageCollectionTypeForms, *form) != GarbageCollectionTypeForms.end();
            return std::unexpected { DecodeError {
                DecodeErrorCode::MalformedFunctionType,
                formOffset,
                std::nullopt,
                isGarbageCollectionForm ? missingFeature(Feature::GarbageCollection) : std::nullopt } };
        }
        if (*form == ArrayTypeForm)
            return readFieldType().transform(
                [](FieldType element) -> CompositeType { return ArrayType { .element = element }; });
        auto structure = StructType {};
        return readVector(
                   _limits.maxStructFields, structure.fields, [this](uint32_t) { return readFieldType(); })
            .transform([&]() -> CompositeType { return std::move(structure); });
    }

    std::expected<FieldType, DecodeError> ModuleDecoder::readFieldType()
    {
        auto const storage = readStorageType();
        if (!storage)
            return std::unexpected { storage.error() };
        auto const mutabilityOffset = _reader.offset();
        return readByte().and_then([&](uint8_t mutability) -> std::expected<FieldType, DecodeError> {
            if (mutability != ImmutableGlobal && mutability != MutableGlobal)
                return std::unexpected { DecodeError { DecodeErrorCode::MalformedMutability,
                                                       mutabilityOffset } };
            return FieldType { .storage = *storage,
                               .mutability =
                                   mutability == MutableGlobal ? Mutability::Var : Mutability::Const };
        });
    }

    std::expected<StorageType, DecodeError> ModuleDecoder::readStorageType()
    {
        auto const packed = std::ranges::find(PackedTypeEncodings, peekByte(), &PackedTypeEncoding::byte);
        if (packed != PackedTypeEncodings.end())
        {
            std::ignore = readByte();
            return StorageType { .packed = packed->packed };
        }
        return readValueType().transform(
            [](ValueType const& value) { return StorageType { .value = value }; });
    }

    std::expected<FuncType, DecodeError> ModuleDecoder::readFuncType()
    {
        // The form byte, FuncTypeForm, is readCompositeType's.
        auto params = readResultType(_limits.maxParams);
        if (!params)
            return std::unexpected { params.error() };
        auto results = readResultType(_limits.maxResults);
        if (!results)
            return std::unexpected { results.error() };
        return FuncType { .params = std::move(*params), .results = std::move(*results) };
    }

    std::expected<EncodedLimits, DecodeError> ModuleDecoder::readLimits(LimitsOf of)
    {
        if (_limitsGrammar != LimitsGrammar::FlagBitU32)
            return readLimits3(of);
        // WebAssembly 2.0: flags 0x00, a minimum, or 0x01, a minimum and a maximum, read as a one-bit
        // LEB128, so a continuation bit over a valid flag is too long a representation; u32 bounds.
        auto const flagsOffset = _reader.offset();
        auto const flags = readByte();
        if (!flags)
            return std::unexpected { flags.error() };
        constexpr auto Continuation = uint8_t { 0x80 };
        if ((*flags & Continuation) != 0 && (*flags & ~Continuation) <= 0x01)
            return std::unexpected { DecodeError { DecodeErrorCode::IntegerRepresentationTooLong,
                                                   flagsOffset + 1 } };
        if (*flags > 0x01)
            return std::unexpected { DecodeError { DecodeErrorCode::LimitsFlagTooLarge,
                                                   flagsOffset,
                                                   std::nullopt,
                                                   limitsFlagFeature(*flags, of) } };
        return readBounds(LimitsFlagTable[*flags], [this] { return _reader.readU32(); })
            .transform([](Limits const& limits) { return EncodedLimits { .limits = limits }; });
    }

    std::expected<EncodedLimits, DecodeError> ModuleDecoder::readLimits3(LimitsOf of)
    {
        // The flags are a byte, a row of LimitsFlagTable whose proposals are on, and that a table
        // admits only without a page size and unshared; the bounds are u64s whatever the address type,
        // which the validator bounds (decode.ml's `limits u64`), or under threads alone u32s.
        auto const flagsOffset = _reader.offset();
        auto const flags = readByte();
        if (!flags)
            return std::unexpected { flags.error() };
        auto admitted = LimitsFlagTable | std::views::filter([this, of](LimitsFlagRow const& row) {
                            return _features.includes(row.required) && admits(of, row);
                        });
        auto const row = std::ranges::find(admitted, *flags, &LimitsFlagRow::flags);
        if (row == admitted.end())
            return std::unexpected { DecodeError { DecodeErrorCode::MalformedLimitsFlags,
                                                   flagsOffset,
                                                   std::nullopt,
                                                   limitsFlagFeature(*flags, of) } };
        auto const limits = _limitsGrammar == LimitsGrammar::FlagByteU64
                                ? readBounds(*row, [this] { return _reader.readU64(); })
                                : readBounds(*row, [this] { return _reader.readU32(); });
        if (!limits)
            return std::unexpected { limits.error() };
        if (row->pageSize == PageSizeField::Default)
            return EncodedLimits { .limits = *limits, .sharing = row->sharing };
        return readPageSizeLog2().transform([&](uint8_t pageSizeLog2) {
            return EncodedLimits { .limits = *limits, .pageSizeLog2 = pageSizeLog2, .sharing = row->sharing };
        });
    }

    std::expected<uint8_t, DecodeError> ModuleDecoder::readPageSizeLog2()
    {
        auto const offset = _reader.offset();
        auto const exponent = _reader.readU32();
        if (!exponent)
            return std::unexpected { exponent.error() };
        if (*exponent >= PageSizeLog2Limit)
            return std::unexpected { DecodeError { DecodeErrorCode::InvalidCustomPageSize, offset } };
        return static_cast<uint8_t>(*exponent);
    }

    template <typename ReadBound>
    std::expected<Limits, DecodeError> ModuleDecoder::readBounds(LimitsFlagRow const& row,
                                                                 ReadBound readBound)
    {
        auto const read = [&] {
            return readBound().transform_error([](DecodeError error) {
                if (error.code == DecodeErrorCode::IntegerTooLarge)
                    error.code = DecodeErrorCode::IntegerTooLargeForLimits;
                return error;
            });
        };
        auto const min = read();
        if (!min)
            return std::unexpected { min.error() };
        auto limits = Limits { .min = *min, .max = std::nullopt, .addressType = row.addressType };
        if (row.bound == LimitsBound::MinimumAndMaximum)
        {
            auto const max = read();
            if (!max)
                return std::unexpected { max.error() };
            limits.max = *max;
        }
        return limits;
    }

    std::expected<TableType, DecodeError> ModuleDecoder::readTableType()
    {
        auto const element = readRefType();
        if (!element)
            return std::unexpected { element.error() };
        return readLimits(LimitsOf::Table).transform([&](EncodedLimits const& encoded) {
            return TableType { .element = *element, .limits = encoded.limits };
        });
    }

    std::expected<Table, DecodeError> ModuleDecoder::readTable()
    {
        if (peekByte() != TableWithInitializer)
            return readTableType().transform(
                [](TableType const& type) { return Table { .type = type, .init = {} }; });
        // Without typed function references the byte reads as a reference type, which it is not: the
        // error the plain form reports at it, naming the proposal.
        if (!_features.has(Feature::TypedFunctionReferences))
            return std::unexpected { DecodeError { DecodeErrorCode::MalformedReferenceType,
                                                   _reader.offset(),
                                                   std::nullopt,
                                                   Feature::TypedFunctionReferences } };
        // The interpreter reads this form first and, when it fails, the plain one from the same
        // start, whose error it reports: 0x40 is no reference type.
        auto const formOffset = _reader.offset();
        std::ignore = readByte(); // TableWithInitializer, peeked
        auto table = expectZeroByte()
                         .and_then([this] { return readTableType(); })
                         .and_then([this](TableType const& type) {
                             return readConstExpr().transform([&](ConstExpr&& init) {
                                 return Table { .type = type, .init = std::move(init) };
                             });
                         });
        if (!table)
            return std::unexpected { DecodeError { DecodeErrorCode::MalformedReferenceType, formOffset } };
        return table;
    }

    std::expected<MemoryType, DecodeError> ModuleDecoder::readMemoryType()
    {
        return readLimits(LimitsOf::Memory).transform([](EncodedLimits const& encoded) {
            return MemoryType { .limits = encoded.limits,
                                .pageSizeLog2 = encoded.pageSizeLog2,
                                .sharing = encoded.sharing };
        });
    }

    std::expected<GlobalType, DecodeError> ModuleDecoder::readGlobalType()
    {
        auto const type = readValueType();
        if (!type)
            return std::unexpected { type.error() };
        auto const mutabilityOffset = _reader.offset();
        auto const mutability = readByte();
        if (!mutability)
            return std::unexpected { mutability.error() };
        if (*mutability != ImmutableGlobal && *mutability != MutableGlobal)
            return std::unexpected { DecodeError { DecodeErrorCode::MalformedMutability, mutabilityOffset } };
        return GlobalType { .type = *type,
                            .mutability =
                                *mutability == MutableGlobal ? Mutability::Var : Mutability::Const };
    }

    std::expected<ExternKind, DecodeError> ModuleDecoder::readExternKind(DecodeErrorCode malformed)
    {
        auto const kindOffset = _reader.offset();
        return readByte().and_then([&](uint8_t byte) -> std::expected<ExternKind, DecodeError> {
            if (std::size_t { byte } >= ExternKinds.size())
                return std::unexpected { DecodeError { malformed, kindOffset } };
            if (auto const missing = missingFeature(ExternKinds[byte].required))
                return std::unexpected { DecodeError { malformed, kindOffset, std::nullopt, missing } };
            return ExternKinds[byte].kind;
        });
    }

    std::expected<std::string, DecodeError> ModuleDecoder::readName()
    {
        return _reader.readName().transform([](std::string_view name) { return std::string { name }; });
    }

    std::expected<ConstExpr, DecodeError> ModuleDecoder::readConstExpr()
    {
        auto expression = ConstExpr {};
        _constBrTableLabels.clear();
        _constSelectTypes.clear();
        _constCatchClauses.clear();
        _constBranchSites.clear();
        return readExpression(CodeSink { .body = expression,
                                         .brTableLabels = _constBrTableLabels,
                                         .selectTypes = _constSelectTypes,
                                         .catchClauses = _constCatchClauses,
                                         .branchSites = _constBranchSites,
                                         .siteBase = _reader.offset() },
                              NoOffsets {})
            .transform([&] { return std::move(expression); });
    }

    std::optional<uint8_t> ModuleDecoder::peekByte() const
    {
        auto probe = _reader;
        auto const byte = probe.readByte();
        if (!byte)
            return std::nullopt;
        return std::to_integer<uint8_t>(*byte);
    }

    std::expected<void, DecodeError> ModuleDecoder::expectByte(uint8_t expected,
                                                               std::optional<Feature> proposal)
    {
        // A byte, not a LEB128: an overlong encoding of it is malformed.
        auto const byteOffset = _reader.offset();
        return readByte().and_then([&](uint8_t byte) -> std::expected<void, DecodeError> {
            if (byte != expected)
                return std::unexpected { DecodeError {
                    DecodeErrorCode::ZeroByteExpected, byteOffset, std::nullopt, missingFeature(proposal) } };
            return {};
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::readIndex(uint32_t& index)
    {
        return _reader.readU32().transform([&index](uint32_t value) { index = value; });
    }

    std::expected<void, DecodeError> ModuleDecoder::readMemoryIndex(uint32_t& index)
    {
        if (_features.has(MemoryIndexFeature))
            return readIndex(index);
        index = 0;
        return expectZeroByte(MemoryIndexFeature);
    }

    std::expected<void, DecodeError> ModuleDecoder::countImport(uint32_t& count,
                                                                uint32_t limit,
                                                                std::size_t offset)
    {
        if (count >= limit)
            return std::unexpected { DecodeError { DecodeErrorCode::ImplementationLimitExceeded, offset } };
        ++count;
        return {};
    }

    template <typename OnInstruction>
    std::expected<void, DecodeError> ModuleDecoder::readExpression(CodeSink sink, OnInstruction onInstruction)
    {
        // Reads instructions up to the end that closes the expression, as the interpreter's
        // instr_block and end_ do, but with an explicit stack of open blocks instead of recursion,
        // so that nesting depth costs heap, never native stack. A sequence stops at else or end;
        // only an if without an else yet continues at else, every other sequence expects end there.
        auto const elseCode = opcodeInfo(Opcode::Else).code;
        auto const endCode = opcodeInfo(Opcode::End).code;
        auto open = std::vector<OpenBlock> {};
        while (true)
        {
            auto const index = static_cast<uint32_t>(sink.body.size());
            onInstruction(_reader.offset());
            auto const next = peekByte();
            if (next == elseCode && !open.empty() && sink.body[open.back().opener].opcode == Opcode::If
                && !open.back().elseIndex)
            {
                std::ignore = readByte();
                open.back().elseIndex = index;
                sink.body.push_back(Instruction { .opcode = Opcode::Else });
                continue;
            }
            if (!next || next == elseCode || next == endCode)
            {
                auto const endOffset = _reader.offset();
                auto const byte = readByte();
                if (!byte)
                    return std::unexpected { byte.error() };
                if (*byte != endCode)
                    return std::unexpected { DecodeError { DecodeErrorCode::EndOpcodeExpected, endOffset } };
                sink.body.push_back(Instruction { .opcode = Opcode::End });
                if (open.empty())
                    return {};
                auto const block = open.back();
                open.pop_back();
                auto& opener = sink.body[block.opener];
                opener.endIndex = index;
                if (opener.opcode == Opcode::If)
                    opener.elseIndex = block.elseIndex.value_or(index);
                if (block.elseIndex)
                    sink.body[*block.elseIndex].endIndex = index;
                continue;
            }

            auto const instructionOffset = _reader.offset();
            auto const instruction = readInstruction(*next, sink);
            if (!instruction)
                return std::unexpected { instruction.error() };
            if (std::ranges::find(BranchSiteOpcodes, instruction->opcode) != BranchSiteOpcodes.end())
                sink.branchSites.push_back(
                    BranchSite { .instruction = index,
                                 .offset = static_cast<uint32_t>(instructionOffset - sink.siteBase) });
            if (opensBlock(opcodeInfo(instruction->opcode).immediate))
                open.push_back(OpenBlock { .opener = index, .elseIndex = std::nullopt });
            sink.body.push_back(*instruction);
        }
    }

    std::expected<Instruction, DecodeError> ModuleDecoder::readInstruction(uint8_t byte, CodeSink sink)
    {
        auto const opcodeOffset = _reader.offset();
        std::ignore = readByte(); // byte, peeked
        auto prefix = NoPrefix;
        auto code = uint32_t { byte };
        if (OpcodeByteRoles[byte] == OpcodeByteRole::Prefix)
        {
            auto const subOpcode = _reader.readU32();
            if (!subOpcode)
                return std::unexpected { subOpcode.error() };
            prefix = byte;
            code = *subOpcode;
        }
        auto const opcode = lookupOpcode(prefix, code);
        if (!opcode)
            return std::unexpected { DecodeError {
                DecodeErrorCode::IllegalOpcode, opcodeOffset, illegalOpcodeSubject(prefix, code) } };
        // An instruction of a disabled proposal is refused as the interpreter refuses an unknown one, but
        // names the feature that would decode it, so an embedder knows what to enable.
        if (auto const missing = firstMissingFeature(opcodeInfo(*opcode).required))
            return std::unexpected { DecodeError {
                DecodeErrorCode::IllegalOpcode, opcodeOffset, illegalOpcodeSubject(prefix, code), missing } };

        auto instruction = Instruction { .opcode = *opcode };
        return readImmediates(instruction, sink).transform([&] { return instruction; });
    }

    std::expected<void, DecodeError> ModuleDecoder::readImmediates(Instruction& instruction, CodeSink sink)
    {
        // One case per immediate shape, never per opcode: the opcode table names the shape.
        switch (opcodeInfo(instruction.opcode).immediate)
        {
            case ImmediateKind::None: return {};
            case ImmediateKind::ReservedByte: return expectZeroByte();
            case ImmediateKind::BlockType: return readBlockType(instruction);
            case ImmediateKind::LabelIndex:
            case ImmediateKind::FunctionIndex:
            case ImmediateKind::LocalIndex:
            case ImmediateKind::GlobalIndex:
            case ImmediateKind::TableIndex:
            case ImmediateKind::ElemIndex:
            case ImmediateKind::DataIndex:
            case ImmediateKind::TypeIndex:
            case ImmediateKind::TagIndex: return readIndex(instruction.a);
            case ImmediateKind::TryTable:
                return readBlockType(instruction).and_then([&] {
                    return readCatchClauses(instruction, sink);
                });
            case ImmediateKind::CallIndirect:
                // Before reference types the table index is the reserved zero byte, as memory
                // indices are before multi-memory; an overlong zero is malformed there.
                if (!_features.has(Feature::ReferenceTypes))
                    return readIndex(instruction.a).and_then([this] {
                        return expectZeroByte(Feature::ReferenceTypes);
                    });
                return readIndex(instruction.a).and_then([&] { return readIndex(instruction.b); });
            case ImmediateKind::TableCopy:
            case ImmediateKind::TableInit:
                return readIndex(instruction.a).and_then([&] { return readIndex(instruction.b); });
            case ImmediateKind::LabelTable: {
                auto const offset = sink.brTableLabels.size();
                return readVector(_limits.maxBrTableSize,
                                  sink.brTableLabels,
                                  [this](uint32_t) { return _reader.readU32(); })
                    .and_then([this] { return _reader.readU32(); })
                    .transform([&](uint32_t defaultLabel) {
                        sink.brTableLabels.push_back(defaultLabel);
                        instruction.a = static_cast<uint32_t>(offset);
                        instruction.b = static_cast<uint32_t>(sink.brTableLabels.size() - offset);
                    });
            }
            case ImmediateKind::SelectTypes: {
                auto const offset = sink.selectTypes.size();
                return readVector(Unlimited, sink.selectTypes, [this](uint32_t) { return readValueType(); })
                    .transform([&] {
                        instruction.a = static_cast<uint32_t>(offset);
                        instruction.b = static_cast<uint32_t>(sink.selectTypes.size() - offset);
                    });
            }
            case ImmediateKind::MemArg: return readMemArg(instruction);
            // The shared memarg reader first, so every rule of a memory argument holds here too.
            case ImmediateKind::MemArgLane:
                return readMemArg(instruction).and_then([&] { return readLane(instruction); });
            case ImmediateKind::LaneIndex: return readLane(instruction);
            case ImmediateKind::V128Const:
            case ImmediateKind::Shuffle: return readV128Literal(instruction);
            case ImmediateKind::MemoryIndex: return readMemoryIndex(instruction.a);
            case ImmediateKind::MemoryCopy:
                return readMemoryIndex(instruction.a).and_then([&] {
                    return readMemoryIndex(instruction.b);
                });
            case ImmediateKind::MemoryInit:
                return readIndex(instruction.a).and_then([&] { return readMemoryIndex(instruction.b); });
            case ImmediateKind::I32Const:
                return _reader.readS32().transform(
                    [&](int32_t value) { instruction.c = static_cast<uint32_t>(value); });
            case ImmediateKind::I64Const:
                return _reader.readS64().transform(
                    [&](int64_t value) { instruction.c = static_cast<uint64_t>(value); });
            case ImmediateKind::F32Const:
                return _reader.readFixedU32().transform([&](uint32_t bits) { instruction.c = bits; });
            case ImmediateKind::F64Const:
                return _reader.readFixedU64().transform([&](uint64_t bits) { instruction.c = bits; });
            case ImmediateKind::TypeField:
            case ImmediateKind::TypeLength:
            case ImmediateKind::TypeData:
            case ImmediateKind::TypeElement:
            case ImmediateKind::TypeType:
                return readIndex(instruction.a).and_then([&] { return readIndex(instruction.b); });
            case ImmediateKind::CastBranch: return readCastBranch(instruction);
            case ImmediateKind::HeapTypeNonNull:
                return readHeapType().transform([&](HeapType const& heap) {
                    instruction.type =
                        ValueType { .kind = ValueKind::Ref, .nullable = Nullable::No, .heap = heap };
                });
            case ImmediateKind::HeapType:
            case ImmediateKind::HeapTypeNullable: break; // read below the switch
        }
        return readHeapType().transform([&](HeapType const& heap) {
            instruction.type = ValueType { .kind = ValueKind::Ref, .nullable = Nullable::Yes, .heap = heap };
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::readCastBranch(Instruction& instruction)
    {
        // The flags are a byte, as the interpreter and wasm-tools read them, then the label, then the heap
        // types, each a reference type's with the nullability its flag bit gives.
        auto const flagsOffset = _reader.offset();
        auto const flags = readByte();
        if (!flags)
            return std::unexpected { flags.error() };
        if (std::size_t { *flags } >= CastFlagsEncodings.size())
            return std::unexpected { DecodeError { DecodeErrorCode::MalformedCastFlags, flagsOffset } };
        auto const& row = CastFlagsEncodings[*flags];
        auto const referenceTo = [](Nullable nullable, HeapType const& heap) {
            return ValueType { .kind = ValueKind::Ref, .nullable = nullable, .heap = heap };
        };
        return readIndex(instruction.a)
            .and_then([this] { return readHeapType(); })
            .and_then([&](HeapType const& source) {
                instruction.packCastSource(referenceTo(row.source, source));
                return readHeapType();
            })
            .transform([&](HeapType const& target) { instruction.type = referenceTo(row.target, target); });
    }

    std::expected<void, DecodeError> ModuleDecoder::readBlockType(Instruction& instruction)
    {
        // The interpreter tries three readings in turn, each from the same start: a non-negative
        // s33 type index (multi-value), the empty type 0x40, and a value type. Only the last one's
        // error is reported, so a negative s33 that names no value type is a malformed one.
        if (_features.has(Feature::MultiValue))
        {
            auto probe = _reader;
            // An s33 type index from 2^31 to 2^32 - 1 decodes here and fails validation as an unknown
            // type: the reference interpreter wraps the s33 to an i32 and calls it malformed, wasm-tools an
            // implementation limit. No module can have that many types (DecodeLimits::maxTypes), so no
            // valid module changes meaning, and no imported assertion tells the two apart.
            if (auto const index = probe.readS33(); index && *index >= 0)
            {
                _reader = probe;
                instruction.blockKind = BlockType::Kind::TypeIndex;
                instruction.a = static_cast<uint32_t>(*index);
                return {};
            }
        }
        if (peekByte() == EmptyBlockType)
        {
            std::ignore = readByte();
            instruction.blockKind = BlockType::Kind::Empty;
            return {};
        }
        auto const valueType = [&] {
            return readValueType().transform([&](ValueType const& type) {
                instruction.blockKind = BlockType::Kind::Value;
                instruction.type = type;
            });
        };
        // A type index, which only multi-value gives a block: refused as the value type it reads as
        // without it, naming the proposal.
        if (auto probe = _reader; probe.readS33().value_or(-1) >= 0)
            return naming(valueType(), Feature::MultiValue);
        return valueType();
    }

    std::expected<void, DecodeError> ModuleDecoder::readCatchClauses(Instruction& instruction, CodeSink sink)
    {
        auto const offset = sink.catchClauses.size();
        return readVector(
                   _limits.maxCatchClauses, sink.catchClauses, [this](uint32_t) { return readCatchClause(); })
            .transform([&] {
                instruction.c = offset;
                instruction.b = static_cast<uint32_t>(sink.catchClauses.size() - offset);
            });
    }

    std::expected<CatchClause, DecodeError> ModuleDecoder::readCatchClause()
    {
        auto const kindOffset = _reader.offset();
        auto const byte = readByte();
        if (!byte)
            return std::unexpected { byte.error() };
        // The error is built in place: moved in from a temporary, its disengaged optionals' unset
        // payloads are copied, which GCC's release build reports as maybe-uninitialized.
        if (std::size_t { *byte } >= CatchKinds.size())
            return std::expected<CatchClause, DecodeError> { std::unexpect,
                                                             DecodeErrorCode::MalformedCatchClause,
                                                             kindOffset };
        auto clause = CatchClause { .kind = CatchKinds[*byte], .tag = 0, .label = 0 };
        auto const tag =
            catchesByTag(clause.kind) ? readIndex(clause.tag) : std::expected<void, DecodeError> {};
        return tag.and_then([&] { return readIndex(clause.label); }).transform([&] { return clause; });
    }

    std::expected<uint32_t, DecodeError> ModuleDecoder::readTagType()
    {
        return expectByte(ExceptionAttribute).and_then([this] { return _reader.readU32(); });
    }

    std::expected<void, DecodeError> ModuleDecoder::readMemArg(Instruction& instruction)
    {
        auto const& grammar = _features.has(MemoryIndexFeature) ? MemArgGrammar3 : MemArgGrammar2;
        auto const flagsOffset = _reader.offset();
        auto const flags = _reader.readU32();
        if (!flags)
            return std::unexpected { flags.error() };
        if (*flags >= grammar.flagsLimit)
        {
            // Flags that announce a memory index, which only multi-memory reads, name it.
            auto const memoryIndex =
                *flags < MemArgGrammar3.flagsLimit && (*flags & MemArgGrammar3.memoryIndexBit) != 0;
            return std::unexpected { DecodeError {
                DecodeErrorCode::MalformedMemopFlags,
                grammar.errorAt == FlagsErrorPosition::FirstByte ? flagsOffset : _reader.offset() - 1,
                std::nullopt,
                memoryIndex ? missingFeature(MemoryIndexFeature) : std::nullopt } };
        }
        instruction.a = *flags & ~grammar.memoryIndexBit;
        instruction.b = 0;
        if ((*flags & grammar.memoryIndexBit) != 0)
            if (auto const memory = readIndex(instruction.b); !memory)
                return memory;
        // A memory64 offset is a u64; the validator bounds it by the memory's address type.
        if (_features.has(Feature::Memory64))
            return _reader.readU64().transform([&](uint64_t offset) { instruction.c = offset; });
        return _reader.readU32().transform([&](uint32_t offset) { instruction.c = offset; });
    }

    std::expected<void, DecodeError> ModuleDecoder::readV128Literal(Instruction& instruction)
    {
        return _reader.readBytes(16).transform([&](std::span<std::byte const> bytes) {
            auto& literal = _module.v128Literals.emplace_back();
            std::ranges::copy(bytes, literal.begin());
            instruction.a = static_cast<uint32_t>(_module.v128Literals.size() - 1);
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::readLane(Instruction& instruction)
    {
        return readByte().transform([&](uint8_t lane) { instruction.lane = lane; });
    }

    std::expected<void, DecodeError> ModuleDecoder::readImportEntry()
    {
        auto const entryOffset = _reader.offset();
        auto module = readName();
        if (!module)
            return std::unexpected { module.error() };
        auto name = readName();
        if (!name)
            return std::unexpected { name.error() };
        // One copy of the module name per entry, however many items a compact group gives it.
        auto const moduleIndex = static_cast<uint32_t>(_module.importModules.size());
        _module.importModules.push_back(std::move(*module));
        if (auto const group = readImportGrouping(*name))
            return (this->**group)(moduleIndex);
        return readExternType().and_then([&](Import&& import) {
            import.moduleIndex = moduleIndex;
            import.name = std::move(*name);
            return appendImport(std::move(import), entryOffset);
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::readNamedTypesGroup(uint32_t moduleIndex)
    {
        auto const count = readImportGroupCount();
        if (!count)
            return std::unexpected { count.error() };
        for ([[maybe_unused]] auto const item: std::views::iota(uint32_t { 0 }, *count))
        {
            auto const itemOffset = _reader.offset();
            auto name = readName();
            if (!name)
                return std::unexpected { name.error() };
            auto appended = readExternType().and_then([&](Import&& import) {
                import.moduleIndex = moduleIndex;
                import.name = std::move(*name);
                return appendImport(std::move(import), itemOffset);
            });
            if (!appended)
                return appended;
        }
        return {};
    }

    std::expected<void, DecodeError> ModuleDecoder::readSharedTypeGroup(uint32_t moduleIndex)
    {
        auto const shared = readExternType();
        if (!shared)
            return std::unexpected { shared.error() };
        auto const count = readImportGroupCount();
        if (!count)
            return std::unexpected { count.error() };
        for ([[maybe_unused]] auto const item: std::views::iota(uint32_t { 0 }, *count))
        {
            auto const itemOffset = _reader.offset();
            auto appended = readName().and_then([&](std::string&& name) {
                auto import = *shared;
                import.moduleIndex = moduleIndex;
                import.name = std::move(name);
                return appendImport(std::move(import), itemOffset);
            });
            if (!appended)
                return appended;
        }
        return {};
    }

    std::optional<ModuleDecoder::ImportGroupDecoder> ModuleDecoder::readImportGrouping(std::string_view name)
    {
        if (!name.empty() || !_features.has(Feature::CompactImports))
            return std::nullopt;
        // At the module's end nothing is peeked, which no discriminator equals.
        auto const row =
            std::ranges::find(CompactImportGroupings, peekByte(), &ImportGroupingRow::discriminator);
        if (row == CompactImportGroupings.end())
            return std::nullopt;
        std::ignore = readByte(); // the discriminator, peeked
        return row->decode;
    }

    std::expected<Import, DecodeError> ModuleDecoder::readExternType()
    {
        auto const kind = readExternKind(DecodeErrorCode::MalformedImportKind);
        if (!kind)
            return std::unexpected { kind.error() };
        auto import = Import {};
        import.kind = *kind;
        auto described = std::expected<void, DecodeError> {};
        switch (*kind)
        {
            case ExternKind::Func:
                described =
                    _reader.readU32().transform([&](uint32_t typeIndex) { import.typeIndex = typeIndex; });
                break;
            case ExternKind::Table:
                described = readTableType().transform([&](TableType const& table) { import.table = table; });
                break;
            case ExternKind::Memory:
                described =
                    readMemoryType().transform([&](MemoryType const& memory) { import.memory = memory; });
                break;
            case ExternKind::Global:
                described =
                    readGlobalType().transform([&](GlobalType const& global) { import.global = global; });
                break;
            case ExternKind::Tag:
                described =
                    readTagType().transform([&](uint32_t typeIndex) { import.typeIndex = typeIndex; });
                break;
        }
        return described.transform([&] { return std::move(import); });
    }

    std::expected<uint32_t, DecodeError> ModuleDecoder::readImportGroupCount()
    {
        // appendImport keeps the imports within the limit, so what is left of it cannot underflow.
        return readCount(_limits.maxImports - static_cast<uint32_t>(_module.imports.size()));
    }

    std::expected<void, DecodeError> ModuleDecoder::appendImport(Import import, std::size_t offset)
    {
        if (_module.imports.size() >= _limits.maxImports)
            return std::unexpected { DecodeError { DecodeErrorCode::ImplementationLimitExceeded, offset } };
        auto counted = std::expected<void, DecodeError> {};
        if (import.kind == ExternKind::Table)
            counted = countImport(_importedTables, _limits.maxTables, offset);
        else if (import.kind == ExternKind::Memory)
            counted = countImport(_importedMemories, _limits.maxMemories, offset);
        return counted.transform([&] { _module.imports.push_back(std::move(import)); });
    }

    std::expected<Global, DecodeError> ModuleDecoder::readGlobal()
    {
        auto const type = readGlobalType();
        if (!type)
            return std::unexpected { type.error() };
        return readConstExpr().transform(
            [&](ConstExpr&& init) { return Global { .type = *type, .init = std::move(init) }; });
    }

    std::expected<Export, DecodeError> ModuleDecoder::readExport()
    {
        auto name = readName();
        if (!name)
            return std::unexpected { name.error() };
        auto const kind = readExternKind(DecodeErrorCode::MalformedExportKind);
        if (!kind)
            return std::unexpected { kind.error() };
        return _reader.readU32().transform([&](uint32_t index) {
            return Export { .name = std::move(*name), .kind = *kind, .index = index };
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::typeSection()
    {
        // The count is of entries, each a recursion group; without GC every entry is a final function
        // type in a group of its own. Every group's types count towards maxTypes, which bounds the
        // entries too.
        auto const count = readCount(_limits.maxTypes);
        if (!count)
            return std::unexpected { count.error() };
        _module.recursionGroups.reserve(std::min<std::size_t>(*count, MaxUpFrontReservation));
        _module.types.reserve(std::min<std::size_t>(*count, MaxUpFrontReservation));
        for ([[maybe_unused]] auto const entry: std::views::iota(uint32_t { 0 }, *count))
            if (auto read =
                    readRecursionGroup(_limits.maxTypes - static_cast<uint32_t>(_module.types.size()));
                !read)
                return read;
        return {};
    }

    std::expected<void, DecodeError> ModuleDecoder::importSection()
    {
        // The count is of entries; a compact entry declares any number of imports, so each import
        // counts towards maxImports as it is appended. Entries are bounded by maxImports too.
        auto const count = readCount(_limits.maxImports);
        if (!count)
            return std::unexpected { count.error() };
        _module.imports.reserve(std::min<std::size_t>(*count, MaxUpFrontReservation));
        for ([[maybe_unused]] auto const entry: std::views::iota(uint32_t { 0 }, *count))
            if (auto read = readImportEntry(); !read)
                return read;
        return {};
    }

    std::expected<void, DecodeError> ModuleDecoder::functionSection()
    {
        return readVector(
            _limits.maxFunctions, _module.functions, [this](uint32_t) { return _reader.readU32(); });
    }

    std::expected<void, DecodeError> ModuleDecoder::tableSection()
    {
        // countImport keeps the imports within the limit, so what is left of it cannot underflow.
        return readVector(
            _limits.maxTables - _importedTables, _module.tables, [this](uint32_t) { return readTable(); });
    }

    std::expected<void, DecodeError> ModuleDecoder::memorySection()
    {
        // Bounded by what the imports left of maxMemories; the validator allows one before multi-memory.
        return readVector(_limits.maxMemories - _importedMemories, _module.memories, [this](uint32_t) {
            return readMemoryType();
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::tagSection()
    {
        return readVector(_limits.maxTags, _module.tags, [this](uint32_t) {
            return readTagType().transform([](uint32_t typeIndex) { return Tag { .typeIndex = typeIndex }; });
        });
    }

    std::expected<void, DecodeError> ModuleDecoder::globalSection()
    {
        return readVector(_limits.maxGlobals, _module.globals, [this](uint32_t) { return readGlobal(); });
    }

    std::expected<void, DecodeError> ModuleDecoder::exportSection()
    {
        return readVector(_limits.maxExports, _module.exports, [this](uint32_t) { return readExport(); });
    }

    std::expected<void, DecodeError> ModuleDecoder::startSection()
    {
        return _reader.readU32().transform([this](uint32_t index) { _module.start = index; });
    }

    std::expected<ElementSegment, DecodeError> ModuleDecoder::readElementSegment()
    {
        auto const flagsOffset = _reader.offset();
        auto const flags = _reader.readU32();
        if (!flags)
            return std::unexpected { flags.error() };
        if (*flags >= ElementForms.size() || missingFeature(ElementForms[*flags].required))
            return std::unexpected { DecodeError { DecodeErrorCode::MalformedElementSegmentKind,
                                                   flagsOffset,
                                                   std::nullopt,
                                                   *flags < ElementForms.size()
                                                       ? missingFeature(ElementForms[*flags].required)
                                                       : std::nullopt } };
        auto const& form = ElementForms[*flags];

        auto segment = ElementSegment {};
        segment.mode = form.mode;
        if (form.mode == SegmentMode::Active)
        {
            if (form.table == IndexEncoding::Explicit)
            {
                auto const table = _reader.readU32();
                if (!table)
                    return std::unexpected { table.error() };
                segment.table = *table;
            }
            auto offset = readConstExpr();
            if (!offset)
                return std::unexpected { offset.error() };
            segment.offset = std::move(*offset);
        }
        // Function indices are (ref func)s, as WebAssembly 3.0 types them; a funcref in 2.0, of
        // which (ref func) is a subtype, so the one type serves both.
        segment.type = form.items == ItemEncoding::FunctionIndices ? NonNullFuncRef : FuncRef;
        switch (form.type)
        {
            case ElementTypeEncoding::Implicit: break;
            case ElementTypeEncoding::ElemKind: {
                auto const kindOffset = _reader.offset();
                auto const kind = readByte();
                if (!kind)
                    return std::unexpected { kind.error() };
                if (*kind != FuncElementKind)
                    return std::unexpected { DecodeError { DecodeErrorCode::MalformedElementKind,
                                                           kindOffset } };
                break;
            }
            case ElementTypeEncoding::RefType: {
                auto const type = readRefType();
                if (!type)
                    return std::unexpected { type.error() };
                segment.type = *type;
                break;
            }
        }

        auto items = std::expected<void, DecodeError> {};
        switch (form.items)
        {
            case ItemEncoding::Expressions:
                items = readVector(_limits.maxElementItems,
                                   segment.items.emplace<std::vector<ConstExpr>>(),
                                   [this](uint32_t) { return readConstExpr(); });
                break;
            case ItemEncoding::FunctionIndices:
                items = readVector(_limits.maxElementItems,
                                   segment.items.emplace<std::vector<uint32_t>>(),
                                   [this](uint32_t) { return _reader.readU32(); });
                break;
        }
        return items.transform([&] { return std::move(segment); });
    }

    std::expected<void, DecodeError> ModuleDecoder::elementSection()
    {
        return readVector(
            _limits.maxElementSegments, _module.elements, [this](uint32_t) { return readElementSegment(); });
    }

    std::expected<void, DecodeError> ModuleDecoder::dataCountSection()
    {
        return _reader.readU32().transform([this](uint32_t count) { _module.dataCount = count; });
    }

    std::expected<ModuleDecoder::Locals, DecodeError> ModuleDecoder::readLocals()
    {
        // Every run is read before the total is checked, as the interpreter does. The runs are
        // kept, never expanded (see localType).
        auto const localsOffset = _reader.offset();
        auto runs = std::vector<LocalRun> {};
        auto const read =
            readVector(Unlimited, runs, [this](uint32_t) -> std::expected<LocalRun, DecodeError> {
                auto const count = _reader.readU32();
                if (!count)
                    return std::unexpected { count.error() };
                return readValueType().transform(
                    [&](ValueType const& type) { return LocalRun { .count = *count, .type = type }; });
            });
        if (!read)
            return std::unexpected { read.error() };
        auto total = uint64_t { 0 };
        for (auto const& run: runs)
            total += run.count;
        if (total > std::numeric_limits<uint32_t>::max())
            return std::unexpected { DecodeError { DecodeErrorCode::LocalCountOverflow, localsOffset } };
        if (total > _limits.maxLocals)
            return std::unexpected { DecodeError { DecodeErrorCode::TooManyLocals, localsOffset } };

        return Locals { .runs = std::move(runs), .count = static_cast<uint32_t>(total) };
    }

    std::expected<Function, DecodeError> ModuleDecoder::readFunction(uint32_t index)
    {
        auto const sizeOffset = _reader.offset();
        auto const size = _reader.readLength();
        if (!size)
            return std::unexpected { size.error() };
        if (*size > _limits.maxFunctionBodySize)
            return std::unexpected { DecodeError { DecodeErrorCode::ImplementationLimitExceeded,
                                                   sizeOffset } };
        auto const start = _reader.offset();
        auto const end = start + *size;

        // start is also where the locals declaration begins, which branch site offsets count from.
        auto locals = readLocals();
        if (!locals)
            return std::unexpected { locals.error() };
        auto function = Function {
            .typeIndex = index < _module.functions.size() ? _module.functions[index] : 0,
            .locals = std::move(locals->runs),
            .localCount = locals->count,
            .body = {},
            .bodyOffset = _reader.offset(),
            .instructionOffsets = {},
            .brTableLabels = {},
            .selectTypes = {},
            .catchClauses = {},
            .branchSites = {},
        };
        // The body is read from the module's stream, not from its declared bytes: one whose end
        // lies elsewhere reads on, or stops short, and then mismatches its size, as in the
        // interpreter.
        auto const sink = CodeSink { .body = function.body,
                                     .brTableLabels = function.brTableLabels,
                                     .selectTypes = function.selectTypes,
                                     .catchClauses = function.catchClauses,
                                     .branchSites = function.branchSites,
                                     .siteBase = start };
        auto const record = [&function](std::size_t offset) {
            function.instructionOffsets.push_back(static_cast<uint32_t>(offset));
        };
        auto const body = _offsets == InstructionOffsets::Recorded ? readExpression(sink, record)
                                                                   : readExpression(sink, NoOffsets {});
        if (!body)
            return std::unexpected { body.error() };
        if (_reader.offset() != end)
            return std::unexpected { DecodeError { DecodeErrorCode::SectionSizeMismatch, start } };
        return function;
    }

    std::expected<void, DecodeError> ModuleDecoder::codeSection()
    {
        // decodeModule() refused a module whose offsets exceed 32 bits.
        if (_offsets == InstructionOffsets::Recorded)
            _module.codeSectionOffset = static_cast<uint32_t>(_reader.offset());
        return readVector(
            _limits.maxFunctions, _module.code, [this](uint32_t index) { return readFunction(index); });
    }

    std::expected<DataSegment, DecodeError> ModuleDecoder::readDataSegment()
    {
        auto const flagsOffset = _reader.offset();
        auto const flags = _reader.readU32();
        if (!flags)
            return std::unexpected { flags.error() };
        if (*flags >= DataForms.size() || missingFeature(DataForms[*flags].required))
            return std::unexpected { DecodeError {
                DecodeErrorCode::MalformedDataSegmentKind,
                flagsOffset,
                std::nullopt,
                *flags < DataForms.size() ? missingFeature(DataForms[*flags].required) : std::nullopt } };
        auto const& form = DataForms[*flags];

        auto segment = DataSegment {};
        segment.mode = form.mode;
        if (form.mode == SegmentMode::Active)
        {
            if (form.memory == IndexEncoding::Explicit)
            {
                auto const memory = _reader.readU32();
                if (!memory)
                    return std::unexpected { memory.error() };
                segment.memory = *memory;
            }
            auto offset = readConstExpr();
            if (!offset)
                return std::unexpected { offset.error() };
            segment.offset = std::move(*offset);
        }
        auto const size = _reader.readLength();
        if (!size)
            return std::unexpected { size.error() };
        auto const bytes = _reader.readBytes(*size);
        if (!bytes)
            return std::unexpected { bytes.error() };
        segment.bytes.assign(bytes->begin(), bytes->end());
        return segment;
    }

    std::expected<void, DecodeError> ModuleDecoder::dataSection()
    {
        return readVector(
            _limits.maxDataSegments, _module.data, [this](uint32_t) { return readDataSegment(); });
    }

} // namespace

std::expected<Module, DecodeError> decodeModule(std::span<std::byte const> bytes,
                                                FeatureSet const& features,
                                                DecodeLimits const& limits,
                                                InstructionOffsets offsets)
{
    // The one place a FeatureSet enters the engine; every later part takes the set decoding used.
    if (auto const closed = features.checkPrerequisites(); !closed)
        return std::unexpected { DecodeError {
            DecodeErrorCode::MissingFeaturePrerequisite, 0, prerequisiteSubject(closed.error()) } };
    if (offsets == InstructionOffsets::Recorded && !std::in_range<uint32_t>(bytes.size()))
        return std::unexpected { DecodeError { DecodeErrorCode::ImplementationLimitExceeded, 0 } };
    return ModuleDecoder { bytes, features, limits, offsets }.decode();
}

namespace
{
    /// Reads one embedded item with @p read from where @p reader stands, advancing @p reader past it
    /// when it decodes.
    template <typename Read>
    [[nodiscard]] auto decodeEmbedded(ByteReader& reader,
                                      FeatureSet const& features,
                                      DecodeLimits const& limits,
                                      Read read) -> decltype(read(std::declval<ModuleDecoder&>()))
    {
        if (auto const closed = features.checkPrerequisites(); !closed)
            return std::unexpected { DecodeError { DecodeErrorCode::MissingFeaturePrerequisite,
                                                   reader.offset(),
                                                   prerequisiteSubject(closed.error()) } };
        auto decoder = ModuleDecoder { reader, features, limits, InstructionOffsets::Omitted };
        auto item = read(decoder);
        if (item)
            reader = decoder.reader();
        return item;
    }
} // namespace

std::expected<FuncType, DecodeError> decodeEmbeddedFuncType(ByteReader& reader,
                                                            FeatureSet const& features,
                                                            DecodeLimits const& limits)
{
    return decodeEmbedded(
        reader, features, limits, [](ModuleDecoder& decoder) { return decoder.embeddedFuncType(); });
}

std::expected<ValueType, DecodeError> decodeEmbeddedValueType(ByteReader& reader,
                                                              FeatureSet const& features,
                                                              DecodeLimits const& limits)
{
    return decodeEmbedded(
        reader, features, limits, [](ModuleDecoder& decoder) { return decoder.embeddedValueType(); });
}

std::expected<Import, DecodeError> decodeEmbeddedExternType(ByteReader& reader,
                                                            FeatureSet const& features,
                                                            DecodeLimits const& limits)
{
    return decodeEmbedded(
        reader, features, limits, [](ModuleDecoder& decoder) { return decoder.embeddedExternType(); });
}

} // namespace isoline::binary
