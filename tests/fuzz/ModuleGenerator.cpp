// SPDX-License-Identifier: Apache-2.0
#include "ModuleGenerator.hpp"

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Entropy.hpp"
#include "GarbageCollectionProgram.hpp"
#include <isoline/Features.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/numerics/CanonicalNan.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdLanes.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::fuzz
{

namespace
{

    using binary::ValueType;
    using Bytes = std::vector<uint8_t>;

    // ---------------------------------------------------------------------------------------------------------------
    // The module's layout: what every generated module defines, at fixed indices

    /// The value types the generator writes: every type a local, a global, a block or a function signature
    /// has.
    constexpr auto ValueTypes = std::to_array<ValueType>({
        binary::I32,
        binary::I64,
        binary::F32,
        binary::F64,
        binary::V128,
        binary::FuncRef,
        binary::ExternRef,
        binary::ExnRef,
    });

    /// The types an untyped select takes: numbers and vectors.
    constexpr auto SelectableTypes = std::to_array<ValueType>({
        binary::I32,
        binary::I64,
        binary::F32,
        binary::F64,
        binary::V128,
    });

    /// The reference types: what ref.null, ref.is_null and the br_on_* snippets take.
    constexpr auto ReferenceTypes =
        std::to_array<ValueType>({ binary::FuncRef, binary::ExternRef, binary::ExnRef });

    /// A value type that needs a feature: a mode without it leaves the type out of every list above, its
    /// globals and locals, and the fixed types.
    struct ValueTypeFeature
    {
        ValueType type;  ///< The type.
        Feature feature; ///< The feature it needs.
    };
    constexpr auto ValueTypeFeatures = std::to_array<ValueTypeFeature>({
        { .type = binary::V128, .feature = Feature::Simd },
        { .type = binary::ExnRef, .feature = Feature::ExceptionHandling },
    });

    /// Whether a module of @p features may have values of @p type.
    [[nodiscard]] bool hasType(FeatureSet features, ValueType const& type)
    {
        return std::ranges::none_of(ValueTypeFeatures, [&](ValueTypeFeature const& row) {
            return row.type == type && !features.has(row.feature);
        });
    }

    /// The types of @p types a module of @p features may have, in their order.
    [[nodiscard]] std::vector<ValueType> typesWithin(std::span<ValueType const> types, FeatureSet features)
    {
        auto within = std::vector<ValueType> {};
        for (auto const& type: types)
            if (hasType(features, type))
                within.push_back(type);
        return within;
    }

    /// The fixed function types, at these indices of the type section; the random ones follow them.
    constexpr auto EmptyType = uint32_t { 0 };      ///< [] -> []: tag 0, and the program shapes' entries.
    constexpr auto TagPayloadType = uint32_t { 1 }; ///< [i32] -> []: tag 1, and the deep unwind's worker.
    constexpr auto HostType = uint32_t { 2 };       ///< [i32 i64] -> [i32]: the import `host`.
    constexpr auto ReenterType = uint32_t { 3 };    ///< [i32] -> [i32]: the import `reenter`.
    constexpr auto CaughtRefType = uint32_t { 4 };  ///< [] -> [i32 exnref]: the label of catch_ref of tag 1.
    constexpr auto FirstRandomType = uint32_t { 5 };

    /// The most random function types, and their most parameters and results.
    constexpr auto MaxRandomTypes = uint32_t { 4 };
    constexpr auto MaxParams = uint32_t { 3 };
    constexpr auto MaxResults = uint32_t { 2 };

    /// The function types of the fixed indices, in order, each without the value types @p features does not
    /// have (CaughtRefType's exnref without exception handling).
    [[nodiscard]] std::vector<binary::FuncType> fixedTypes(FeatureSet features)
    {
        using binary::ExnRef;
        using binary::I32;
        using binary::I64;
        return {
            binary::FuncType {},
            binary::FuncType { .params = { I32 }, .results = {} },
            binary::FuncType { .params = { I32, I64 }, .results = { I32 } },
            binary::FuncType { .params = { I32 }, .results = { I32 } },
            binary::FuncType { .params = {}, .results = typesWithin(std::array { I32, ExnRef }, features) },
        };
    }

    /// The function types of the host imports, by import index.
    constexpr auto HostImportTypes = std::to_array<uint32_t>({ HostType, ReenterType });
    static_assert(HostImportTypes.size() == HostImports.size(), "every host import has its type");

    /// The tables a module defines: table 0 holds every function, table 1 is of host references. The consumer
    /// of a linked pair has the provider's function table before them (Layout::tables).
    constexpr auto FunctionTable = uint32_t { 0 };
    /// Each defined table's element type, in order.
    constexpr auto TableElements = std::to_array<ValueType>({ binary::FuncRef, binary::ExternRef });
    constexpr auto ExternTableSize = uint64_t { 4 };
    constexpr auto TableGrowth = uint64_t { 8 };

    /// One memory of the module: its address type, its pages and their size.
    struct MemoryRow
    {
        binary::AddressType addressType; ///< The type its addresses take.
        uint64_t minPages;               ///< Its initial size.
        uint64_t maxPages;               ///< The most it grows to.
        uint8_t pageSizeLog2;            ///< Its page size, log2 (custom page sizes).

        /// Its initial size in bytes.
        [[nodiscard]] constexpr uint64_t minBytes() const noexcept { return minPages << pageSizeLog2; }
    };

    /// The memories, by memory index: memory 0 is the cached one, memory 1 a 64-bit one, memory 2 one of
    /// 1-byte pages.
    constexpr auto Memories = std::to_array<MemoryRow>({
        { .addressType = binary::AddressType::I32,
          .minPages = 1,
          .maxPages = 4,
          .pageSizeLog2 = binary::DefaultPageSizeLog2 },
        { .addressType = binary::AddressType::I64,
          .minPages = 1,
          .maxPages = 2,
          .pageSizeLog2 = binary::DefaultPageSizeLog2 },
        { .addressType = binary::AddressType::I32, .minPages = 4'096, .maxPages = 65'536, .pageSizeLog2 = 0 },
    });

    /// An edge seed of an address (AccessEdges::Biased): where an access of size bytes lies in a memory of
    /// `bytes` bytes.
    enum class AddressEdge : uint8_t
    {
        LastAccess,  ///< bytes − size: the last access within the memory.
        Straddling,  ///< bytes − size + 1: an access straddling the end, of which no byte may be written.
        End,         ///< bytes: the first access wholly past the end.
        AddressTop,  ///< The largest address: 2^32 − 1, or 2^64 − 1 for a 64-bit memory.
        WrappedWord, ///< An in-bounds index wrapped to i32 from an i64 whose upper word is not zero.
    };
    constexpr auto AddressEdges = std::to_array<AddressEdge>({ AddressEdge::LastAccess,
                                                               AddressEdge::Straddling,
                                                               AddressEdge::End,
                                                               AddressEdge::AddressTop,
                                                               AddressEdge::WrappedWord });

    /// An edge seed of a static offset (AccessEdges::Biased), relative to a published layout's guard.
    enum class OffsetEdge : uint8_t
    {
        GuardLessSize, ///< guard − size: the largest offset guard-page code folds into its fault.
        Guard,         ///< guard: the smallest it checks explicitly.
    };
    constexpr auto OffsetEdges = std::to_array<OffsetEdge>({ OffsetEdge::GuardLessSize, OffsetEdge::Guard });

    /// What an access's operands are made for: its memory, and how many bytes it accesses at its address (1
    /// for a bulk operation's).
    struct AccessTarget
    {
        uint32_t memory = 0;      ///< The memory index.
        uint32_t accessBytes = 1; ///< The bytes it accesses.
        /// Its static offset, when drawn before its address (AccessEdges::Biased): what an edge address
        /// subtracts. None for a bulk operation's, and for every access of AccessEdges::Rare.
        std::optional<uint64_t> offset {};
    };

    /// The tags, by tag index: their function types.
    constexpr auto Tags = std::to_array<uint32_t>({ EmptyType, TagPayloadType });

    /// The feature the tags need: a mode without it defines none.
    constexpr auto TagFeature = Feature::ExceptionHandling;

    /// The element segments: 0 is active in table 0, 1 is passive; both list every function.
    constexpr auto ElementSegments = uint32_t { 2 };

    /// The data segments: 0 is active in memory 0, 1 is passive; each of at most MaxDataBytes.
    constexpr auto DataSegments = uint32_t { 2 };
    constexpr auto MaxDataBytes = uint32_t { 32 };

    /// The loop counters a random function declares: a loop is opened only while one is free.
    constexpr auto MaxLoopCounters = uint32_t { 32 };

    /// The tests of a loop's back edge besides the plain `br_if` on its counter: each is "counter is not
    /// zero", a comparison with 0 that the interpreter fuses with the br_if. The head counts down from a
    /// positive count and leaves at zero, so the counter is never negative here.
    constexpr auto BackEdgeComparisons = std::to_array<uint8_t>({
        0x47, // i32.ne
        0x4B, // i32.gt_u
        0x4A, // i32.gt_s
    });

    /// The most instructions a loop's back edge takes: local.get, i32.const 0, a comparison and br_if.
    constexpr auto MaxBackEdgeInstructions = uint64_t { 4 };

    /// The most values the generator keeps on one block's stack before it drops one.
    constexpr auto MaxOperandHeight = std::size_t { 8 };

    /// The most labels of a br_table besides its default.
    constexpr auto MaxBranchTableLabels = uint32_t { 8 };

    /// The most catch clauses of a try_table.
    constexpr auto MaxCatchClauses = uint32_t { 3 };

    /// The longest encoding of one instruction the generator writes: a br_table of MaxBranchTableLabels
    /// labels and its default, each a u32 of at most 5 bytes, after its opcode and count.
    constexpr auto MaxInstructionBytes = uint64_t { 2 + ((MaxBranchTableLabels + 1) * 5) };
    static_assert(MaxInstructionBytes >= 2 + 16,
                  "v128.const and i8x16.shuffle: a prefixed opcode and 16 bytes");

    /// What closing an empty function body writes at most under @p nans: its results, made, and each
    /// canonicalized under NanPolicy::Canonicalize.
    [[nodiscard]] constexpr uint64_t functionCloseInstructions(NanPolicy nans) noexcept
    {
        auto const perResult = nans == NanPolicy::Canonicalize ? 1 + NanCanonicalizationInstructions : 1;
        return (uint64_t { 2 } * MaxResults * perResult) + 1;
    }

    /// The edge values of each number type, which a constant is one of a quarter of the time.
    constexpr auto I32Edges = std::to_array<uint64_t>({
        0,           1,           2,           7,           8,           15,     16,       31,
        32,          33,          63,          64,          0x7F,        0x80,   0xFF,     0x100,
        0x7FFF,      0x8000,      0xFFF0,      0xFFF8,      0xFFFC,      0xFFFF, 0x1'0000, 0x1'0001,
        0x7FFF'FFFF, 0x8000'0000, 0x8000'0001, 0xFFFF'FFFE, 0xFFFF'FFFF,
    });
    constexpr auto I64Edges = std::to_array<uint64_t>({
        0,
        1,
        63,
        64,
        0xFFFF,
        0x1'0000,
        0x7FFF'FFFF,
        0x8000'0000,
        0xFFFF'FFFF,
        0x1'0000'0000,
        0x7FFF'FFFF'FFFF'FFFF,
        0x8000'0000'0000'0000,
        0x8000'0000'0000'0001,
        0xFFFF'FFFF'FFFF'FFFE,
        0xFFFF'FFFF'FFFF'FFFF,
    });
    /// Float edges as their bits: zeros, ones, infinities, quiet and signalling NaNs of either sign, the
    /// smallest subnormal, and the bounds of the conversions to integers.
    constexpr auto F32Edges = std::to_array<uint64_t>({
        0x0000'0000,
        0x8000'0000,
        0x3F80'0000,
        0xBF80'0000,
        0x7F80'0000,
        0xFF80'0000,
        0x7FC0'0000,
        0xFFC0'0000,
        0x7FA0'0000,
        0xFFA0'0001,
        0x0000'0001,
        0x4F00'0000,
        0xCF00'0000,
        0x5F00'0000,
        0xDF00'0000,
        0x7F7F'FFFF,
    });
    constexpr auto F64Edges = std::to_array<uint64_t>({
        0x0000'0000'0000'0000,
        0x8000'0000'0000'0000,
        0x3FF0'0000'0000'0000,
        0xBFF0'0000'0000'0000,
        0x7FF0'0000'0000'0000,
        0xFFF0'0000'0000'0000,
        0x7FF8'0000'0000'0000,
        0xFFF8'0000'0000'0000,
        0x7FF4'0000'0000'0000,
        0xFFF4'0000'0000'0001,
        0x0000'0000'0000'0001,
        0x41E0'0000'0000'0000,
        0xC1E0'0000'0000'0000,
        0x43E0'0000'0000'0000,
        0xC3E0'0000'0000'0000,
        0x7FEF'FFFF'FFFF'FFFF,
    });

    /// The lanes of a SIMD lane instruction, by the shape its name starts with.
    struct LaneShapeRow
    {
        std::string_view prefix; ///< The shape: "i8x16.", ….
        uint32_t lanes;          ///< Its lanes.
    };
    constexpr auto LaneShapes = std::to_array<LaneShapeRow>({
        { .prefix = "i8x16.", .lanes = 16 },
        { .prefix = "i16x8.", .lanes = 8 },
        { .prefix = "i32x4.", .lanes = 4 },
        { .prefix = "i64x2.", .lanes = 2 },
        { .prefix = "f32x4.", .lanes = 4 },
        { .prefix = "f64x2.", .lanes = 2 },
    });

    /// The lanes @p row's lane index chooses from.
    [[nodiscard]] uint32_t lanesOf(binary::OpcodeInfo const& row)
    {
        if (auto const* access = binary::memoryAccessOf(row.opcode))
            return 16 / access->width;
        auto const shape = std::ranges::find_if(
            LaneShapes, [&](LaneShapeRow const& shape) { return row.text.starts_with(shape.prefix); });
        Require(shape != LaneShapes.end());
        return shape->lanes;
    }

    /// A slot of a table of functions that holds a function of a known type once a linked pair is
    /// instantiated.
    struct AimedSlot
    {
        uint32_t table = 0;     ///< The table.
        uint32_t slot = 0;      ///< The slot.
        uint32_t typeIndex = 0; ///< The function's type.
    };

    /// What a generated module's functions and tables are, by index, imports first.
    struct Layout
    {
        std::vector<binary::FuncType> types; ///< The type section.
        std::vector<uint32_t> functionTypes; ///< Each function's type index, by function index.
        /// Each table's element type, by table index.
        std::vector<ValueType> tables { TableElements.begin(), TableElements.end() };
        std::vector<uint32_t> functionTables { FunctionTable }; ///< The tables of functions; its own last.
        /// The slots three in four of a linked module's indirect calls aim at, as a drawn index and a drawn
        /// type seldom name a function of that type: those through which a call crosses. None of a module of
        /// no pair, whose indirect calls take the entropy they did before there were pairs.
        std::vector<AimedSlot> aimedSlots {};

        [[nodiscard]] binary::FuncType const& typeOf(uint32_t function) const
        {
            return types[functionTypes[function]];
        }
        [[nodiscard]] uint32_t functionCount() const { return static_cast<uint32_t>(functionTypes.size()); }
    };

    /// The number types: what Wasmtime's command line passes as arguments.
    constexpr auto NumberTypes =
        std::to_array<ValueType>({ binary::I32, binary::I64, binary::F32, binary::F64 });

    /// What a GeneratorMode makes: the host imports, the types a random function takes and returns, and the
    /// features its modules use.
    struct ModeRow
    {
        GeneratorMode mode;
        std::span<HostImport const> imports;
        std::span<ValueType const> params;  ///< Those of them its features have.
        std::span<ValueType const> results; ///< Those of them its features have.
        FeatureSet features;                ///< Its features, unless its limits name them.
        /// The member of GeneratorLimits that names its features in place of @c features, for a mode whose
        /// live set follows the compiler's feature table, so that a pinned input keeps its own; none for a
        /// mode whose set follows no table.
        FeatureSet GeneratorLimits::* limitsFeatures = nullptr;
    };

    /// Every GeneratorMode, in enumerator order.
    constexpr auto ModeRows = std::to_array<ModeRow>({
        { .mode = GeneratorMode::Harness,
          .imports = HostImports,
          .params = ValueTypes,
          .results = ValueTypes,
          .features = NonGcGeneratorFeatures,
          .limitsFeatures = nullptr },
        { .mode = GeneratorMode::Oracle,
          .imports = {},
          .params = NumberTypes,
          .results = SelectableTypes,
          .features = NonGcGeneratorFeatures,
          .limitsFeatures = nullptr },
        { .mode = GeneratorMode::Compiled,
          .imports = HostImports,
          .params = ValueTypes,
          .results = ValueTypes,
          .features = CompiledGeneratorFeatures,
          .limitsFeatures = &GeneratorLimits::compiledFeatures },
        { .mode = GeneratorMode::GarbageCollection,
          .imports = {},
          .params = NumberTypes,
          .results = SelectableTypes,
          .features = GeneratorFeatures,
          .limitsFeatures = nullptr },
    });
    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, ModeRows.size()),
                                      [](std::size_t index) {
                                          return std::to_underlying(ModeRows[index].mode) == index;
                                      }),
                  "ModeRows holds one row per GeneratorMode, at the index of its enumerator");
    static_assert(std::ranges::all_of(ModeRows,
                                      [](ModeRow const& row) {
                                          return GeneratorFeatures.includes(row.features);
                                      }),
                  "every mode's features are within GeneratorFeatures, which the harness loads with");

    /// A random function type, of @p params and @p results.
    [[nodiscard]] binary::FuncType randomType(Entropy& entropy,
                                              std::span<ValueType const> params,
                                              std::span<ValueType const> results)
    {
        auto type = binary::FuncType {};
        for ([[maybe_unused]] auto const index:
             std::views::iota(uint32_t { 0 }, entropy.below(MaxParams + 1)))
            type.params.push_back(entropy.pick(params));
        for ([[maybe_unused]] auto const index:
             std::views::iota(uint32_t { 0 }, entropy.below(MaxResults + 1)))
            type.results.push_back(entropy.pick(results));
        return type;
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Instruction encodings

    /// The bytes of @p opcode: its prefix, if any, then its code.
    [[nodiscard]] Bytes opcodeBytes(binary::Opcode opcode)
    {
        auto const& row = binary::opcodeInfo(opcode);
        if (row.prefix == binary::NoPrefix)
            return { static_cast<uint8_t>(row.code) };
        auto bytes = Bytes { row.prefix };
        std::ranges::copy(binary::testing::encodeU32(row.code), std::back_inserter(bytes));
        return bytes;
    }

    /// The little-endian bytes of the low @p count bytes of @p bits.
    [[nodiscard]] Bytes littleEndian(uint64_t bits, std::size_t count)
    {
        auto bytes = Bytes {};
        for (auto const index: std::views::iota(std::size_t { 0 }, count))
            bytes.push_back(static_cast<uint8_t>((bits >> (8 * index)) & 0xFFU));
        return bytes;
    }

    /// The bytes of a u32 immediate.
    [[nodiscard]] Bytes u32(uint32_t value)
    {
        return binary::testing::encodeU32(value);
    }

    /// The value type a number or vector kind is.
    [[nodiscard]] ValueType valueTypeOf(binary::ValueKind kind)
    {
        return ValueType { .kind = kind };
    }

    /// The value types of @p kinds.
    [[nodiscard]] std::vector<ValueType> valueTypesOf(std::span<binary::ValueKind const> kinds)
    {
        auto types = std::vector<ValueType> {};
        for (auto const kind: kinds)
            types.push_back(valueTypeOf(kind));
        return types;
    }

    /// The address type of memory @p memory, as a value type.
    [[nodiscard]] ValueType addressOf(uint32_t memory)
    {
        return binary::addressValueType(Memories[memory].addressType);
    }

    /// @p first, then @p rest.
    [[nodiscard]] std::vector<ValueType> concatenated(std::span<ValueType const> first,
                                                      std::initializer_list<ValueType> rest)
    {
        auto types = std::vector<ValueType> { first.begin(), first.end() };
        types.insert(types.end(), rest);
        return types;
    }

    // ---------------------------------------------------------------------------------------------------------------
    // The body writer

    /// What a block is.
    enum class FrameKind : uint8_t
    {
        Function,
        Block,
        Loop,
        If,
        TryTable,
    };

    /// Whether the code that follows in a block runs.
    enum class Reachability : uint8_t
    {
        Reachable,
        Unreachable, ///< After an unconditional transfer: the block is closed next.
    };

    /// Which branch of an if the writer is in.
    enum class IfBranch : uint8_t
    {
        Then,
        Else,
    };

    /// One open block, and the types of its operand stack.
    /// Whether a value's bits are the same in every engine and mode: a NaN-producing operation's NaN is not,
    /// once an engine lowers Production without canonicalizing it.
    enum class Bits : uint8_t
    {
        Exact,           ///< A constant, a load, a variable's value, or bit-exact work on such.
        EngineDependent, ///< A NaN-producing operation's result, or a block's result, which may hold one.
    };

    /// An operand on a block's stack: its type, and whether its bits are exact (NanPolicy::Canonicalize).
    struct StackValue
    {
        ValueType type;
        Bits bits = Bits::Exact;
    };

    /// @p types as stack values of @p bits.
    [[nodiscard]] std::vector<StackValue> valuesOf(std::span<ValueType const> types, Bits bits)
    {
        auto values = std::vector<StackValue> {};
        for (auto const& type: types)
            values.push_back(StackValue { .type = type, .bits = bits });
        return values;
    }

    /// Whether @p type is a float: what a NaN's bits live in.
    [[nodiscard]] bool isFloat(ValueType const& type) noexcept
    {
        return type == binary::F32 || type == binary::F64;
    }

    /// What a fixed-signature operation does with a NaN's bits (P5 Decision "NaNs and determinism"): every
    /// other operation's result is exact.
    enum class NanEffect : uint8_t
    {
        Produces,     ///< It may make a NaN, whose bits an engine lowering Production leaves as the CPU made
                      ///< them.
        Propagates,   ///< Bit-exact (abs, neg): its result is as exact as its first operand.
        ObservesSign, ///< copysign: as exact as its first operand, and its second's sign is observed (a
                      ///< sink).
        ObservesBits, ///< A reinterpretation, or a splat or replace_lane: its operand's bits become an
                      ///< integer's or a vector lane's (a sink).
    };

    struct NanEffectRow
    {
        binary::Opcode opcode;
        NanEffect effect;
    };

    /// The operations with a NanEffect: the NaN-producing ones the Decision lists (canonicalizeNan's set),
    /// the bit-exact ones, and the two that observe a float's bits.
    constexpr auto NanEffects = [] {
        using enum binary::Opcode;
        using enum NanEffect;
        return std::to_array<NanEffectRow>({
            { F32Abs, Propagates },
            { F32Neg, Propagates },
            { F32Ceil, Produces },
            { F32Floor, Produces },
            { F32Trunc, Produces },
            { F32Nearest, Produces },
            { F32Sqrt, Produces },
            { F32Add, Produces },
            { F32Sub, Produces },
            { F32Mul, Produces },
            { F32Div, Produces },
            { F32Min, Produces },
            { F32Max, Produces },
            { F32Copysign, ObservesSign },
            { F64Abs, Propagates },
            { F64Neg, Propagates },
            { F64Ceil, Produces },
            { F64Floor, Produces },
            { F64Trunc, Produces },
            { F64Nearest, Produces },
            { F64Sqrt, Produces },
            { F64Add, Produces },
            { F64Sub, Produces },
            { F64Mul, Produces },
            { F64Div, Produces },
            { F64Min, Produces },
            { F64Max, Produces },
            { F64Copysign, ObservesSign },
            { F32DemoteF64, Produces },
            { F64PromoteF32, Produces },
            { I32ReinterpretF32, ObservesBits },
            { I64ReinterpretF64, ObservesBits },
            { F32x4Splat, ObservesBits },
            { F64x2Splat, ObservesBits },
            { F32x4ReplaceLane, ObservesBits },
            { F64x2ReplaceLane, ObservesBits },
        });
    }();

    /// The float lanes a vector is read in: what its NaNs are canonicalized as.
    enum class VectorLanes : uint8_t
    {
        F32x4,
        F64x2,
    };

    /// A vector operation that may make a NaN of an engine's bits in its lanes (D13's canonicalizeNanVector
    /// set, relaxed SIMD's float operators included), and the lanes it makes it in.
    struct VectorNanRow
    {
        binary::Opcode opcode;
        VectorLanes lanes;
    };

    /// Under NanPolicy::Canonicalize each of these is canonicalized where it is made, in its own lanes
    /// (FunctionWriter::canonicalizeVectorTop()), not at a sink as a float is: a vector's lanes are read in
    /// another view at its first bitwise, integer, conversion or control-flow use, where an f32x4 test of an
    /// f64x2 NaN would mistake its halves for numbers. Every other vector is exact: a float scalar is
    /// canonicalized before it goes into one (splat, replace_lane: NanEffect::ObservesBits).
    constexpr auto VectorNanProducers = [] {
        using enum binary::Opcode;
        using enum VectorLanes;
        return std::to_array<VectorNanRow>({
            { F32x4Ceil, F32x4 },        { F32x4Floor, F32x4 },
            { F32x4Trunc, F32x4 },       { F32x4Nearest, F32x4 },
            { F32x4Sqrt, F32x4 },        { F32x4Add, F32x4 },
            { F32x4Sub, F32x4 },         { F32x4Mul, F32x4 },
            { F32x4Div, F32x4 },         { F32x4Min, F32x4 },
            { F32x4Max, F32x4 },         { F32x4DemoteF64x2Zero, F32x4 },
            { F32x4RelaxedMadd, F32x4 }, { F32x4RelaxedNmadd, F32x4 },
            { F32x4RelaxedMin, F32x4 },  { F32x4RelaxedMax, F32x4 },
            { F64x2Ceil, F64x2 },        { F64x2Floor, F64x2 },
            { F64x2Trunc, F64x2 },       { F64x2Nearest, F64x2 },
            { F64x2Sqrt, F64x2 },        { F64x2Add, F64x2 },
            { F64x2Sub, F64x2 },         { F64x2Mul, F64x2 },
            { F64x2Div, F64x2 },         { F64x2Min, F64x2 },
            { F64x2Max, F64x2 },         { F64x2PromoteLowF32x4, F64x2 },
            { F64x2RelaxedMadd, F64x2 }, { F64x2RelaxedNmadd, F64x2 },
            { F64x2RelaxedMin, F64x2 },  { F64x2RelaxedMax, F64x2 },
        });
    }();

    /// The lanes @p opcode may make a NaN of an engine's bits in, or none.
    [[nodiscard]] std::optional<VectorLanes> vectorNanLanesOf(binary::Opcode opcode) noexcept
    {
        auto const row = std::ranges::find(VectorNanProducers, opcode, &VectorNanRow::opcode);
        if (row == VectorNanProducers.end())
            return std::nullopt;
        return row->lanes;
    }

    /// One step that makes an operand of a relaxed SIMD operator one its choices agree on
    /// (RelaxedOperands::Unambiguous): `v128.const constant; combine`, on the operand while it is on top.
    struct ConditioningStep
    {
        binary::Opcode opcode;  ///< The relaxed operator.
        uint8_t operand;        ///< Which of its operands, 0 the lowest on the stack.
        binary::Opcode combine; ///< v128.and, v128.or, or a lane-wise lt_s: the operand against constant.
        runtime::V128 constant; ///< The other operand of combine.
    };

    /// What makes each relaxed operator's operands unambiguous, by where the wg-3.0 text lets its choices
    /// differ (numerics/RelaxedResults.hpp):
    /// - swizzle: an index below 16 or of 128 or more (& 0x8F);
    /// - trunc: no NaN, and in range: the exponent's bits within those of the bound's (2^31, 2^32 less one
    ///   ulp), the sign clear for the unsigned forms;
    /// - madd, nmadd: a and b of 12 (f32) or 26 (f64) significant bits and an exponent in [1, 16], so their
    ///   product is exact and fusing rounds nothing away;
    /// - laneselect: a mask of whole lanes, its top bit spread over each (lt_s 0);
    /// - min, max: no NaN and no zero (an exponent in [1, bias]);
    /// - q15mulr_s: no 0x8000 in the second operand (| 1);
    /// - the dot products: a second operand of 7 bits (& 0x7F), where signed and unsigned agree and no pair
    ///   sum saturates.
    constexpr auto RelaxedConditioning = [] {
        using enum binary::Opcode;
        constexpr auto Zero = runtime::V128 {};
        // madd, nmadd: the sign, an exponent of at most bias + 16 and the top 11 (f32) or 25 (f64) mantissa
        // bits, then an exponent of at least bias + 1.
        constexpr auto ExactFactorF32 = numerics::splat<uint32_t>(0xC7FF'F000);
        constexpr auto ExactFactorExponentF32 = numerics::splat<uint32_t>(0x4000'0000);
        constexpr auto ExactFactorF64 = numerics::splat<uint64_t>(0xC0FF'FFFF'F800'0000);
        constexpr auto ExactFactorExponentF64 = numerics::splat<uint64_t>(0x4000'0000'0000'0000);
        // min, max: an exponent of at most the bias, and at least 1.
        constexpr auto FiniteF32 = numerics::splat<uint32_t>(0xBFFF'FFFF);
        constexpr auto NonZeroF32 = numerics::splat<uint32_t>(0x0080'0000);
        constexpr auto FiniteF64 = numerics::splat<uint64_t>(0xBFFF'FFFF'FFFF'FFFF);
        constexpr auto NonZeroF64 = numerics::splat<uint64_t>(0x0010'0000'0000'0000);
        return std::to_array<ConditioningStep>({
            { I8x16RelaxedSwizzle, 1, V128And, numerics::splat<uint8_t>(0x8F) },
            { I32x4RelaxedTruncF32x4S, 0, V128And, numerics::splat<uint32_t>(0xCEFF'FFFF) },
            { I32x4RelaxedTruncF32x4U, 0, V128And, numerics::splat<uint32_t>(0x4F7F'FFFF) },
            { I32x4RelaxedTruncF64x2SZero, 0, V128And, numerics::splat<uint64_t>(0xC1DF'FFFF'FFFF'FFFF) },
            { I32x4RelaxedTruncF64x2UZero, 0, V128And, numerics::splat<uint64_t>(0x41EF'FFFF'FFFF'FFFF) },
            { F32x4RelaxedMadd, 0, V128And, ExactFactorF32 },
            { F32x4RelaxedMadd, 0, V128Or, ExactFactorExponentF32 },
            { F32x4RelaxedMadd, 1, V128And, ExactFactorF32 },
            { F32x4RelaxedMadd, 1, V128Or, ExactFactorExponentF32 },
            { F32x4RelaxedNmadd, 0, V128And, ExactFactorF32 },
            { F32x4RelaxedNmadd, 0, V128Or, ExactFactorExponentF32 },
            { F32x4RelaxedNmadd, 1, V128And, ExactFactorF32 },
            { F32x4RelaxedNmadd, 1, V128Or, ExactFactorExponentF32 },
            { F64x2RelaxedMadd, 0, V128And, ExactFactorF64 },
            { F64x2RelaxedMadd, 0, V128Or, ExactFactorExponentF64 },
            { F64x2RelaxedMadd, 1, V128And, ExactFactorF64 },
            { F64x2RelaxedMadd, 1, V128Or, ExactFactorExponentF64 },
            { F64x2RelaxedNmadd, 0, V128And, ExactFactorF64 },
            { F64x2RelaxedNmadd, 0, V128Or, ExactFactorExponentF64 },
            { F64x2RelaxedNmadd, 1, V128And, ExactFactorF64 },
            { F64x2RelaxedNmadd, 1, V128Or, ExactFactorExponentF64 },
            { I8x16RelaxedLaneselect, 2, I8x16LtS, Zero },
            { I16x8RelaxedLaneselect, 2, I16x8LtS, Zero },
            { I32x4RelaxedLaneselect, 2, I32x4LtS, Zero },
            { I64x2RelaxedLaneselect, 2, I64x2LtS, Zero },
            { F32x4RelaxedMin, 0, V128And, FiniteF32 },
            { F32x4RelaxedMin, 0, V128Or, NonZeroF32 },
            { F32x4RelaxedMin, 1, V128And, FiniteF32 },
            { F32x4RelaxedMin, 1, V128Or, NonZeroF32 },
            { F32x4RelaxedMax, 0, V128And, FiniteF32 },
            { F32x4RelaxedMax, 0, V128Or, NonZeroF32 },
            { F32x4RelaxedMax, 1, V128And, FiniteF32 },
            { F32x4RelaxedMax, 1, V128Or, NonZeroF32 },
            { F64x2RelaxedMin, 0, V128And, FiniteF64 },
            { F64x2RelaxedMin, 0, V128Or, NonZeroF64 },
            { F64x2RelaxedMin, 1, V128And, FiniteF64 },
            { F64x2RelaxedMin, 1, V128Or, NonZeroF64 },
            { F64x2RelaxedMax, 0, V128And, FiniteF64 },
            { F64x2RelaxedMax, 0, V128Or, NonZeroF64 },
            { F64x2RelaxedMax, 1, V128And, FiniteF64 },
            { F64x2RelaxedMax, 1, V128Or, NonZeroF64 },
            { I16x8RelaxedQ15mulrS, 1, V128Or, numerics::splat<uint16_t>(0x0001) },
            { I16x8RelaxedDotI8x16I7x16S, 1, V128And, numerics::splat<uint8_t>(0x7F) },
            { I32x4RelaxedDotI8x16I7x16AddS, 1, V128And, numerics::splat<uint8_t>(0x7F) },
        });
    }();

    static_assert(
        [] {
            for (auto const index: std::views::iota(std::size_t { 0 }, numerics::RelaxedOpcodeCount))
            {
                auto const opcode = static_cast<binary::Opcode>(
                    static_cast<std::size_t>(numerics::FirstRelaxedOpcode) + index);
                if (std::ranges::find(RelaxedConditioning, opcode, &ConditioningStep::opcode)
                    == RelaxedConditioning.end())
                    return false;
            }
            return std::ranges::all_of(RelaxedConditioning, [](ConditioningStep const& step) {
                return numerics::isRelaxed(step.opcode);
            });
        }(),
        "RelaxedConditioning: a step for every relaxed SIMD operator, and for none other");

    /// The NanEffect of @p opcode, or none.
    [[nodiscard]] std::optional<NanEffect> nanEffectOf(binary::Opcode opcode) noexcept
    {
        auto const row = std::ranges::find(NanEffects, opcode, &NanEffectRow::opcode);
        if (row == NanEffects.end())
            return std::nullopt;
        return row->effect;
    }

    /// A float operation the generator also writes as a statement of memory 0: `store(a, op(x, load(b)))`, a
    /// load as its second operand and a store of its result, so that a compiler's memory-operand rows and the
    /// operation-into-store shape are reached, which a value picked off the stack seldom does.
    struct FloatMemoryRow
    {
        binary::Opcode operation;
        binary::Opcode load;
        binary::Opcode store;
        ValueType type;
        uint32_t alignmentLog2;
    };

    constexpr auto FloatMemoryOperations = [] {
        using enum binary::Opcode;
        return std::to_array<FloatMemoryRow>({
            { F32Add, F32Load, F32Store, binary::F32, 2 },
            { F32Sub, F32Load, F32Store, binary::F32, 2 },
            { F32Mul, F32Load, F32Store, binary::F32, 2 },
            { F32Div, F32Load, F32Store, binary::F32, 2 },
            { F64Add, F64Load, F64Store, binary::F64, 3 },
            { F64Sub, F64Load, F64Store, binary::F64, 3 },
            { F64Mul, F64Load, F64Store, binary::F64, 3 },
            { F64Div, F64Load, F64Store, binary::F64, 3 },
        });
    }();

    /// The operands of an instruction that are sinks under NanPolicy::Canonicalize, [begin, end) of its
    /// operands: what a store, a global.set or local.set, a call, a return, a branch out of the function, a
    /// reinterpretation and copysign's sign observe of a float's bits.
    struct SinkOperands
    {
        std::size_t begin = 0;
        std::size_t end = 0;

        [[nodiscard]] bool contains(std::size_t index) const noexcept
        {
            return index >= begin && index < end;
        }
    };

    /// Every one of @p count operands a sink.
    [[nodiscard]] constexpr SinkOperands allOf(std::size_t count) noexcept
    {
        return SinkOperands { .begin = 0, .end = count };
    }

    /// The last of @p count operands a sink.
    [[nodiscard]] constexpr SinkOperands lastOf(std::size_t count) noexcept
    {
        return count == 0 ? SinkOperands {} : SinkOperands { .begin = count - 1, .end = count };
    }

    struct Frame
    {
        FrameKind kind = FrameKind::Block;
        std::vector<ValueType> params;
        std::vector<ValueType> results;
        std::vector<StackValue> stack; ///< Its operands, bottom first.
        Reachability reach = Reachability::Reachable;
        IfBranch branch = IfBranch::Then;
        uint32_t counter = 0; ///< A loop's counter local.
    };

    /// What an operand is used as: a value, or an address, a count or a table index, which a constant made
    /// for it is biased toward, so that most accesses and bulk operations do not trap at once.
    enum class Operand : uint8_t
    {
        Value,   ///< Any value of its type.
        Address, ///< An address: mostly within memory's first page, now and then at its end.
        Count,   ///< A length of a bulk operation: mostly short.
        Index,   ///< An index into a table: mostly within it.
    };

    /// The most a Count operand's constant is, and an Index operand's.
    constexpr auto MaxCount = uint32_t { 64 };
    constexpr auto MaxIndex = uint32_t { 16 };

    /// Whether an emitter wrote its instruction, or found it does not fit where the writer is.
    enum class Emission : uint8_t
    {
        Skipped,
        Written,
    };

    /// A block type: its encoding, and its params and results.
    struct BlockSignature
    {
        Bytes encoding;
        std::vector<ValueType> params;
        std::vector<ValueType> results;
    };

    /// Whether a block type may take params: a loop's may not, so that its counted back edge takes none.
    enum class BlockParams : uint8_t
    {
        None,
        Allowed,
    };

    /// One kind of catch clause.
    enum class CatchKind : uint8_t
    {
        Catch = 0x00,
        CatchRef = 0x01,
        CatchAll = 0x02,
        CatchAllRef = 0x03,
    };

    /// A catch clause: its kind and, for catch and catch_ref, its tag.
    struct CatchClause
    {
        CatchKind kind;
        uint32_t tag;
    };

    /// The handler of a try_table: the block around it whose label its clauses branch to, and the clauses
    /// that branch there with exactly its label's types.
    struct HandlerShape
    {
        std::vector<ValueType> label;
        std::vector<CatchClause> clauses;
    };

    /// Every handler shape: by the values a clause hands its label.
    [[nodiscard]] std::span<HandlerShape const> handlerShapes()
    {
        static auto const shapes = std::vector<HandlerShape> {
            { .label = {},
              .clauses = { { .kind = CatchKind::Catch, .tag = 0 },
                           { .kind = CatchKind::CatchAll, .tag = 0 } } },
            { .label = { binary::ExnRef },
              .clauses = { { .kind = CatchKind::CatchRef, .tag = 0 },
                           { .kind = CatchKind::CatchAllRef, .tag = 0 } } },
            { .label = { binary::I32 }, .clauses = { { .kind = CatchKind::Catch, .tag = 1 } } },
            { .label = { binary::I32, binary::ExnRef },
              .clauses = { { .kind = CatchKind::CatchRef, .tag = 1 } } },
        };
        return shapes;
    }

    /// The instruction groups a step picks from first, and how often.
    enum class RowGroup : uint8_t
    {
        Numeric,
        Vector,
        Memory,
        Variable,
        Control,
        Calls,
        Exceptions,
        Tables,
        References,
    };

    /// How often a step picks each group, by RowGroup.
    constexpr auto GroupWeights = std::to_array<uint32_t>({ 30, 18, 12, 14, 14, 5, 3, 2, 2 });
    constexpr auto GroupCount = GroupWeights.size();

    struct Profile;

    /// Writes one function's body.
    class FunctionWriter
    {
      public:
        using Emitter = Emission (FunctionWriter::*)(binary::OpcodeInfo const&);

        FunctionWriter(Entropy& entropy,
                       Layout const& layout,
                       Profile const& profile,
                       GeneratorLimits const& limits,
                       uint32_t typeIndex);

        /// The declared locals: one of each value type of the profile, then the loop counters.
        [[nodiscard]] std::vector<ValueType> declaredLocals() const;

        /// Writes the body: steps while the entropy lasts and the budget holds, then closes every block.
        /// @return The body, without its final end.
        [[nodiscard]] Bytes write();

        // The emitters, one per kind of row (candidatesWithin()).
        Emission emitFixed(binary::OpcodeInfo const& row);
        Emission emitAccess(binary::OpcodeInfo const& row);
        Emission emitUnreachable(binary::OpcodeInfo const& row);
        Emission emitBlock(binary::OpcodeInfo const& row);
        Emission emitLoop(binary::OpcodeInfo const& row);
        Emission emitIf(binary::OpcodeInfo const& row);
        Emission emitElse(binary::OpcodeInfo const& row);
        Emission emitEnd(binary::OpcodeInfo const& row);
        Emission emitTryTable(binary::OpcodeInfo const& row);
        Emission emitThrow(binary::OpcodeInfo const& row);
        Emission emitThrowRef(binary::OpcodeInfo const& row);
        Emission emitBr(binary::OpcodeInfo const& row);
        Emission emitBrIf(binary::OpcodeInfo const& row);
        Emission emitBrTable(binary::OpcodeInfo const& row);
        Emission emitReturn(binary::OpcodeInfo const& row);
        Emission emitCall(binary::OpcodeInfo const& row);
        Emission emitCallIndirect(binary::OpcodeInfo const& row);
        Emission emitCallRef(binary::OpcodeInfo const& row);
        Emission emitDrop(binary::OpcodeInfo const& row);
        Emission emitSelect(binary::OpcodeInfo const& row);
        Emission emitLocal(binary::OpcodeInfo const& row);
        Emission emitGlobal(binary::OpcodeInfo const& row);
        Emission emitTable(binary::OpcodeInfo const& row);
        Emission emitMemory(binary::OpcodeInfo const& row);
        Emission emitReference(binary::OpcodeInfo const& row);
        Emission emitBranchOnNull(binary::OpcodeInfo const& row);
        Emission emitFloatMemoryStatement(FloatMemoryRow const& row);

      private:
        /// What a step may roll back to: everything but the entropy, which stays consumed.
        struct Checkpoint
        {
            std::size_t bodyBytes;
            uint64_t written;
            std::vector<Frame> frames;
            uint32_t loops;
        };

        void step();
        void close();
        void fixStack(std::span<ValueType const> results);
        void prepare(std::span<ValueType const> types, SinkOperands sinks = {});
        void prepare(std::span<ValueType const> types,
                     std::span<Operand const> roles,
                     AccessTarget target = {},
                     SinkOperands sinks = {});
        [[nodiscard]] bool isReusable(std::span<ValueType const> types, SinkOperands sinks) const;
        void canonicalizeSinks(std::span<ValueType const> types, SinkOperands sinks);
        void produce(ValueType type);
        void produce(ValueType type, Operand role, AccessTarget target);
        void produceEdgeAddress(ValueType type, AccessTarget target);
        [[nodiscard]] uint64_t offsetFor(AccessTarget target);
        void push(ValueType type, Bits bits = Bits::Exact);
        void canonicalizeTop();
        void canonicalizeVectorTop(VectorLanes lanes);
        [[nodiscard]] Bytes scratchOf(ValueType type) const;
        void prepareUnambiguous(binary::Opcode opcode, std::span<ValueType const> params);
        void condition(ConditioningStep const& step);
        [[nodiscard]] uint64_t madeCost(std::span<ValueType const> types) const noexcept;
        void instruction(std::initializer_list<Bytes> parts);
        [[nodiscard]] uint64_t reserve() const noexcept;
        [[nodiscard]] Frame& top() noexcept { return _frames.back(); }
        [[nodiscard]] std::size_t depth() const noexcept { return _frames.size() - 1; }
        [[nodiscard]] bool isTopLevel() const noexcept { return _frames.size() == 1; }
        [[nodiscard]] bool isTerminatorSkipped() noexcept;
        void pushAll(std::span<ValueType const> types, Bits bits);
        void popAll(std::size_t count);
        void markUnreachable() { top().reach = Reachability::Unreachable; }
        [[nodiscard]] BlockSignature blockSignature(BlockParams params);
        [[nodiscard]] std::size_t branchTarget();
        [[nodiscard]] std::optional<std::size_t> frameLabelled(std::span<ValueType const> types);
        [[nodiscard]] uint32_t labelIndexOf(std::size_t frame) const noexcept;
        [[nodiscard]] std::vector<ValueType> labelTypes(std::size_t frame) const;
        [[nodiscard]] static SinkOperands sinksOf(std::size_t frame, std::size_t values) noexcept;
        [[nodiscard]] uint32_t localOf(ValueType type);
        [[nodiscard]] uint32_t globalOf(ValueType type) const;
        [[nodiscard]] ValueType topOr(std::span<ValueType const> choices);
        [[nodiscard]] uint64_t number(std::span<uint64_t const> edges);
        [[nodiscard]] Bytes numberImmediate(binary::OpcodeInfo const& row);
        [[nodiscard]] Bytes vectorBytes();
        [[nodiscard]] Bytes constantOf(ValueType type);
        [[nodiscard]] std::optional<uint32_t> tailCallee();
        [[nodiscard]] std::optional<uint32_t> tailType();
        [[nodiscard]] uint32_t functionTable();
        [[nodiscard]] std::optional<AimedSlot> aimedSlot(binary::Opcode opcode);
        [[nodiscard]] uint32_t tableLike(ValueType element);

        Entropy& _entropy;
        Layout const& _layout;
        Profile const& _profile;
        GeneratorLimits _limits;
        binary::FuncType _type;
        uint32_t _counters;
        std::vector<ValueType> _locals;
        uint32_t _randomLocals = 0;
        Bytes _body;
        uint64_t _written = 0;
        std::vector<Frame> _frames;
        uint32_t _loops = 0;
    };

    /// One instruction a step may pick: its row and what writes it.
    struct Candidate
    {
        binary::OpcodeInfo const* row;
        FunctionWriter::Emitter emit;
    };

    /// A special row: an instruction SignatureTable does not type, its group, and its emitter.
    struct SpecialRow
    {
        binary::Opcode opcode;
        RowGroup group;
        FunctionWriter::Emitter emit;
    };

    /// Every special row that is no memory access: control, parametric, variable, table, memory, reference
    /// and exception instructions. A row of the cut found neither here nor in SignatureTable nor
    /// MemoryAccessTable stops the generator (candidatesWithin()), so a new instruction lands with its row.
    [[nodiscard]] std::span<SpecialRow const> specialRows()
    {
        using enum binary::Opcode;
        using W = FunctionWriter;
        static auto const rows = std::to_array<SpecialRow>({
            { .opcode = Unreachable, .group = RowGroup::Control, .emit = &W::emitUnreachable },
            { .opcode = Block, .group = RowGroup::Control, .emit = &W::emitBlock },
            { .opcode = Loop, .group = RowGroup::Control, .emit = &W::emitLoop },
            { .opcode = If, .group = RowGroup::Control, .emit = &W::emitIf },
            { .opcode = Else, .group = RowGroup::Control, .emit = &W::emitElse },
            { .opcode = End, .group = RowGroup::Control, .emit = &W::emitEnd },
            { .opcode = Br, .group = RowGroup::Control, .emit = &W::emitBr },
            { .opcode = BrIf, .group = RowGroup::Control, .emit = &W::emitBrIf },
            { .opcode = BrTable, .group = RowGroup::Control, .emit = &W::emitBrTable },
            { .opcode = Return, .group = RowGroup::Control, .emit = &W::emitReturn },
            { .opcode = BrOnNull, .group = RowGroup::Control, .emit = &W::emitBranchOnNull },
            { .opcode = BrOnNonNull, .group = RowGroup::Control, .emit = &W::emitBranchOnNull },
            { .opcode = Call, .group = RowGroup::Calls, .emit = &W::emitCall },
            { .opcode = ReturnCall, .group = RowGroup::Calls, .emit = &W::emitCall },
            { .opcode = CallIndirect, .group = RowGroup::Calls, .emit = &W::emitCallIndirect },
            { .opcode = ReturnCallIndirect, .group = RowGroup::Calls, .emit = &W::emitCallIndirect },
            { .opcode = CallRef, .group = RowGroup::Calls, .emit = &W::emitCallRef },
            { .opcode = ReturnCallRef, .group = RowGroup::Calls, .emit = &W::emitCallRef },
            { .opcode = TryTable, .group = RowGroup::Exceptions, .emit = &W::emitTryTable },
            { .opcode = Throw, .group = RowGroup::Exceptions, .emit = &W::emitThrow },
            { .opcode = ThrowRef, .group = RowGroup::Exceptions, .emit = &W::emitThrowRef },
            { .opcode = Drop, .group = RowGroup::Variable, .emit = &W::emitDrop },
            { .opcode = Select, .group = RowGroup::Variable, .emit = &W::emitSelect },
            { .opcode = SelectTyped, .group = RowGroup::Variable, .emit = &W::emitSelect },
            { .opcode = LocalGet, .group = RowGroup::Variable, .emit = &W::emitLocal },
            { .opcode = LocalSet, .group = RowGroup::Variable, .emit = &W::emitLocal },
            { .opcode = LocalTee, .group = RowGroup::Variable, .emit = &W::emitLocal },
            { .opcode = GlobalGet, .group = RowGroup::Variable, .emit = &W::emitGlobal },
            { .opcode = GlobalSet, .group = RowGroup::Variable, .emit = &W::emitGlobal },
            { .opcode = TableGet, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = TableSet, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = TableInit, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = ElemDrop, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = TableCopy, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = TableGrow, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = TableSize, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = TableFill, .group = RowGroup::Tables, .emit = &W::emitTable },
            { .opcode = MemorySize, .group = RowGroup::Memory, .emit = &W::emitMemory },
            { .opcode = MemoryGrow, .group = RowGroup::Memory, .emit = &W::emitMemory },
            { .opcode = MemoryInit, .group = RowGroup::Memory, .emit = &W::emitMemory },
            { .opcode = DataDrop, .group = RowGroup::Memory, .emit = &W::emitMemory },
            { .opcode = MemoryCopy, .group = RowGroup::Memory, .emit = &W::emitMemory },
            { .opcode = MemoryFill, .group = RowGroup::Memory, .emit = &W::emitMemory },
            { .opcode = RefNull, .group = RowGroup::References, .emit = &W::emitReference },
            { .opcode = RefIsNull, .group = RowGroup::References, .emit = &W::emitReference },
            { .opcode = RefFunc, .group = RowGroup::References, .emit = &W::emitReference },
            { .opcode = RefAsNonNull, .group = RowGroup::References, .emit = &W::emitReference },
        });
        return rows;
    }

    /// Whether a fixed-signature row is a vector instruction: it pops or pushes a v128.
    [[nodiscard]] RowGroup groupOfSignature(binary::OpcodeInfo const& row)
    {
        auto const& signature = binary::signatureInfo(row.signature);
        auto const isVector = [](binary::ValueKind kind) {
            return kind == binary::ValueKind::V128;
        };
        return std::ranges::any_of(signature.paramKinds(), isVector)
                       || std::ranges::any_of(signature.resultKinds(), isVector)
                   ? RowGroup::Vector
                   : RowGroup::Numeric;
    }

    /// The comparisons of two numbers to an i32, of every number type: what a fused br_if is made of.
    [[nodiscard]] std::span<binary::OpcodeInfo const* const> comparisons()
    {
        static auto const rows = [] {
            using enum binary::OpcodeSignature;
            constexpr auto Signatures = std::to_array({ I32I32ToI32, I64I64ToI32, F32F32ToI32, F64F64ToI32 });
            constexpr auto Relations =
                std::to_array<std::string_view>({ "eq", "ne", "lt", "gt", "le", "ge" });
            auto found = std::vector<binary::OpcodeInfo const*> {};
            for (auto const& row: binary::OpcodeTable)
            {
                auto const relation = row.text.substr(row.text.find('.') + 1);
                if (std::ranges::find(Signatures, row.signature) != Signatures.end()
                    && std::ranges::any_of(
                        Relations, [&](std::string_view prefix) { return relation.starts_with(prefix); }))
                    found.push_back(&row);
            }
            return found;
        }();
        return rows;
    }

    /// Every row of the cut that @p features decode, by group: what a step picks from.
    [[nodiscard]] std::array<std::vector<Candidate>, GroupCount> candidatesWithin(FeatureSet features)
    {
        auto groups = std::array<std::vector<Candidate>, GroupCount> {};
        for (auto const& row: binary::OpcodeTable)
        {
            if (!features.includes(row.required))
                continue;
            if (row.signature != binary::OpcodeSignature::Special)
            {
                groups[std::to_underlying(groupOfSignature(row))].push_back(
                    { .row = &row, .emit = &FunctionWriter::emitFixed });
                continue;
            }
            if (binary::memoryAccessOf(row.opcode) != nullptr)
            {
                groups[std::to_underlying(RowGroup::Memory)].push_back(
                    { .row = &row, .emit = &FunctionWriter::emitAccess });
                continue;
            }
            auto const special = std::ranges::find(specialRows(), row.opcode, &SpecialRow::opcode);
            Require(special != specialRows().end());
            groups[std::to_underlying(special->group)].push_back({ .row = &row, .emit = special->emit });
        }
        return groups;
    }

    /// What a GeneratorMode's modules are made of: its row, and the instructions, value types, fixed types
    /// and tags its features have.
    struct Profile
    {
        ModeRow const* mode = nullptr;                                ///< The mode's row.
        FeatureSet features;                                          ///< The features it draws from.
        std::array<std::vector<Candidate>, GroupCount> candidates {}; ///< candidatesWithin() its features.
        std::vector<binary::FuncType> fixedTypes;                     ///< fixedTypes() of its features.
        std::vector<ValueType> valueTypes;      ///< ValueTypes: its locals, its globals, its blocks'.
        std::vector<ValueType> selectableTypes; ///< SelectableTypes.
        std::vector<ValueType> referenceTypes;  ///< ReferenceTypes.
        std::vector<ValueType> params;          ///< Its mode's params.
        std::vector<ValueType> results;         ///< Its mode's results.
        std::vector<uint32_t> tags;             ///< Tags, or none without TagFeature.
    };

    /// The profile of @p row within @p features.
    [[nodiscard]] Profile makeProfile(ModeRow const& row, FeatureSet features)
    {
        auto profile = Profile {};
        profile.mode = &row;
        profile.features = features;
        // The random bodies write no GC instruction: a GC module's GC code is its GarbageCollectionProgram.
        profile.candidates = candidatesWithin(features.without(Feature::GarbageCollection));
        profile.fixedTypes = fixedTypes(features);
        profile.valueTypes = typesWithin(ValueTypes, features);
        profile.selectableTypes = typesWithin(SelectableTypes, features);
        profile.referenceTypes = typesWithin(ReferenceTypes, features);
        profile.params = typesWithin(row.params, features);
        profile.results = typesWithin(row.results, features);
        if (features.has(TagFeature))
            profile.tags.assign(Tags.begin(), Tags.end());
        return profile;
    }

    /// The features @p row's modules draw from under @p limits: its own, or those its limits name.
    [[nodiscard]] FeatureSet featuresOf(ModeRow const& row, GeneratorLimits const& limits)
    {
        if (row.limitsFeatures == nullptr)
            return row.features;
        auto const features = limits.*row.limitsFeatures;
        Require(GeneratorFeatures.includes(features));
        return features;
    }

    /// The profile of @p mode under @p limits, made once per mode and feature set: the live fuzzer's set and
    /// the few that pinned inputs name.
    [[nodiscard]] Profile const& profileOf(GeneratorMode mode, GeneratorLimits const& limits)
    {
        static auto mutex = std::mutex {};
        static auto profiles = std::vector<std::unique_ptr<Profile const>> {};
        auto const& row = ModeRows[std::to_underlying(mode)];
        auto const features = featuresOf(row, limits);
        auto const lock = std::scoped_lock { mutex };
        auto const made = std::ranges::find_if(profiles, [&](auto const& profile) {
            return profile->mode == &row && profile->features == features;
        });
        if (made != profiles.end())
            return **made;
        profiles.push_back(std::make_unique<Profile const>(makeProfile(row, features)));
        return *profiles.back();
    }

    /// The group a step picks from: by GroupWeights.
    [[nodiscard]] RowGroup pickGroup(Entropy& entropy)
    {
        static constexpr auto Total = [] {
            auto total = uint32_t { 0 };
            for (auto const weight: GroupWeights)
                total += weight;
            return total;
        }();
        auto point = entropy.below(Total);
        for (auto const group: std::views::iota(std::size_t { 0 }, GroupCount))
        {
            if (point < GroupWeights[group])
                return static_cast<RowGroup>(group);
            point -= GroupWeights[group];
        }
        return RowGroup::Numeric;
    }

    FunctionWriter::FunctionWriter(Entropy& entropy,
                                   Layout const& layout,
                                   Profile const& profile,
                                   GeneratorLimits const& limits,
                                   uint32_t typeIndex):
        _entropy { entropy },
        _layout { layout },
        _profile { profile },
        _limits { limits },
        _type { layout.types[typeIndex] },
        _counters { std::min(limits.maxNesting, MaxLoopCounters) },
        _locals { concatenated(_type.params, {}) },
        _randomLocals { static_cast<uint32_t>(_type.params.size() + profile.valueTypes.size()) }
    {
        _locals.insert(_locals.end(), profile.valueTypes.begin(), profile.valueTypes.end());
        _frames.push_back(Frame { .kind = FrameKind::Function,
                                  .params = {},
                                  .results = _type.results,
                                  .stack = {},
                                  .reach = Reachability::Reachable,
                                  .branch = IfBranch::Then,
                                  .counter = 0 });
    }

    std::vector<ValueType> FunctionWriter::declaredLocals() const
    {
        auto locals = _profile.valueTypes;
        locals.insert(locals.end(), _counters, binary::I32);
        return locals;
    }

    Bytes FunctionWriter::write()
    {
        while (!_frames.empty() && !_entropy.isExhausted())
        {
            auto checkpoint = Checkpoint {
                .bodyBytes = _body.size(), .written = _written, .frames = _frames, .loops = _loops
            };
            step();
            if (_written + reserve() > _limits.maxBodyInstructions)
            {
                _body.resize(checkpoint.bodyBytes);
                _written = checkpoint.written;
                _frames = std::move(checkpoint.frames);
                _loops = checkpoint.loops;
                break;
            }
        }
        while (!_frames.empty())
            close();
        Guarantee(_written + 1 <= maxFunctionInstructions(_limits));
        return std::move(_body);
    }

    void FunctionWriter::step()
    {
        if (top().reach == Reachability::Unreachable)
        {
            close();
            return;
        }
        if (top().stack.size() >= MaxOperandHeight)
        {
            instruction({ { 0x1A } });
            popAll(1);
            return;
        }
        // One in two of a linked module's functions opens with a call: the random instructions before one
        // trap too often for calls to cross back from the instance they entered.
        auto const opensWithCall = _written == 0 && !_layout.aimedSlots.empty() && _entropy.isOneIn(2);
        auto const picked = opensWithCall ? RowGroup::Calls : pickGroup(_entropy);
        auto const& group = _profile.candidates[std::to_underlying(picked)];
        if (group.empty())
            return;
        auto const& candidate = _entropy.pick(std::span { group });
        [[maybe_unused]] auto const emission = (this->*candidate.emit)(*candidate.row);
    }

    uint64_t FunctionWriter::reserve() const noexcept
    {
        // Closing a block drops its stack and makes its results, after an else and the else branch's results
        // for an if, after the back edge for a loop; its results then land on the block around it.
        // Under NanPolicy::Canonicalize each float made costs its canonicalization too (madeCost()).
        auto cost = uint64_t { 0 };
        for (auto const& frame: _frames)
        {
            cost += frame.stack.size() + (2 * madeCost(frame.results)) + 1;
            if (frame.kind == FrameKind::If && frame.branch == IfBranch::Then)
                cost += 1 + frame.params.size() + madeCost(frame.results);
            if (frame.kind == FrameKind::Loop)
                cost += MaxBackEdgeInstructions;
        }
        return cost;
    }

    void FunctionWriter::close()
    {
        auto& frame = top();
        if (frame.kind == FrameKind::If && frame.branch == IfBranch::Then && frame.results != frame.params)
        {
            // An if whose results are not its params needs an else, reachable or not.
            fixStack(frame.results);
            instruction({ { 0x05 } });
            frame.stack = valuesOf(frame.params, Bits::EngineDependent);
            frame.reach = Reachability::Reachable;
            frame.branch = IfBranch::Else;
        }
        auto const results = frame.results;
        fixStack(results);
        if (frame.kind == FrameKind::Loop && frame.reach == Reachability::Reachable)
        {
            // The back edge, last before the end: br_if 0 while the counter, which the head decrements, is
            // not zero. Every other one tests it with a comparison, so that a fused br_if to a loop is as
            // common as a plain one: the back edges are most of the branches to loops.
            instruction({ { 0x20 }, u32(frame.counter) });
            if (_entropy.isOneIn(2))
            {
                instruction({ { 0x41, 0x00 } });
                instruction({ { _entropy.pick(std::span { BackEdgeComparisons }) } });
            }
            instruction({ { 0x0D, 0x00 } });
        }
        if (frame.kind == FrameKind::Loop)
            --_loops;
        auto const kind = frame.kind;
        _frames.pop_back();
        if (kind == FrameKind::Function)
            return; // build() appends the function's end
        instruction({ { 0x0B } });
        // A block's results may be any branch's values: not known exact.
        pushAll(results, Bits::EngineDependent);
    }

    void FunctionWriter::fixStack(std::span<ValueType const> results)
    {
        auto& frame = top();
        if (frame.reach == Reachability::Unreachable)
            return;
        // The function's results are a sink (NanPolicy::Canonicalize): what it returns is observed.
        auto const sinks = frame.kind == FrameKind::Function ? allOf(results.size()) : SinkOperands {};
        if (frame.stack.size() == results.size() && isReusable(results, sinks))
        {
            canonicalizeSinks(results, sinks);
            return;
        }
        for ([[maybe_unused]] auto const& value: frame.stack)
            instruction({ { 0x1A } });
        frame.stack.clear();
        for (auto const& type: results)
            produce(type);
    }

    bool FunctionWriter::isReusable(std::span<ValueType const> types, SinkOperands sinks) const
    {
        auto const& stack = _frames.back().stack;
        if (stack.size() < types.size()
            || !std::ranges::equal(std::span { stack }.last(types.size()), types, {}, &StackValue::type))
            return false;
        if (_limits.nans != NanPolicy::Canonicalize)
            return true;
        // A sink operand that may hold an engine's NaN is canonicalized where it is made only on top of the
        // stack (canonicalizeSinks()); one below another operand is made afresh instead.
        auto const operands = std::span { stack }.last(types.size());
        for (auto const index: std::views::iota(sinks.begin, std::min(sinks.end, types.size())))
        {
            auto const isTop = index + 1 == types.size();
            if (operands[index].bits == Bits::EngineDependent && isFloat(types[index]) && !isTop)
                return false;
        }
        return true;
    }

    void FunctionWriter::canonicalizeSinks(std::span<ValueType const> types, SinkOperands sinks)
    {
        if (_limits.nans != NanPolicy::Canonicalize || types.empty() || !sinks.contains(types.size() - 1))
            return;
        auto const& value = top().stack.back();
        if (value.bits == Bits::EngineDependent && isFloat(value.type))
            canonicalizeTop();
    }

    void FunctionWriter::prepare(std::span<ValueType const> types, SinkOperands sinks)
    {
        if (!isReusable(types, sinks))
            for (auto const& type: types)
                produce(type);
        canonicalizeSinks(types, sinks);
    }

    void FunctionWriter::prepare(std::span<ValueType const> types,
                                 std::span<Operand const> roles,
                                 AccessTarget target,
                                 SinkOperands sinks)
    {
        Require(types.size() == roles.size());
        if (!isReusable(types, sinks))
            for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
                produce(types[index], roles[index], target);
        canonicalizeSinks(types, sinks);
    }

    void FunctionWriter::instruction(std::initializer_list<Bytes> parts)
    {
        for (auto const& part: parts)
            _body.insert(_body.end(), part.begin(), part.end());
        ++_written;
    }

    void FunctionWriter::pushAll(std::span<ValueType const> types, Bits bits)
    {
        for (auto const& type: types)
            push(type, bits);
    }

    void FunctionWriter::popAll(std::size_t count)
    {
        auto& stack = top().stack;
        Require(stack.size() >= count);
        stack.resize(stack.size() - count);
    }

    bool FunctionWriter::isTerminatorSkipped() noexcept
    {
        // An unconditional transfer ends its block; at the top level it ends the function, so it is rarer
        // there.
        return isTopLevel() && !_entropy.isOneIn(8);
    }

    uint32_t FunctionWriter::localOf(ValueType type)
    {
        auto candidates = std::vector<uint32_t> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, _randomLocals))
            if (_locals[index] == type)
                candidates.push_back(index);
        Require(!candidates.empty());
        return _entropy.pick(std::span<uint32_t const> { candidates });
    }

    uint32_t FunctionWriter::globalOf(ValueType type) const
    {
        auto const& globals = _profile.valueTypes;
        auto const global = std::ranges::find(globals, type);
        Require(global != globals.end());
        return static_cast<uint32_t>(std::distance(globals.begin(), global));
    }

    ValueType FunctionWriter::topOr(std::span<ValueType const> choices)
    {
        auto const& stack = top().stack;
        if (!stack.empty() && std::ranges::find(choices, stack.back().type) != choices.end())
            return stack.back().type;
        return _entropy.pick(choices);
    }

    uint64_t FunctionWriter::number(std::span<uint64_t const> edges)
    {
        switch (_entropy.below(4))
        {
            case 0: return _entropy.below(256);
            case 1: return _entropy.pick(edges);
            case 2: return _entropy.below(16);
            default: return _entropy.bits();
        }
    }

    Bytes FunctionWriter::vectorBytes()
    {
        auto bytes = littleEndian(number(I64Edges), 8);
        auto const high = littleEndian(number(F64Edges), 8);
        bytes.insert(bytes.end(), high.begin(), high.end());
        return bytes;
    }

    Bytes FunctionWriter::numberImmediate(binary::OpcodeInfo const& row)
    {
        using binary::ImmediateKind;
        switch (row.immediate)
        {
            case ImmediateKind::None: return {};
            case ImmediateKind::I32Const:
                return binary::testing::encodeS64(
                    static_cast<int32_t>(static_cast<uint32_t>(number(I32Edges))));
            case ImmediateKind::I64Const:
                return binary::testing::encodeS64(static_cast<int64_t>(number(I64Edges)));
            case ImmediateKind::F32Const: return littleEndian(number(F32Edges), 4);
            case ImmediateKind::F64Const: return littleEndian(number(F64Edges), 8);
            case ImmediateKind::V128Const: return vectorBytes();
            case ImmediateKind::Shuffle: {
                auto lanes = Bytes {};
                for ([[maybe_unused]] auto const lane: std::views::iota(0, 16))
                    lanes.push_back(static_cast<uint8_t>(_entropy.below(32)));
                return lanes;
            }
            case ImmediateKind::LaneIndex: return { static_cast<uint8_t>(_entropy.below(lanesOf(row))) };
            default: break;
        }
        Require(false); // a fixed-signature row of another immediate needs its case here
        return {};
    }

    Bytes FunctionWriter::constantOf(ValueType type)
    {
        using enum binary::ValueKind;
        auto const constant = [&](binary::Opcode opcode) {
            auto bytes = opcodeBytes(opcode);
            auto const immediate = numberImmediate(binary::opcodeInfo(opcode));
            bytes.insert(bytes.end(), immediate.begin(), immediate.end());
            return bytes;
        };
        switch (type.kind)
        {
            case I32: return constant(binary::Opcode::I32Const);
            case I64: return constant(binary::Opcode::I64Const);
            case F32: return constant(binary::Opcode::F32Const);
            case F64: return constant(binary::Opcode::F64Const);
            case V128: return constant(binary::Opcode::V128Const);
            case Ref: break;
        }
        if (type == binary::FuncRef && _entropy.isOneIn(2))
        {
            auto bytes = Bytes { 0xD2 };
            std::ranges::copy(u32(_entropy.below(_layout.functionCount())), std::back_inserter(bytes));
            return bytes;
        }
        auto bytes = Bytes { 0xD0 };
        std::ranges::copy(binary::testing::encodeHeapType(type.heap), std::back_inserter(bytes));
        return bytes;
    }

    void FunctionWriter::produce(ValueType type)
    {
        switch (_entropy.below(8))
        {
            case 0:
            case 1: instruction({ { 0x20 }, u32(localOf(type)) }); break;
            case 2: instruction({ { 0x23 }, u32(globalOf(type)) }); break;
            default: instruction({ constantOf(type) }); break;
        }
        push(type);
    }

    void FunctionWriter::push(ValueType type, Bits bits)
    {
        top().stack.push_back(StackValue { .type = type, .bits = bits });
    }

    void FunctionWriter::canonicalizeTop()
    {
        // x → local.tee s, const +nan, local.get s, local.get s, eq, select: x unless it is a NaN. The
        // scratch s is the declared local of the type; a local holds exact bits only, so it may be reused.
        auto& value = top().stack.back();
        auto const isSingle = value.type == binary::F32;
        auto const scratch = scratchOf(value.type);
        auto canonical = Bytes { isSingle ? uint8_t { 0x43 } : uint8_t { 0x44 } };
        if (isSingle)
            std::ranges::copy(littleEndian(numerics::CanonicalNanF32, 4), std::back_inserter(canonical));
        else
            std::ranges::copy(littleEndian(numerics::CanonicalNanF64, 8), std::back_inserter(canonical));
        instruction({ { 0x22 }, scratch });
        instruction({ canonical });
        instruction({ { 0x20 }, scratch });
        instruction({ { 0x20 }, scratch });
        instruction({ { isSingle ? uint8_t { 0x5B } : uint8_t { 0x61 } } }); // f32.eq, f64.eq
        instruction({ { 0x1B } });                                           // select
        instruction({ { 0x22 }, scratch });                                  // the local exact again
        value.bits = Bits::Exact;
    }

    Bytes FunctionWriter::scratchOf(ValueType type) const
    {
        return u32(static_cast<uint32_t>(
            _type.params.size()
            + std::distance(_profile.valueTypes.begin(), std::ranges::find(_profile.valueTypes, type))));
    }

    void FunctionWriter::canonicalizeVectorTop(VectorLanes lanes)
    {
        // v → local.tee s, v128.const +nan in every lane, local.get s, local.get s, <lanes>.eq,
        // v128.bitselect, local.tee s: each lane of v unless it is a NaN, the canonical NaN where it is; the
        // scratch exact again.
        auto const scratch = scratchOf(binary::V128);
        auto const isSingle = lanes == VectorLanes::F32x4;
        auto const canonical = isSingle ? numerics::splat<uint32_t>(numerics::CanonicalNanF32)
                                        : numerics::splat<uint64_t>(numerics::CanonicalNanF64);
        auto constant = opcodeBytes(binary::Opcode::V128Const);
        for (auto const half: canonical.lanes)
            std::ranges::copy(littleEndian(half, 8), std::back_inserter(constant));
        instruction({ { 0x22 }, scratch });
        instruction({ constant });
        instruction({ { 0x20 }, scratch });
        instruction({ { 0x20 }, scratch });
        instruction({ opcodeBytes(isSingle ? binary::Opcode::F32x4Eq : binary::Opcode::F64x2Eq) });
        instruction({ opcodeBytes(binary::Opcode::V128Bitselect) });
        instruction({ { 0x22 }, scratch });
    }

    uint64_t FunctionWriter::madeCost(std::span<ValueType const> types) const noexcept
    {
        auto cost = uint64_t { types.size() };
        if (_limits.nans == NanPolicy::Canonicalize)
            cost += NanCanonicalizationInstructions
                    * static_cast<uint64_t>(std::ranges::count_if(types, [](ValueType const& type) {
                          return type == binary::F32 || type == binary::F64;
                      }));
        return cost;
    }

    void FunctionWriter::produce(ValueType type, Operand role, AccessTarget target)
    {
        auto const isInteger = type == binary::I32 || type == binary::I64;
        if (role == Operand::Value || !isInteger || _entropy.isOneIn(8))
        {
            produce(type);
            return;
        }
        if (role == Operand::Address && _limits.accessEdges == AccessEdges::Biased && _entropy.isOneIn(2))
        {
            produceEdgeAddress(type, target);
            return;
        }
        auto const bytes = Memories[target.memory].minBytes();
        auto value = uint64_t { 0 };
        switch (role)
        {
            case Operand::Address:
                value = _entropy.isOneIn(8) ? bytes - _entropy.below(32) : _entropy.below(bytes - 16);
                break;
            case Operand::Count: value = _entropy.below(MaxCount + 1); break;
            case Operand::Index: value = _entropy.below(MaxIndex); break;
            case Operand::Value: break;
        }
        auto constant = Bytes { type == binary::I32 ? uint8_t { 0x41 } : uint8_t { 0x42 } };
        std::ranges::copy(binary::testing::encodeS64(static_cast<int64_t>(value)),
                          std::back_inserter(constant));
        instruction({ constant });
        push(type);
    }

    void FunctionWriter::produceEdgeAddress(ValueType type, AccessTarget target)
    {
        // Each edge is computed from memory.size at run time, so that no constant folding or bounds-check
        // elimination proves it (an index is proved only by a constant), and the end-relative ones follow a
        // grown memory's end. The access's static offset is subtracted, so that the address plus it is the
        // edge.
        using enum binary::Opcode;
        auto const isWide = type == binary::I64;
        auto const constant = [&](ValueType constantType, uint64_t value) {
            auto bytes = Bytes { constantType == binary::I32 ? uint8_t { 0x41 } : uint8_t { 0x42 } };
            auto const signedValue = constantType == binary::I32
                                         ? int64_t { static_cast<int32_t>(static_cast<uint32_t>(value)) }
                                         : static_cast<int64_t>(value);
            std::ranges::copy(binary::testing::encodeS64(signedValue), std::back_inserter(bytes));
            instruction({ bytes });
        };
        // The memory's end in bytes, of the address type, or of i64 for an i32 wrapped from it.
        auto const end = [&](ValueType endType) {
            instruction({ opcodeBytes(MemorySize), u32(target.memory) });
            if (endType == binary::I64 && !isWide)
                instruction({ opcodeBytes(I64ExtendI32U) });
            constant(endType, Memories[target.memory].pageSizeLog2);
            instruction({ opcodeBytes(endType == binary::I64 ? I64Shl : I32Shl) });
        };
        auto const endLess = [&](ValueType endType, uint64_t bytes) {
            end(endType);
            constant(endType, bytes);
            instruction({ opcodeBytes(endType == binary::I64 ? I64Sub : I32Sub) });
        };
        // An offset past the memory's initial end (a guard's) is not subtracted: the end less it would wrap,
        // and the access lies past the end through its offset alone.
        auto const requested = target.offset.value_or(0);
        auto const offset =
            requested + target.accessBytes <= Memories[target.memory].minBytes() ? requested : uint64_t { 0 };
        switch (_entropy.pick(std::span { AddressEdges }))
        {
            case AddressEdge::LastAccess: endLess(type, target.accessBytes + offset); break;
            case AddressEdge::Straddling: endLess(type, target.accessBytes + offset - 1); break;
            case AddressEdge::End: endLess(type, offset); break;
            case AddressEdge::AddressTop:
                // memory.size | -1: all ones, of a value no fold sees.
                instruction({ opcodeBytes(MemorySize), u32(target.memory) });
                constant(type, ~uint64_t { 0 });
                instruction({ opcodeBytes(isWide ? I64Or : I32Or) });
                break;
            case AddressEdge::WrappedWord: {
                // An index within the memory, in an i64 whose upper word is not zero: wrapped to i32 for a
                // 32-bit memory, the whole word (far out of bounds) for a 64-bit one.
                constexpr auto WordBits = 32U;
                auto const upper = uint64_t { 1 } + _entropy.below(std::numeric_limits<uint32_t>::max());
                endLess(binary::I64, target.accessBytes + offset + _entropy.below(32));
                constant(binary::I64, upper << WordBits);
                instruction({ opcodeBytes(I64Or) });
                if (!isWide)
                    instruction({ opcodeBytes(I32WrapI64) });
                break;
            }
        }
        push(type);
    }

    uint64_t FunctionWriter::offsetFor(AccessTarget target)
    {
        auto const bytes = Memories[target.memory].minBytes();
        if (_limits.accessEdges == AccessEdges::Biased && _entropy.isOneIn(4))
        {
            auto const guard = _entropy.pick(std::span { runtime::MemoryLayoutTable }).guardBytes;
            switch (_entropy.pick(std::span { OffsetEdges }))
            {
                case OffsetEdge::GuardLessSize: return guard - target.accessBytes;
                case OffsetEdge::Guard: return guard;
            }
        }
        return _entropy.isOneIn(16) ? bytes - _entropy.below(32) : uint64_t { _entropy.below(64) };
    }

    BlockSignature FunctionWriter::blockSignature(BlockParams params)
    {
        switch (_entropy.below(4))
        {
            case 0: return { .encoding = { 0x40 }, .params = {}, .results = {} };
            case 1:
            case 2: {
                auto const type = _entropy.pick(std::span<ValueType const> { _profile.valueTypes });
                return { .encoding = binary::testing::encodeValueType(type),
                         .params = {},
                         .results = { type } };
            }
            default: break;
        }
        auto const index =
            static_cast<uint32_t>(CaughtRefType + _entropy.below(_layout.types.size() - CaughtRefType));
        auto const& type = _layout.types[index];
        if (params == BlockParams::None && !type.params.empty())
            return { .encoding = { 0x40 }, .params = {}, .results = {} };
        return { .encoding = binary::testing::encodeS64(index),
                 .params = type.params,
                 .results = type.results };
    }

    std::size_t FunctionWriter::branchTarget()
    {
        // Every block's label, a loop's too: its head tests its counter.
        return _entropy.below(_frames.size());
    }

    std::optional<std::size_t> FunctionWriter::frameLabelled(std::span<ValueType const> types)
    {
        auto frames = std::vector<std::size_t> {};
        for (auto const frame: std::views::iota(std::size_t { 0 }, _frames.size()))
            if (std::ranges::equal(labelTypes(frame), types))
                frames.push_back(frame);
        if (frames.empty())
            return std::nullopt;
        return _entropy.pick(std::span<std::size_t const> { frames });
    }

    uint32_t FunctionWriter::labelIndexOf(std::size_t frame) const noexcept
    {
        return static_cast<uint32_t>(_frames.size() - 1 - frame);
    }

    SinkOperands FunctionWriter::sinksOf(std::size_t frame, std::size_t values) noexcept
    {
        // A branch to the function's own frame returns its values: a sink.
        return frame == 0 ? allOf(values) : SinkOperands {};
    }

    std::vector<ValueType> FunctionWriter::labelTypes(std::size_t frame) const
    {
        auto const& target = _frames[frame];
        return target.kind == FrameKind::Loop ? target.params : target.results;
    }

    std::optional<uint32_t> FunctionWriter::tailCallee()
    {
        auto callees = std::vector<uint32_t> {};
        for (auto const function: std::views::iota(uint32_t { 0 }, _layout.functionCount()))
            if (_layout.typeOf(function).results == _type.results)
                callees.push_back(function);
        if (callees.empty())
            return std::nullopt;
        return _entropy.pick(std::span<uint32_t const> { callees });
    }

    std::optional<uint32_t> FunctionWriter::tailType()
    {
        auto types = std::vector<uint32_t> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_layout.types.size())))
            if (_layout.types[index].results == _type.results)
                types.push_back(index);
        if (types.empty())
            return std::nullopt;
        return _entropy.pick(std::span<uint32_t const> { types });
    }

    /// One of the module's tables of functions; of its only one, which takes no entropy, unless it imports
    /// one.
    uint32_t FunctionWriter::functionTable()
    {
        return _entropy.pick(std::span<uint32_t const> { _layout.functionTables });
    }

    /// The slot an indirect call by @p opcode aims at, of a type whose results are the function's for a tail
    /// call; none for a call whose index and type are drawn.
    std::optional<AimedSlot> FunctionWriter::aimedSlot(binary::Opcode opcode)
    {
        if (_layout.aimedSlots.empty() || _entropy.isOneIn(4))
            return std::nullopt;
        auto slots = std::vector<AimedSlot> {};
        std::ranges::copy_if(_layout.aimedSlots, std::back_inserter(slots), [&](AimedSlot const& aimed) {
            return opcode != binary::Opcode::ReturnCallIndirect
                   || _layout.types[aimed.typeIndex].results == _type.results;
        });
        if (slots.empty())
            return std::nullopt;
        return _entropy.pick(std::span<AimedSlot const> { slots });
    }

    /// One of the module's tables of @p element.
    uint32_t FunctionWriter::tableLike(ValueType element)
    {
        auto tables = std::vector<uint32_t> {};
        for (auto const table: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_layout.tables.size())))
            if (_layout.tables[table] == element)
                tables.push_back(table);
        return _entropy.pick(std::span<uint32_t const> { tables });
    }

    Emission FunctionWriter::emitFixed(binary::OpcodeInfo const& row)
    {
        auto const statement =
            std::ranges::find(FloatMemoryOperations, row.opcode, &FloatMemoryRow::operation);
        if (statement != FloatMemoryOperations.end() && _entropy.isOneIn(2))
            return emitFloatMemoryStatement(*statement);
        auto const& signature = binary::signatureInfo(row.signature);
        auto const params = valueTypesOf(signature.paramKinds());
        auto const effect = nanEffectOf(row.opcode);
        auto const observes = effect == NanEffect::ObservesSign || effect == NanEffect::ObservesBits;
        if (_limits.relaxedOperands == RelaxedOperands::Unambiguous && numerics::isRelaxed(row.opcode))
            prepareUnambiguous(row.opcode, params);
        else
            prepare(params, observes ? lastOf(params.size()) : SinkOperands {});
        auto const firstBits =
            params.empty() ? Bits::Exact : top().stack[top().stack.size() - params.size()].bits;
        popAll(params.size());
        instruction({ opcodeBytes(row.opcode), numberImmediate(row) });
        auto bits = Bits::Exact;
        if (effect == NanEffect::Produces)
            bits = Bits::EngineDependent;
        else if (effect == NanEffect::Propagates || effect == NanEffect::ObservesSign)
            bits = firstBits;
        pushAll(valueTypesOf(signature.resultKinds()), bits);
        if (_limits.nans == NanPolicy::Canonicalize)
            if (auto const lanes = vectorNanLanesOf(row.opcode))
                canonicalizeVectorTop(*lanes);
        return Emission::Written;
    }

    void FunctionWriter::prepareUnambiguous(binary::Opcode opcode, std::span<ValueType const> params)
    {
        // An operand on the stack is conditioned only on top; when a lower one needs it too, every operand is
        // made afresh, each conditioned as it is made.
        auto steps = RelaxedConditioning | std::views::filter([opcode](ConditioningStep const& step) {
                         return step.opcode == opcode;
                     });
        auto const top = params.size() - 1;
        if (std::ranges::all_of(steps, [top](ConditioningStep const& step) { return step.operand == top; }))
        {
            prepare(params);
            for (auto const& step: steps)
                condition(step);
            return;
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, params.size()))
        {
            produce(params[index]);
            for (auto const& step: steps)
                if (step.operand == index)
                    condition(step);
        }
    }

    void FunctionWriter::condition(ConditioningStep const& step)
    {
        auto constant = opcodeBytes(binary::Opcode::V128Const);
        for (auto const half: step.constant.lanes)
            std::ranges::copy(littleEndian(half, 8), std::back_inserter(constant));
        instruction({ constant });
        instruction({ opcodeBytes(step.combine) });
    }

    Emission FunctionWriter::emitFloatMemoryStatement(FloatMemoryRow const& row)
    {
        // store(a, op(x, load(b))) on memory 0: the store's address first, then the operation's operands.
        auto const memarg = [&] {
            auto bytes = u32(row.alignmentLog2);
            std::ranges::copy(binary::testing::encodeU64(_entropy.below(64)), std::back_inserter(bytes));
            return bytes;
        };
        auto const target = AccessTarget { .memory = 0, .accessBytes = uint32_t { 1 } << row.alignmentLog2 };
        produce(binary::I32, Operand::Address, target);
        produce(row.type);
        produce(binary::I32, Operand::Address, target);
        popAll(1);
        instruction({ opcodeBytes(row.load), memarg() });
        push(row.type);
        popAll(2);
        instruction({ opcodeBytes(row.operation) });
        push(row.type, Bits::EngineDependent);
        canonicalizeSinks(std::array { binary::I32, row.type }, lastOf(2));
        popAll(2);
        instruction({ opcodeBytes(row.store), memarg() });
        return Emission::Written;
    }

    Emission FunctionWriter::emitAccess(binary::OpcodeInfo const& row)
    {
        auto const& access = binary::memoryAccessRowOf(row.opcode);
        // Memory 0, the cached one, three times in four.
        auto const memory = _entropy.isOneIn(4) ? 1 + _entropy.below(Memories.size() - 1) : uint32_t { 0 };
        auto const isLoad = access.access == binary::MemoryAccessKind::Load;
        auto params = std::vector<ValueType> { addressOf(memory) };
        auto roles = std::vector<Operand> { Operand::Address };
        if (!isLoad || access.shape == binary::VectorShape::Lane)
        {
            params.push_back(valueTypeOf(access.value));
            roles.push_back(Operand::Value);
        }
        // A store observes its value's bits. Edge addresses subtract the offset, drawn first for them; the
        // default draws it after, as it always did (ModuleGenerator.rareEdgesGenerateAsBefore).
        auto target = AccessTarget { .memory = memory, .accessBytes = access.width };
        if (_limits.accessEdges == AccessEdges::Biased)
            target.offset = offsetFor(target);
        prepare(params, roles, target, isLoad ? SinkOperands {} : lastOf(params.size()));
        popAll(params.size());
        // The alignment's bit 6 says a memory index follows it (multi-memory).
        constexpr auto MemoryIndexFlag = uint32_t { 0x40 };
        auto const alignment = _entropy.below(access.naturalAlignment() + 1);
        auto memarg = u32(memory == 0 ? alignment : alignment | MemoryIndexFlag);
        if (memory != 0)
            std::ranges::copy(u32(memory), std::back_inserter(memarg));
        auto const offset = target.offset ? *target.offset : offsetFor(target);
        std::ranges::copy(binary::testing::encodeU64(offset), std::back_inserter(memarg));
        if (row.immediate == binary::ImmediateKind::MemArgLane)
            memarg.push_back(static_cast<uint8_t>(_entropy.below(lanesOf(row))));
        instruction({ opcodeBytes(row.opcode), memarg });
        if (isLoad)
            push(valueTypeOf(access.value));
        return Emission::Written;
    }

    Emission FunctionWriter::emitUnreachable(binary::OpcodeInfo const& /*row*/)
    {
        if (isTerminatorSkipped() || !_entropy.isOneIn(2))
            return Emission::Skipped;
        instruction({ { 0x00 } });
        markUnreachable();
        return Emission::Written;
    }

    Emission FunctionWriter::emitBlock(binary::OpcodeInfo const& /*row*/)
    {
        if (depth() >= _limits.maxNesting)
            return Emission::Skipped;
        auto signature = blockSignature(BlockParams::Allowed);
        prepare(signature.params);
        popAll(signature.params.size());
        instruction({ { 0x02 }, signature.encoding });
        auto stack = valuesOf(signature.params, Bits::EngineDependent);
        _frames.push_back(Frame { .kind = FrameKind::Block,
                                  .params = std::move(signature.params),
                                  .results = std::move(signature.results),
                                  .stack = std::move(stack),
                                  .reach = Reachability::Reachable,
                                  .branch = IfBranch::Then,
                                  .counter = 0 });
        return Emission::Written;
    }

    Emission FunctionWriter::emitLoop(binary::OpcodeInfo const& /*row*/)
    {
        // block $exit, loop: the head leaves through $exit when the counter is zero, else decrements it, so
        // every branch to the loop, its own back edge or any other, is bounded by the counter.
        if (depth() + 2 > _limits.maxNesting || _loops >= _counters)
            return Emission::Skipped;
        auto signature = blockSignature(BlockParams::None);
        // The counter starts at 1 to 4 iterations, now and then up to 64.
        auto const iterations = 1 + (_entropy.isOneIn(8) ? _entropy.below(64) : _entropy.below(4));
        auto const counter = _randomLocals + _loops;
        instruction({ { 0x41 }, binary::testing::encodeS64(iterations) });
        instruction({ { 0x21 }, u32(counter) });
        instruction({ { 0x02, 0x40 } });
        _frames.push_back(Frame { .kind = FrameKind::Block,
                                  .params = {},
                                  .results = {},
                                  .stack = {},
                                  .reach = Reachability::Reachable,
                                  .branch = IfBranch::Then,
                                  .counter = 0 });
        instruction({ { 0x03 }, signature.encoding });
        instruction({ { 0x20 }, u32(counter) }); // local.get
        instruction({ { 0x45 } });               // i32.eqz
        instruction({ { 0x0D, 0x01 } });         // br_if $exit
        instruction({ { 0x20 }, u32(counter) }); // local.get
        instruction({ { 0x41, 0x01 } });         // i32.const 1
        instruction({ { 0x6B } });               // i32.sub
        instruction({ { 0x21 }, u32(counter) }); // local.set
        _frames.push_back(Frame { .kind = FrameKind::Loop,
                                  .params = {},
                                  .results = std::move(signature.results),
                                  .stack = {},
                                  .reach = Reachability::Reachable,
                                  .branch = IfBranch::Then,
                                  .counter = counter });
        ++_loops;
        return Emission::Written;
    }

    Emission FunctionWriter::emitIf(binary::OpcodeInfo const& /*row*/)
    {
        if (depth() >= _limits.maxNesting)
            return Emission::Skipped;
        auto signature = blockSignature(BlockParams::Allowed);
        prepare(concatenated(signature.params, { binary::I32 }));
        popAll(signature.params.size() + 1);
        instruction({ { 0x04 }, signature.encoding });
        auto stack = valuesOf(signature.params, Bits::EngineDependent);
        _frames.push_back(Frame { .kind = FrameKind::If,
                                  .params = std::move(signature.params),
                                  .results = std::move(signature.results),
                                  .stack = std::move(stack),
                                  .reach = Reachability::Reachable,
                                  .branch = IfBranch::Then,
                                  .counter = 0 });
        return Emission::Written;
    }

    Emission FunctionWriter::emitElse(binary::OpcodeInfo const& /*row*/)
    {
        if (top().kind != FrameKind::If || top().branch != IfBranch::Then)
            return Emission::Skipped;
        auto const results = top().results;
        fixStack(results);
        instruction({ { 0x05 } });
        auto& frame = top();
        frame.stack = valuesOf(frame.params, Bits::EngineDependent);
        frame.branch = IfBranch::Else;
        return Emission::Written;
    }

    Emission FunctionWriter::emitEnd(binary::OpcodeInfo const& /*row*/)
    {
        if (isTopLevel())
            return Emission::Skipped;
        close();
        return Emission::Written;
    }

    Emission FunctionWriter::emitTryTable(binary::OpcodeInfo const& /*row*/)
    {
        if (depth() + 2 > _limits.maxNesting)
            return Emission::Skipped;
        // A block whose label the clauses branch to, then the try_table inside it.
        auto const& handler = _entropy.pick(handlerShapes());
        auto label = Bytes { 0x40 };
        if (handler.label.size() == 1)
            label = binary::testing::encodeValueType(handler.label.front());
        else if (handler.label.size() == 2)
            label = binary::testing::encodeS64(CaughtRefType);
        instruction({ { 0x02 }, label });
        _frames.push_back(Frame { .kind = FrameKind::Block,
                                  .params = {},
                                  .results = handler.label,
                                  .stack = {},
                                  .reach = Reachability::Reachable,
                                  .branch = IfBranch::Then,
                                  .counter = 0 });
        auto signature = blockSignature(BlockParams::None);
        auto const count = 1 + _entropy.below(MaxCatchClauses);
        auto clauses = u32(count);
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        {
            auto const& clause = _entropy.pick(std::span { handler.clauses });
            clauses.push_back(static_cast<uint8_t>(clause.kind));
            if (clause.kind == CatchKind::Catch || clause.kind == CatchKind::CatchRef)
                std::ranges::copy(u32(clause.tag), std::back_inserter(clauses));
            // A label of the clause's types: the block around, or another, a loop's among them. Catch labels
            // skip the try_table's own, so the block around is label 0.
            auto const target = frameLabelled(handler.label);
            Require(target.has_value());
            std::ranges::copy(u32(labelIndexOf(*target)), std::back_inserter(clauses));
        }
        instruction({ { 0x1F }, signature.encoding, clauses });
        _frames.push_back(Frame { .kind = FrameKind::TryTable,
                                  .params = {},
                                  .results = std::move(signature.results),
                                  .stack = {},
                                  .reach = Reachability::Reachable,
                                  .branch = IfBranch::Then,
                                  .counter = 0 });
        return Emission::Written;
    }

    Emission FunctionWriter::emitThrow(binary::OpcodeInfo const& /*row*/)
    {
        if (isTerminatorSkipped())
            return Emission::Skipped;
        auto const tag = _entropy.below(_profile.tags.size());
        auto const params = _layout.types[_profile.tags[tag]].params;
        prepare(params);
        instruction({ { 0x08 }, u32(tag) });
        markUnreachable();
        return Emission::Written;
    }

    Emission FunctionWriter::emitThrowRef(binary::OpcodeInfo const& /*row*/)
    {
        if (isTerminatorSkipped())
            return Emission::Skipped;
        prepare(std::array { binary::ExnRef });
        instruction({ { 0x0A } });
        markUnreachable();
        return Emission::Written;
    }

    Emission FunctionWriter::emitBr(binary::OpcodeInfo const& /*row*/)
    {
        if (isTerminatorSkipped())
            return Emission::Skipped;
        auto const target = branchTarget();
        auto const types = labelTypes(target);
        prepare(types, sinksOf(target, types.size()));
        instruction({ { 0x0C }, u32(labelIndexOf(target)) });
        markUnreachable();
        return Emission::Written;
    }

    Emission FunctionWriter::emitBrIf(binary::OpcodeInfo const& /*row*/)
    {
        auto const target = branchTarget();
        auto const types = labelTypes(target);
        if (_entropy.isOneIn(2))
        {
            // A comparison right before the br_if, which the interpreter fuses into one branch.
            auto const& compare = *_entropy.pick(comparisons());
            auto const operands = valueTypesOf(binary::signatureInfo(compare.signature).paramKinds());
            auto stack = concatenated(types, {});
            stack.insert(stack.end(), operands.begin(), operands.end());
            prepare(stack, sinksOf(target, types.size()));
            popAll(operands.size());
            instruction({ opcodeBytes(compare.opcode) });
        }
        else
        {
            prepare(concatenated(types, { binary::I32 }), sinksOf(target, types.size()));
            popAll(1);
        }
        instruction({ { 0x0D }, u32(labelIndexOf(target)) });
        return Emission::Written;
    }

    Emission FunctionWriter::emitBrTable(binary::OpcodeInfo const& /*row*/)
    {
        if (isTerminatorSkipped())
            return Emission::Skipped;
        auto const fallback = branchTarget();
        auto const types = labelTypes(fallback);
        auto matching = std::vector<std::size_t> {};
        for (auto const frame: std::views::iota(std::size_t { 0 }, _frames.size()))
            if (labelTypes(frame) == types)
                matching.push_back(frame);
        auto const count = _entropy.below(MaxBranchTableLabels + 1);
        auto labels = u32(count);
        auto leavesTheFunction = fallback == 0;
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        {
            auto const label = _entropy.pick(std::span<std::size_t const> { matching });
            leavesTheFunction = leavesTheFunction || label == 0;
            std::ranges::copy(u32(labelIndexOf(label)), std::back_inserter(labels));
        }
        std::ranges::copy(u32(labelIndexOf(fallback)), std::back_inserter(labels));
        prepare(concatenated(types, { binary::I32 }),
                leavesTheFunction ? allOf(types.size()) : SinkOperands {});
        instruction({ { 0x0E }, labels });
        markUnreachable();
        return Emission::Written;
    }

    Emission FunctionWriter::emitReturn(binary::OpcodeInfo const& /*row*/)
    {
        if (isTerminatorSkipped())
            return Emission::Skipped;
        prepare(_type.results, allOf(_type.results.size()));
        instruction({ { 0x0F } });
        markUnreachable();
        return Emission::Written;
    }

    Emission FunctionWriter::emitCall(binary::OpcodeInfo const& row)
    {
        auto const isTail = row.opcode == binary::Opcode::ReturnCall;
        if (isTail && isTerminatorSkipped())
            return Emission::Skipped;
        auto const callee = isTail ? tailCallee() : std::optional { _entropy.below(_layout.functionCount()) };
        if (!callee)
            return Emission::Skipped;
        auto const type = _layout.typeOf(*callee);
        prepare(type.params, allOf(type.params.size()));
        popAll(type.params.size());
        instruction({ opcodeBytes(row.opcode), u32(*callee) });
        if (isTail)
            markUnreachable();
        else
            pushAll(type.results, Bits::Exact); // a callee canonicalizes what it returns
        return Emission::Written;
    }

    Emission FunctionWriter::emitCallIndirect(binary::OpcodeInfo const& row)
    {
        auto const isTail = row.opcode == binary::Opcode::ReturnCallIndirect;
        if (isTail && isTerminatorSkipped())
            return Emission::Skipped;
        auto const aimed = aimedSlot(row.opcode);
        auto const drawnType = [&] {
            return isTail ? tailType() : std::optional { _entropy.below(_layout.types.size()) };
        };
        auto const typeIndex = aimed ? std::optional { aimed->typeIndex } : drawnType();
        if (!typeIndex)
            return Emission::Skipped;
        auto const type = _layout.types[*typeIndex];
        if (aimed)
        {
            prepare(type.params, allOf(type.params.size()));
            popAll(type.params.size());
            instruction({ { 0x41 }, binary::testing::encodeS64(aimed->slot) });
            instruction({ opcodeBytes(row.opcode), u32(*typeIndex), u32(aimed->table) });
        }
        else
        {
            auto roles = std::vector<Operand>(type.params.size(), Operand::Value);
            roles.push_back(Operand::Index);
            prepare(concatenated(type.params, { binary::I32 }),
                    roles,
                    AccessTarget {},
                    allOf(type.params.size()));
            popAll(type.params.size() + 1);
            instruction({ opcodeBytes(row.opcode), u32(*typeIndex), u32(functionTable()) });
        }
        if (isTail)
            markUnreachable();
        else
            pushAll(type.results, Bits::Exact); // a callee canonicalizes what it returns
        return Emission::Written;
    }

    Emission FunctionWriter::emitCallRef(binary::OpcodeInfo const& row)
    {
        auto const isTail = row.opcode == binary::Opcode::ReturnCallRef;
        if (isTail && isTerminatorSkipped())
            return Emission::Skipped;
        auto const callee = isTail ? tailCallee() : std::optional { _entropy.below(_layout.functionCount()) };
        if (!callee)
            return Emission::Skipped;
        auto const typeIndex = _layout.functionTypes[*callee];
        auto const type = _layout.types[typeIndex];
        prepare(type.params, allOf(type.params.size()));
        popAll(type.params.size());
        // The callee as a typed reference: ref.func, or now and then the null of its type, which traps.
        if (_entropy.isOneIn(8))
            instruction({ { 0xD0 },
                          binary::testing::encodeHeapType(binary::HeapType {
                              .kind = binary::AbstractHeapType::Concrete, .typeIndex = typeIndex }) });
        else
            instruction({ { 0xD2 }, u32(*callee) });
        instruction({ opcodeBytes(row.opcode), u32(typeIndex) });
        if (isTail)
            markUnreachable();
        else
            pushAll(type.results, Bits::Exact); // a callee canonicalizes what it returns
        return Emission::Written;
    }

    Emission FunctionWriter::emitDrop(binary::OpcodeInfo const& /*row*/)
    {
        if (top().stack.empty())
            return Emission::Skipped;
        instruction({ { 0x1A } });
        popAll(1);
        return Emission::Written;
    }

    Emission FunctionWriter::emitSelect(binary::OpcodeInfo const& row)
    {
        auto const isTyped = row.opcode == binary::Opcode::SelectTyped;
        auto const type = isTyped ? topOr(_profile.valueTypes) : topOr(_profile.selectableTypes);
        prepare(std::array { type, type, binary::I32 });
        auto const& operands = top().stack;
        auto const bits = std::max(operands[operands.size() - 3].bits, operands[operands.size() - 2].bits);
        popAll(3);
        if (isTyped)
            instruction({ { 0x1C, 0x01 }, binary::testing::encodeValueType(type) });
        else
            instruction({ { 0x1B } });
        push(type, bits);
        return Emission::Written;
    }

    Emission FunctionWriter::emitLocal(binary::OpcodeInfo const& row)
    {
        if (row.opcode == binary::Opcode::LocalGet)
        {
            auto const local = _entropy.below(_randomLocals);
            instruction({ { 0x20 }, u32(local) });
            push(_locals[local]);
            return Emission::Written;
        }
        // A local holds exact bits only, so that every local.get is exact: a value goes in canonicalized.
        auto const local =
            top().stack.empty() ? _entropy.below(_randomLocals) : localOf(top().stack.back().type);
        prepare(std::array { _locals[local] }, allOf(1));
        instruction({ opcodeBytes(row.opcode), u32(local) });
        if (row.opcode == binary::Opcode::LocalSet)
            popAll(1);
        return Emission::Written;
    }

    Emission FunctionWriter::emitGlobal(binary::OpcodeInfo const& row)
    {
        if (row.opcode == binary::Opcode::GlobalGet)
        {
            auto const global = _entropy.below(_profile.valueTypes.size());
            instruction({ { 0x23 }, u32(global) });
            push(_profile.valueTypes[global]);
            return Emission::Written;
        }
        auto const type = topOr(_profile.valueTypes);
        prepare(std::array { type }, allOf(1));
        popAll(1);
        instruction({ { 0x24 }, u32(globalOf(type)) });
        return Emission::Written;
    }

    Emission FunctionWriter::emitTable(binary::OpcodeInfo const& row)
    {
        using enum binary::Opcode;
        using binary::I32;
        auto const table = _entropy.below(_layout.tables.size());
        auto const element = _layout.tables[table];
        auto const opcode = opcodeBytes(row.opcode);
        switch (row.opcode)
        {
            case TableGet:
                prepare(std::array { I32 }, std::array { Operand::Index });
                popAll(1);
                instruction({ opcode, u32(table) });
                push(element);
                break;
            case TableSet:
                prepare(std::array { I32, element }, std::array { Operand::Index, Operand::Value });
                popAll(2);
                instruction({ opcode, u32(table) });
                break;
            case TableInit:
                prepare(std::array { I32, I32, I32 },
                        std::array { Operand::Index, Operand::Index, Operand::Count });
                popAll(3);
                instruction({ opcode, u32(_entropy.below(ElementSegments)), u32(functionTable()) });
                break;
            case ElemDrop: instruction({ opcode, u32(_entropy.below(ElementSegments)) }); break;
            case TableCopy:
                prepare(std::array { I32, I32, I32 },
                        std::array { Operand::Index, Operand::Index, Operand::Count });
                popAll(3);
                instruction({ opcode, u32(table), u32(tableLike(element)) });
                break;
            case TableGrow:
                prepare(std::array { element, I32 }, std::array { Operand::Value, Operand::Count });
                popAll(2);
                instruction({ opcode, u32(table) });
                push(I32);
                break;
            case TableSize:
                instruction({ opcode, u32(table) });
                push(I32);
                break;
            case TableFill:
                prepare(std::array { I32, element, I32 },
                        std::array { Operand::Index, Operand::Value, Operand::Count });
                popAll(3);
                instruction({ opcode, u32(table) });
                break;
            default: Require(false); // specialRows() names this emitter for table instructions only
        }
        return Emission::Written;
    }

    Emission FunctionWriter::emitMemory(binary::OpcodeInfo const& row)
    {
        using enum binary::Opcode;
        using binary::I32;
        auto const memory = _entropy.below(Memories.size());
        auto const address = addressOf(memory);
        auto const opcode = opcodeBytes(row.opcode);
        switch (row.opcode)
        {
            case MemorySize:
                instruction({ opcode, u32(memory) });
                push(address);
                break;
            case MemoryGrow:
                prepare(
                    std::array { address }, std::array { Operand::Count }, AccessTarget { .memory = memory });
                instruction({ opcode, u32(memory) });
                break;
            case MemoryInit:
                prepare(std::array { address, I32, I32 },
                        std::array { Operand::Address, Operand::Count, Operand::Count },
                        AccessTarget { .memory = memory });
                popAll(3);
                instruction({ opcode, u32(_entropy.below(DataSegments)), u32(memory) });
                break;
            case DataDrop: instruction({ opcode, u32(_entropy.below(DataSegments)) }); break;
            case MemoryCopy:
                prepare(std::array { address, address, address },
                        std::array { Operand::Address, Operand::Address, Operand::Count },
                        AccessTarget { .memory = memory });
                popAll(3);
                instruction({ opcode, u32(memory), u32(memory) });
                break;
            case MemoryFill:
                prepare(std::array { address, I32, address },
                        std::array { Operand::Address, Operand::Value, Operand::Count },
                        AccessTarget { .memory = memory });
                popAll(3);
                instruction({ opcode, u32(memory) });
                break;
            default: Require(false); // specialRows() names this emitter for memory instructions only
        }
        return Emission::Written;
    }

    Emission FunctionWriter::emitReference(binary::OpcodeInfo const& row)
    {
        using enum binary::Opcode;
        switch (row.opcode)
        {
            case RefNull: {
                auto const type = _entropy.pick(std::span<ValueType const> { _profile.referenceTypes });
                instruction({ { 0xD0 }, binary::testing::encodeHeapType(type.heap) });
                push(type);
                break;
            }
            case RefIsNull:
                prepare(std::array { topOr(_profile.referenceTypes) });
                popAll(1);
                instruction({ { 0xD1 } });
                push(binary::I32);
                break;
            case RefFunc:
                instruction({ { 0xD2 }, u32(_entropy.below(_layout.functionCount())) });
                push(binary::FuncRef);
                break;
            case RefAsNonNull:
                // The non-null reference is kept as its nullable type, which every use of it accepts.
                prepare(std::array { topOr(_profile.referenceTypes) });
                instruction({ { 0xD4 } });
                break;
            default: Require(false); // specialRows() names this emitter for reference instructions only
        }
        return Emission::Written;
    }

    Emission FunctionWriter::emitBranchOnNull(binary::OpcodeInfo const& row)
    {
        // A block of its own, whose label it branches to: the null leaves it (br_on_null), or the non-null
        // reference does, as the block's result, and the null falls through to a null result
        // (br_on_non_null).
        if (depth() >= _limits.maxNesting)
            return Emission::Skipped;
        auto const isOnNull = row.opcode == binary::Opcode::BrOnNull;
        if (isOnNull && _entropy.isOneIn(2))
        {
            // Or to an enclosing label of no values, a loop's among them; the non-null reference stays.
            if (auto const target = frameLabelled({}))
            {
                prepare(std::array { topOr(_profile.referenceTypes) });
                instruction({ opcodeBytes(row.opcode), u32(labelIndexOf(*target)) });
                return Emission::Written;
            }
        }
        auto const type = _entropy.pick(std::span<ValueType const> { _profile.referenceTypes });
        instruction({ { 0x02 }, isOnNull ? Bytes { 0x40 } : binary::testing::encodeValueType(type) });
        produce(type);
        popAll(1);
        instruction({ opcodeBytes(row.opcode), u32(0) });
        if (isOnNull)
            instruction({ { 0x1A } });
        else
            instruction({ { 0xD0 }, binary::testing::encodeHeapType(type.heap) });
        instruction({ { 0x0B } });
        if (!isOnNull)
            push(type);
        return Emission::Written;
    }

    // -----------------------------------------------------------------------------------------------------------
    // Program shapes: functions that reach the hard edges no random body does

    /// What a defined function's body is.
    enum class FunctionBody : uint8_t
    {
        Random,         ///< Written by FunctionWriter.
        UnwindEntry,    ///< Calls the unwind worker after it with a depth of hundreds of frames.
        UnwindWorker,   ///< Recurses inside eight blocks, and throws at the bottom: one unwind past them all.
        ExceptionChurn, ///< Throws and catches more exceptions than the store holds, which sweeps.
    };

    /// A program shape: the bodies of its consecutive functions, the most instructions and the deepest
    /// nesting any of them has, and the feature it needs.
    struct ProgramShape
    {
        std::vector<FunctionBody> bodies;
        uint32_t instructions;
        uint32_t nesting;
        Feature feature; ///< A mode without it never picks the shape.
    };

    /// The labels the unwind worker nests its recursion in, and the least frames it recurses: with the frame
    /// itself, 9 items an unwind counts per frame, past runtime::UnwindPollItems (4'096) in 600 frames, and
    /// within differential::FuzzLimits' call depth (1'000) at the most, 855.
    constexpr auto UnwindLabels = uint32_t { 8 };
    constexpr auto UnwindLeastDepth = uint32_t { 600 };
    constexpr auto UnwindDepthSpread = uint32_t { 256 };

    /// The exceptions the churn throws: twice the 64 differential::FuzzLimits lets the store hold.
    constexpr auto ChurnThrows = int64_t { 128 };

    [[nodiscard]] std::span<ProgramShape const> programShapes()
    {
        static auto const shapes = std::vector<ProgramShape> {
            { .bodies = { FunctionBody::UnwindEntry, FunctionBody::UnwindWorker },
              .instructions = 5 + 4 + (2 * UnwindLabels),
              .nesting = UnwindLabels,
              .feature = Feature::ExceptionHandling },
            { .bodies = { FunctionBody::ExceptionChurn },
              .instructions = 14,
              .nesting = 3,
              .feature = Feature::ExceptionHandling },
        };
        return shapes;
    }

    /// The type of a function of @p body; a random one's is chosen elsewhere.
    [[nodiscard]] uint32_t shapeTypeOf(FunctionBody body)
    {
        return body == FunctionBody::UnwindWorker ? TagPayloadType : EmptyType;
    }

    /// A function's declared locals and its body without the final end.
    struct WrittenFunction
    {
        std::vector<ValueType> locals;
        Bytes body;
    };

    /// The unwind's entry: i32.const depth, call worker.
    [[nodiscard]] WrittenFunction unwindEntry(Entropy& entropy, uint32_t worker)
    {
        auto body = Bytes { 0x41 };
        std::ranges::copy(binary::testing::encodeS64(UnwindLeastDepth + entropy.below(UnwindDepthSpread)),
                          std::back_inserter(body));
        body.push_back(0x10);
        std::ranges::copy(u32(worker), std::back_inserter(body));
        return { .locals = {}, .body = std::move(body) };
    }

    /// The unwind's worker, (param i32): at 0 it throws tag 0, else it calls itself with one less inside
    /// UnwindLabels blocks.
    [[nodiscard]] WrittenFunction unwindWorker(uint32_t self)
    {
        auto body = Bytes {
            0x20, 0x00, 0x45, 0x04, 0x40, 0x08, 0x00, 0x0B
        }; // local.get 0, i32.eqz, if, throw 0, end
        for ([[maybe_unused]] auto const label: std::views::iota(uint32_t { 0 }, UnwindLabels))
            body.insert(body.end(), { 0x02, 0x40 });
        body.insert(body.end(),
                    { 0x20, 0x00, 0x41, 0x01, 0x6B, 0x10 }); // local.get 0, i32.const 1, i32.sub, call
        std::ranges::copy(u32(self), std::back_inserter(body));
        body.insert(body.end(), UnwindLabels, 0x0B);
        return { .locals = {}, .body = std::move(body) };
    }

    /// The churn: a loop of ChurnThrows iterations, each a throw of tag 0 caught by a catch_all, which keeps
    /// no reference, so that each exception is garbage once caught.
    [[nodiscard]] WrittenFunction exceptionChurn()
    {
        auto body = Bytes { 0x41 };
        std::ranges::copy(binary::testing::encodeS64(ChurnThrows), std::back_inserter(body));
        body.insert(body.end(),
                    {
                        0x21, 0x00,                   // local.set 0
                        0x03, 0x40,                   // loop
                        0x02, 0x40,                   // block
                        0x1F, 0x40, 0x01, 0x02, 0x00, // try_table (catch_all 0)
                        0x08, 0x00,                   // throw 0
                        0x0B, 0x0B,                   // end, end
                        0x20, 0x00, 0x41, 0x01, 0x6B, // local.get 0, i32.const 1, i32.sub
                        0x22, 0x00, 0x0D, 0x00,       // local.tee 0, br_if 0
                        0x0B,                         // end
                    });
        return { .locals = { binary::I32 }, .body = std::move(body) };
    }

    // -----------------------------------------------------------------------------------------------------------
    // The module

    /// A global's zero, as its initializer.
    [[nodiscard]] Bytes zeroOf(ValueType type)
    {
        switch (type.kind)
        {
            case binary::ValueKind::I32: return { 0x41, 0x00 };
            case binary::ValueKind::I64: return { 0x42, 0x00 };
            case binary::ValueKind::F32: return { 0x43, 0x00, 0x00, 0x00, 0x00 };
            case binary::ValueKind::F64: return { 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
            case binary::ValueKind::V128: {
                auto bytes = opcodeBytes(binary::Opcode::V128Const);
                bytes.insert(bytes.end(), 16, 0x00);
                return bytes;
            }
            case binary::ValueKind::Ref: break;
        }
        auto bytes = Bytes { 0xD0 };
        std::ranges::copy(binary::testing::encodeHeapType(type.heap), std::back_inserter(bytes));
        return bytes;
    }

    /// Up to MaxDataBytes bytes of the entropy.
    [[nodiscard]] Bytes dataBytes(Entropy& entropy)
    {
        auto bytes = Bytes {};
        for ([[maybe_unused]] auto const index:
             std::views::iota(uint32_t { 0 }, entropy.below(MaxDataBytes + 1)))
            bytes.push_back(entropy.byte());
        return bytes;
    }

    /// The vector of the function indices @p functions, as an element segment holds it.
    [[nodiscard]] Bytes functionVector(std::ranges::sized_range auto const& functions)
    {
        auto bytes = u32(static_cast<uint32_t>(std::ranges::size(functions)));
        for (auto const function: functions)
            std::ranges::copy(u32(function), std::back_inserter(bytes));
        return bytes;
    }

    /// An element segment's function indices: @p count functions from @p first on.
    [[nodiscard]] Bytes functionsFrom(uint32_t first, uint32_t count)
    {
        return functionVector(std::views::iota(first, first + count));
    }

    /// An active element segment: the function indices @p functions, into @p table from @p offset on.
    [[nodiscard]] Bytes activeElements(uint32_t table,
                                       uint32_t offset,
                                       std::ranges::sized_range auto const& functions)
    {
        // Table 0 in the short form, which states neither the table nor the element kind.
        auto bytes = table == 0 ? Bytes { 0x00 } : Bytes { 0x02 };
        if (table != 0)
            std::ranges::copy(u32(table), std::back_inserter(bytes));
        bytes.push_back(0x41);
        std::ranges::copy(binary::testing::encodeS64(offset), std::back_inserter(bytes));
        bytes.push_back(0x0B);
        if (table != 0)
            bytes.push_back(0x00);
        std::ranges::copy(functionVector(functions), std::back_inserter(bytes));
        return bytes;
    }

    /// The product of @p left and @p right, or the largest uint64_t when it does not fit.
    [[nodiscard]] constexpr uint64_t saturatingProduct(uint64_t left, uint64_t right) noexcept
    {
        if (left != 0 && right > std::numeric_limits<uint64_t>::max() / left)
            return std::numeric_limits<uint64_t>::max();
        return left * right;
    }

    /// The sum of @p left and @p right, or the largest uint64_t when it does not fit.
    [[nodiscard]] constexpr uint64_t saturatingSum(uint64_t left, uint64_t right) noexcept
    {
        return left > std::numeric_limits<uint64_t>::max() - right ? std::numeric_limits<uint64_t>::max()
                                                                   : left + right;
    }

    /// What maxModuleBytes() allows for everything but the functions: the header, every section's id and
    /// size, the fixed and random types, the imports, tables, memories, globals, tags, both data segments,
    /// and the imports' entries in both element segments. Each is far below its share.
    constexpr auto FixedModuleBytes = uint64_t { 2'048 };

    /// What maxModuleBytes() allows per function besides its body's instructions: its type index, its export,
    /// its entries in both element segments, its body's size and its locals' runs.
    constexpr auto PerFunctionBytes = uint64_t { 160 };

    /// What maxModuleBytes() allows for the fused-run tail (appendFusedRun()): its three types, its two
    /// functions of at most three constants and a block each, and its export.
    constexpr auto FusedRunBytes = uint64_t { 256 };
    /// The most instructions a fused-run function's body holds, its end counted: a constant below the run,
    /// the block, its values and its end (or the call), the pair, the end.
    constexpr auto FusedRunInstructions = uint64_t { 8 };
    /// What it allows per extra global: its type, mutability and i32.const 0, end.
    constexpr auto PerExtraGlobalBytes = uint64_t { 8 };
    /// What it allows per extra function: its type index and an empty body of its size, no locals and end.
    constexpr auto PerExtraFunctionBytes = uint64_t { 8 };

    /// The functions appendFusedRun() adds: the helper and the fused function.
    constexpr auto FusedRunFunctions = uint32_t { 2 };

    /// A fused pair of FusedRunRows over the values of one call or block: lowering decides a fusion on the
    /// stack's values, of which one entry may hold several.
    struct FusedRunRow
    {
        binary::ValueType type; ///< The operands' type.
        Bytes pair;             ///< The fused instructions: the mul and the add, or the add and a load.
    };

    /// The fused pairs a run of values feeds: i32 and i64 mul and add, and i32.add before an i32.load of
    /// memory 0 (alignment 2, offset 0).
    [[nodiscard]] std::span<FusedRunRow const> fusedRunRows()
    {
        static auto const rows = std::to_array<FusedRunRow>({
            { .type = binary::I32, .pair = { 0x6C, 0x6A } },
            { .type = binary::I64, .pair = { 0x7E, 0x7C } },
            { .type = binary::I32, .pair = { 0x6A, 0x28, 0x02, 0x00 } },
        });
        return rows;
    }

    /// Appends a function of no params and one result whose fused pair takes the values of one call of a
    /// helper, or of one block, as one stack entry: all three operands, or the two last beside a constant
    /// below them. The helper and the types come after every other function and type, so that nothing before
    /// them moves.
    /// @param types The module's types so far; the new ones follow them.
    /// @param functions The module's functions so far, its imports counted; the helper is function @p
    /// functions, the fused function, exported, the one after it.
    void appendFusedRun(binary::testing::ModuleBuilder& builder,
                        Entropy& entropy,
                        uint32_t types,
                        uint32_t functions)
    {
        auto const& row = entropy.pick(fusedRunRows());
        // A load's pair takes two operands, an add's address and its offset; a mul and add three.
        auto const operands = row.pair.size() == 2 ? uint32_t { 3 } : uint32_t { 2 };
        auto const inRun = operands - entropy.below(2); // all of them, or all but the lowest
        auto const constant = [&] {
            auto bytes =
                Bytes { row.type.kind == binary::ValueKind::I32 ? uint8_t { 0x41 } : uint8_t { 0x42 } };
            // Small values, so that a load's address stays within memory 0 now and then.
            std::ranges::copy(binary::testing::encodeS64(static_cast<int64_t>(entropy.below(256))),
                              std::back_inserter(bytes));
            return bytes;
        };
        auto values = Bytes {};
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, inRun))
            std::ranges::copy(constant(), std::back_inserter(values));
        auto const result = row.pair.size() == 2 ? row.type : binary::I32;
        builder.type(binary::FuncType { .params = {}, .results = std::vector(inRun, row.type) });
        builder.type(binary::FuncType { .params = {}, .results = { result } });
        auto body = Bytes {};
        if (inRun < operands)
            body = constant();
        // The helper returns the run's values; the fused function calls it, or pushes them from a block.
        builder.function(types, {}, values);
        if (entropy.isOneIn(2))
        {
            body.push_back(0x10); // call the helper
            std::ranges::copy(binary::testing::encodeU32(functions), std::back_inserter(body));
        }
        else
        {
            body.push_back(0x02); // block of the run's type
            std::ranges::copy(binary::testing::encodeS64(types), std::back_inserter(body));
            std::ranges::copy(values, std::back_inserter(body));
            body.push_back(0x0B);
        }
        std::ranges::copy(row.pair, std::back_inserter(body));
        builder.function(types + 1, {}, std::move(body));
        builder.exportFunction("f" + std::to_string(functions + 1), functions + 1);
    }

    // -----------------------------------------------------------------------------------------------------------
    // Linked pairs

    /// What maxLinkedModuleBytes() allows per function the consumer imports: its import, its type, its
    /// entries in both element segments, and an entry in the segment that writes to the provider's table.
    constexpr auto PerImportedFunctionBytes = uint64_t { 64 };
    /// What it allows for the table's import or export, and that segment's header.
    constexpr auto LinkBytes = uint64_t { 64 };

    /// A function a provider exports.
    struct ExportedFunction
    {
        std::string name;
        binary::FuncType type;
        uint32_t slot = 0; ///< The slot of the function table that holds it: its function index.
    };

    /// What a module exports to a consumer: the functions its layout names, and its function table.
    struct ModuleExports
    {
        std::vector<ExportedFunction> functions;
        binary::TableType table {};
        std::vector<binary::FuncType> slotTypes; ///< The type of the function in each slot of the table.
    };

    /// Whether a module exports its function table: a provider alone does.
    enum class TableExport : uint8_t
    {
        Unexported,
        Exported,
    };

    /// A module's part in a linked pair; none by default.
    struct Linkage
    {
        TableExport table = TableExport::Unexported;
        ModuleExports const* provider = nullptr; ///< What it may import; none unless it is a consumer.
    };

    /// A module, and what it exports to a consumer.
    struct BuiltModule
    {
        std::vector<std::byte> bytes;
        ModuleExports exports;
    };

    /// The functions a consumer imports: about three in four of @p exports, and every one once the entropy
    /// ran out.
    [[nodiscard]] std::vector<ExportedFunction> pickImports(Entropy& entropy, ModuleExports const& exports)
    {
        auto picked = std::vector<ExportedFunction> {};
        for (auto const& function: exports.functions)
            if (entropy.below(4) != 3)
                picked.push_back(function);
        return picked;
    }

    /// The functions a consumer writes over the provider's table from slot @p offset on: one of its own per
    /// slot, the functions @p defined, up to the table's end; of the type of the function it replaces where
    /// it has one, so that the provider's call through the slot crosses rather than traps.
    [[nodiscard]] std::vector<uint32_t> writtenBack(Entropy& entropy,
                                                    Layout const& layout,
                                                    std::span<binary::FuncType const> slotTypes,
                                                    std::ranges::iota_view<uint32_t, uint32_t> defined)
    {
        auto written = std::vector<uint32_t> {};
        for (auto const& [own, replaced]: std::views::zip(defined, slotTypes))
        {
            auto matching = std::vector<uint32_t> {};
            std::ranges::copy_if(defined, std::back_inserter(matching), [&](uint32_t function) {
                return layout.typeOf(function) == replaced;
            });
            written.push_back(matching.empty() ? own : entropy.pick(std::span<uint32_t const> { matching }));
        }
        return written;
    }

    /// The index of @p type in @p types, which gets it at its end unless it has it.
    [[nodiscard]] uint32_t typeIndexIn(std::vector<binary::FuncType>& types, binary::FuncType const& type)
    {
        auto const found = std::ranges::find(types, type);
        auto const index = static_cast<uint32_t>(std::ranges::distance(types.begin(), found));
        if (found == types.end())
            types.push_back(type);
        return index;
    }

    /// The slots of the provider's table a consumer writes its own functions over at its instantiation.
    struct ReplacedSlots
    {
        std::optional<uint32_t> offset; ///< The first; none when it writes over none.
        uint32_t count = 0;             ///< How many functions it has to write.

        [[nodiscard]] bool covers(uint32_t slot) const
        {
            return offset && slot >= *offset && slot - *offset < count;
        }
    };

    /// Adds to @p layout what a linked module's indirect calls aim at: a provider's own functions, over which
    /// the consumer may write its own; and a consumer's imports, in the provider's table but for the slots it
    /// writes over, and in its own table.
    /// @param layout The module's, its functions' types drawn; one of no pair stays as it is.
    /// @param table Whether the module exports its function table: whether it is a provider.
    /// @param imported What it imports of the provider; its functions after the host's.
    /// @param hostImports How many functions it imports of the host.
    /// @param replaced The provider's slots it writes over.
    void aimAtLinkedSlots(Layout& layout,
                          TableExport table,
                          std::span<ExportedFunction const> imported,
                          std::size_t hostImports,
                          ReplacedSlots const& replaced)
    {
        auto const ownTable = layout.functionTables.back();
        if (table == TableExport::Exported)
            for (auto const function: std::views::iota(uint32_t { 0 }, layout.functionCount()))
                layout.aimedSlots.push_back(
                    { .table = ownTable, .slot = function, .typeIndex = layout.functionTypes[function] });
        for (auto const index: std::views::iota(std::size_t { 0 }, imported.size()))
        {
            auto const function = static_cast<uint32_t>(hostImports + index);
            auto const typeIndex = layout.functionTypes[function];
            if (!replaced.covers(imported[index].slot))
                layout.aimedSlots.push_back(
                    { .table = 0, .slot = imported[index].slot, .typeIndex = typeIndex });
            layout.aimedSlots.push_back({ .table = ownTable, .slot = function, .typeIndex = typeIndex });
        }
    }

    /// Writes a consumer's imports of @p provider into @p builder: @p imported, whose types are @p types of
    /// the consumer's, and its function table.
    void importFromProvider(binary::testing::ModuleBuilder& builder,
                            ModuleExports const& provider,
                            std::span<ExportedFunction const> imported,
                            std::span<uint32_t const> types)
    {
        for (auto const& [function, type]: std::views::zip(imported, types))
            builder.importFunction(ProviderModuleName, function.name, type);
        builder.importTable(ProviderModuleName, ProviderTableName, provider.table);
    }

    /// generateModule(), as @p linkage's part of a linked pair. A module of none reads the entropy and has
    /// the bytes it did before there were pairs.
    [[nodiscard]] BuiltModule buildModule(std::span<std::byte const> entropyBytes,
                                          GeneratorLimits const& limits,
                                          GeneratorMode modeName,
                                          Linkage const& linkage)
    {
        auto const& profile = profileOf(modeName, limits);
        auto const& mode = *profile.mode;
        auto entropy = Entropy { entropyBytes };
        auto layout = Layout { .types = profile.fixedTypes, .functionTypes = {} };
        for ([[maybe_unused]] auto const index:
             std::views::iota(uint32_t { 0 }, 1 + entropy.below(MaxRandomTypes)))
            layout.types.push_back(randomType(entropy, profile.params, profile.results));
        // What a consumer imports of the provider: functions after the host's, of types its own functions may
        // have too, and the provider's function table before its own.
        auto imported = std::vector<ExportedFunction> {};
        auto importedTypes = std::vector<uint32_t> {};
        if (linkage.provider != nullptr)
        {
            imported = pickImports(entropy, *linkage.provider);
            for (auto const& function: imported)
                importedTypes.push_back(typeIndexIn(layout.types, function.type));
            layout.tables.insert(layout.tables.begin(), linkage.provider->table.element);
            layout.functionTables = { 0, 1 + FunctionTable };
        }
        // Whether it writes its own functions over the provider's table, and from where on.
        auto const writeBackOffset = linkage.provider != nullptr && entropy.isOneIn(2)
                                         ? std::optional { entropy.below(linkage.provider->table.limits.min) }
                                         : std::nullopt;
        // A GC module's GC part, drawn before the random functions so that it never starves; its types follow
        // the random ones, its functions every other function.
        auto garbageCollection = std::optional<GarbageCollectionProgram> {};
        if (profile.features.has(Feature::GarbageCollection))
            garbageCollection = drawGarbageCollectionProgram(
                entropy, limits, static_cast<uint32_t>(layout.types.size()), ReenterType, MaxDataBytes);
        auto shapes = std::vector<ProgramShape const*> {};
        for (auto const& shape: programShapes())
            if (profile.features.has(shape.feature))
                shapes.push_back(&shape);
        for (auto const index: std::views::iota(std::size_t { 0 }, mode.imports.size()))
            layout.functionTypes.push_back(HostImportTypes[index]);
        layout.functionTypes.insert(layout.functionTypes.end(), importedTypes.begin(), importedTypes.end());
        auto const firstDefined = layout.functionCount();

        // The defined functions: random ones, and now and then a program shape's.
        auto const defined =
            limits.maxFunctions == 0 ? uint32_t { 0 } : 1 + entropy.below(limits.maxFunctions);
        auto bodies = std::vector<FunctionBody> {};
        while (bodies.size() < defined)
        {
            if (entropy.isOneIn(6) && !shapes.empty())
            {
                auto const& shape = *entropy.pick(std::span<ProgramShape const* const> { shapes });
                if (bodies.size() + shape.bodies.size() <= defined
                    && shape.instructions <= limits.maxBodyInstructions && shape.nesting <= limits.maxNesting)
                {
                    for (auto const body: shape.bodies)
                    {
                        bodies.push_back(body);
                        layout.functionTypes.push_back(shapeTypeOf(body));
                    }
                    continue;
                }
            }
            bodies.push_back(FunctionBody::Random);
            layout.functionTypes.push_back(static_cast<uint32_t>(
                FirstRandomType + entropy.below(layout.types.size() - FirstRandomType)));
        }
        aimAtLinkedSlots(layout,
                         linkage.table,
                         imported,
                         mode.imports.size(),
                         ReplacedSlots { .offset = writeBackOffset, .count = defined });
        auto const activeData = dataBytes(entropy);
        auto const passiveData = dataBytes(entropy);

        auto builder = binary::testing::ModuleBuilder {};
        for (auto const& type: layout.types)
            builder.type(type);
        auto types = static_cast<uint32_t>(layout.types.size());
        if (garbageCollection)
        {
            appendGarbageCollectionTypes(builder, *garbageCollection);
            types += garbageCollection->groupTypes + GarbageCollectionFunctionTypes;
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, mode.imports.size()))
            builder.importFunction(
                mode.imports[index].module, mode.imports[index].name, HostImportTypes[index]);
        if (linkage.provider != nullptr)
            importFromProvider(builder, *linkage.provider, imported, importedTypes);
        auto exports = ModuleExports {};
        for (auto const index: std::views::iota(std::size_t { 0 }, bodies.size()))
        {
            auto const function = static_cast<uint32_t>(firstDefined + index);
            auto const typeIndex = layout.functionTypes[function];
            auto written = WrittenFunction {};
            switch (bodies[index])
            {
                case FunctionBody::Random: {
                    auto writer = FunctionWriter { entropy, layout, profile, limits, typeIndex };
                    written = WrittenFunction { .locals = writer.declaredLocals(), .body = writer.write() };
                    break;
                }
                case FunctionBody::UnwindEntry: written = unwindEntry(entropy, function + 1); break;
                case FunctionBody::UnwindWorker: written = unwindWorker(function); break;
                case FunctionBody::ExceptionChurn: written = exceptionChurn(); break;
            }
            builder.function(typeIndex, std::move(written.locals), std::move(written.body));
            auto name = "f" + std::to_string(function);
            builder.exportFunction(name, function);
            exports.functions.push_back(
                { .name = std::move(name), .type = layout.typeOf(function), .slot = function });
        }

        auto const functions = layout.functionCount();
        exports.table = binary::TableType { .element = binary::FuncRef,
                                            .limits = { .min = functions,
                                                        .max = functions + TableGrowth,
                                                        .addressType = binary::AddressType::I32 } };
        for (auto const function: std::views::iota(uint32_t { 0 }, functions))
            exports.slotTypes.push_back(layout.typeOf(function));
        auto const ownTable = layout.functionTables.back();
        builder.table(exports.table);
        if (linkage.table == TableExport::Exported)
            builder.exportEntity(std::string { ProviderTableName }, binary::ExternKind::Table, ownTable);
        builder.table(binary::TableType { .element = binary::ExternRef,
                                          .limits = { .min = ExternTableSize,
                                                      .max = ExternTableSize + TableGrowth,
                                                      .addressType = binary::AddressType::I32 } });
        for (auto const& memory: Memories)
            builder.memory(binary::MemoryType { .limits = { .min = memory.minPages,
                                                            .max = memory.maxPages,
                                                            .addressType = memory.addressType },
                                                .pageSizeLog2 = memory.pageSizeLog2 });
        for (auto const& type: profile.valueTypes)
            builder.global(binary::GlobalType { .type = type, .mutability = binary::Mutability::Var },
                           zeroOf(type));
        for (auto const tag: profile.tags)
            builder.tag(tag);

        // Element segment 0: active, every function into its own table from 0; 1: passive, the same
        // functions; and a consumer's 2: active, as many of the functions it defines as fit into the
        // provider's table.
        builder.element(activeElements(ownTable, 0, std::views::iota(uint32_t { 0 }, functions)));
        auto passive = Bytes { 0x01, 0x00 };
        std::ranges::copy(functionsFrom(0, functions), std::back_inserter(passive));
        builder.element(std::move(passive));
        if (writeBackOffset)
            builder.element(activeElements(
                0,
                *writeBackOffset,
                writtenBack(entropy,
                            layout,
                            std::span { linkage.provider->slotTypes }.subspan(*writeBackOffset),
                            std::views::iota(firstDefined, firstDefined + defined))));

        // Data segment 0: active in memory 0 at a small offset; 1: passive.
        builder.dataCount(DataSegments);
        auto activeSegment = Bytes { 0x00, 0x41, static_cast<uint8_t>(entropy.below(64)), 0x0B };
        std::ranges::copy(u32(static_cast<uint32_t>(activeData.size())), std::back_inserter(activeSegment));
        activeSegment.insert(activeSegment.end(), activeData.begin(), activeData.end());
        builder.data(std::move(activeSegment));
        auto passiveSegment = Bytes { 0x01 };
        std::ranges::copy(u32(static_cast<uint32_t>(passiveData.size())), std::back_inserter(passiveSegment));
        passiveSegment.insert(passiveSegment.end(), passiveData.begin(), passiveData.end());
        builder.data(std::move(passiveSegment));

        // The tails, from the entropy left: none once it ran out, so that an input written before them builds
        // the module it did.
        auto allFunctions = functions;
        if (!entropy.isExhausted() && maxFunctionInstructions(limits) >= FusedRunInstructions
            && entropy.isOneIn(2))
        {
            appendFusedRun(builder, entropy, types, functions);
            allFunctions += FusedRunFunctions;
        }
        if (!entropy.isExhausted() && entropy.isOneIn(8))
        {
            auto const maxGlobals = garbageCollection
                                        ? std::min(limits.maxExtraGlobals, limits.maxGcExtraGlobals)
                                        : limits.maxExtraGlobals;
            auto const extraGlobals = entropy.below(maxGlobals + 1);
            for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, extraGlobals))
                builder.global(
                    binary::GlobalType { .type = binary::I32, .mutability = binary::Mutability::Const },
                    { 0x41, 0x00 });
        }
        if (!entropy.isExhausted() && entropy.isOneIn(8))
        {
            auto const extra = entropy.below(limits.maxExtraFunctions + 1);
            for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, extra))
                builder.function(EmptyType, {}, {});
            allFunctions += extra;
        }
        if (garbageCollection)
            appendGarbageCollectionFunctions(builder, *garbageCollection, allFunctions);
        return { .bytes = builder.build(), .exports = std::move(exports) };
    }

} // namespace

uint64_t maxFunctionInstructions(GeneratorLimits const& limits) noexcept
{
    // Closing the body may write functionCloseInstructions() past an empty budget; the + 1 is the final end.
    return std::max(uint64_t { limits.maxBodyInstructions }, functionCloseInstructions(limits.nans)) + 1;
}

uint64_t maxModuleBytes(GeneratorLimits const& limits) noexcept
{
    auto const perFunction = saturatingSum(
        PerFunctionBytes, saturatingProduct(maxFunctionInstructions(limits), MaxInstructionBytes));
    auto const tails =
        saturatingSum(FusedRunBytes,
                      saturatingSum(saturatingProduct(limits.maxExtraGlobals, PerExtraGlobalBytes),
                                    saturatingProduct(limits.maxExtraFunctions, PerExtraFunctionBytes)));
    return saturatingSum(saturatingSum(FixedModuleBytes, saturatingProduct(limits.maxFunctions, perFunction)),
                         saturatingSum(tails, maxGarbageCollectionBytes(limits)));
}

std::vector<std::byte> generateModule(std::span<std::byte const> entropyBytes, GeneratorLimits const& limits)
{
    return generateModule(entropyBytes, limits, GeneratorMode::Harness);
}

std::vector<std::byte> generateModule(std::span<std::byte const> entropy,
                                      GeneratorLimits const& limits,
                                      GeneratorMode mode)
{
    return buildModule(entropy, limits, mode, Linkage {}).bytes;
}

uint64_t maxLinkedModuleBytes(GeneratorLimits const& limits) noexcept
{
    return saturatingSum(saturatingSum(maxModuleBytes(limits), LinkBytes),
                         saturatingProduct(limits.maxFunctions, PerImportedFunctionBytes));
}

LinkedPair generateLinkedPair(std::span<std::byte const> entropy,
                              GeneratorLimits const& limits,
                              GeneratorMode mode)
{
    // A pair without the host's functions would need a provider with an empty table.
    Require(!ModeRows[std::to_underlying(mode)].imports.empty());
    auto split = Entropy { entropy.first(std::min(entropy.size(), LinkedPairSplitBytes)) };
    auto const low = uint32_t { split.byte() };
    auto const share = low | (uint32_t { split.byte() } << 8U);
    auto const rest = entropy.subspan(std::min(entropy.size(), LinkedPairSplitBytes));
    auto const providers = share % (rest.size() + 1);
    auto provider =
        buildModule(rest.first(providers), limits, mode, Linkage { .table = TableExport::Exported });
    auto consumer =
        buildModule(rest.subspan(providers), limits, mode, Linkage { .provider = &provider.exports });
    return { .provider = std::move(provider.bytes), .consumer = std::move(consumer.bytes) };
}

} // namespace isoline::fuzz
