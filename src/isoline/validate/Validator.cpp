// SPDX-License-Identifier: Apache-2.0
#include <isoline/validate/Validator.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/Inline.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/validate/Subtyping.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::validate
{

namespace
{
    using binary::AbstractHeapType;
    using binary::AddressType;
    using binary::ArrayType;
    using binary::ConstExpr;
    using binary::ExternKind;
    using binary::FieldType;
    using binary::Function;
    using binary::FuncType;
    using binary::GlobalType;
    using binary::ImmediateKind;
    using binary::Instruction;
    using binary::LocalRun;
    using binary::MemoryAccess;
    using binary::MemoryAccessKind;
    using binary::MemoryType;
    using binary::Module;
    using binary::Mutability;
    using binary::Opcode;
    using binary::OpcodeSignature;
    using binary::SegmentMode;
    using binary::StructType;
    using binary::TableType;
    using binary::ValueKind;
    using binary::ValueType;
    using binary::VectorShape;

    /// What a check found wrong, before its caller adds where: the error, and the index it names.
    struct Fault
    {
        ValidationErrorCode code;                ///< What went wrong.
        std::optional<uint32_t> subject;         ///< The unknown or undeclared index, if it names one.
        std::optional<OperandMismatch> mismatch; ///< The operands that did not match, if recorded.
        std::optional<Feature> disabled;         ///< The disabled proposal that would admit it, if any.
    };

    /// The outcome of a check whose position its caller knows.
    using Check = std::expected<void, Fault>;

    /// @return The failure of a check with @p code, naming no index.
    [[nodiscard]] std::unexpected<Fault> fail(ValidationErrorCode code) noexcept
    {
        return std::unexpected { Fault {
            .code = code, .subject = std::nullopt, .mismatch = std::nullopt, .disabled = std::nullopt } };
    }

    /// @return The failure @p fault, passed on.
    [[nodiscard]] std::unexpected<Fault> fail(Fault fault) noexcept
    {
        return std::unexpected { std::move(fault) };
    }

    /// @return The failure of a check with @p code about the index @p subject.
    [[nodiscard]] std::unexpected<Fault> failNaming(ValidationErrorCode code, uint32_t subject) noexcept
    {
        return std::unexpected { Fault {
            .code = code, .subject = subject, .mismatch = std::nullopt, .disabled = std::nullopt } };
    }

    /// @return Success when @p holds, else the failure @p code.
    [[nodiscard]] Check check(bool holds, ValidationErrorCode code) noexcept
    {
        if (!holds)
            return fail(code);
        return {};
    }

    /// @return The failure of a check with @p code, naming @p feature as the disabled proposal that
    ///         would admit what failed.
    [[nodiscard]] std::unexpected<Fault> failDisabled(ValidationErrorCode code, Feature feature) noexcept
    {
        return std::unexpected { Fault {
            .code = code, .subject = std::nullopt, .mismatch = std::nullopt, .disabled = feature } };
    }

    /// @return Success when @p holds or @p features enables @p feature, else failDisabled().
    [[nodiscard]] Check checkUnlessEnabled(bool holds,
                                           FeatureSet features,
                                           Feature feature,
                                           ValidationErrorCode code) noexcept
    {
        if (holds || features.has(feature))
            return {};
        return failDisabled(code, feature);
    }

    /// @return Success when @p index is below @p count, else the failure @p code naming it.
    [[nodiscard]] Check checkIndex(uint64_t index, std::size_t count, ValidationErrorCode code) noexcept
    {
        if (index >= count)
            return failNaming(code, static_cast<uint32_t>(index));
        return {};
    }

    /// The error @p fault is at @p instruction of function @p function.
    [[nodiscard]] ValidationError errorAt(Fault fault, uint32_t function, uint32_t instruction) noexcept
    {
        return ValidationError {
            fault.code, function, instruction, fault.subject, std::move(fault.mismatch), fault.disabled
        };
    }

    /// An error outside every function body.
    [[nodiscard]] std::unexpected<ValidationError> moduleError(Fault fault) noexcept
    {
        return std::unexpected { errorAt(std::move(fault), NoFunction, NoInstruction) };
    }

    /// Lifts a module-level check to a module-level error.
    [[nodiscard]] std::expected<void, ValidationError> atModule(Check const& result)
    {
        if (!result)
            return moduleError(result.error());
        return {};
    }

    // --- Constant expressions -----------------------------------------------------------------

    /// An instruction a constant expression may hold, and the proposal that allows it there.
    struct ConstantRow
    {
        Opcode opcode;                   ///< The instruction.
        std::optional<Feature> required; ///< The proposal that makes it constant; nullopt: always.
    };

    /// Every instruction a constant expression may hold (WebAssembly 2.0, plus extended-const and GC).
    /// global.get is further restricted to immutable globals it can see (ModuleValidator::checkConstant()).
    constexpr auto ConstantTable = std::to_array<ConstantRow>({
        { .opcode = Opcode::I32Const, .required = std::nullopt },
        { .opcode = Opcode::I64Const, .required = std::nullopt },
        { .opcode = Opcode::F32Const, .required = std::nullopt },
        { .opcode = Opcode::F64Const, .required = std::nullopt },
        { .opcode = Opcode::V128Const, .required = Feature::Simd },
        { .opcode = Opcode::RefNull, .required = std::nullopt },
        { .opcode = Opcode::RefFunc, .required = std::nullopt },
        { .opcode = Opcode::GlobalGet, .required = std::nullopt },
        { .opcode = Opcode::End, .required = std::nullopt },
        { .opcode = Opcode::I32Add, .required = Feature::ExtendedConst },
        { .opcode = Opcode::I32Sub, .required = Feature::ExtendedConst },
        { .opcode = Opcode::I32Mul, .required = Feature::ExtendedConst },
        { .opcode = Opcode::I64Add, .required = Feature::ExtendedConst },
        { .opcode = Opcode::I64Sub, .required = Feature::ExtendedConst },
        { .opcode = Opcode::I64Mul, .required = Feature::ExtendedConst },
        { .opcode = Opcode::StructNew, .required = Feature::GarbageCollection },
        { .opcode = Opcode::StructNewDefault, .required = Feature::GarbageCollection },
        { .opcode = Opcode::ArrayNew, .required = Feature::GarbageCollection },
        { .opcode = Opcode::ArrayNewDefault, .required = Feature::GarbageCollection },
        { .opcode = Opcode::ArrayNewFixed, .required = Feature::GarbageCollection },
        { .opcode = Opcode::RefI31, .required = Feature::GarbageCollection },
        { .opcode = Opcode::AnyConvertExtern, .required = Feature::GarbageCollection },
        { .opcode = Opcode::ExternConvertAny, .required = Feature::GarbageCollection },
    });

    // --- GC instructions ----------------------------------------------------------------------

    /// A reference type to heap @p kind.
    [[nodiscard]] constexpr ValueType referenceTo(AbstractHeapType kind, binary::Nullable nullable) noexcept
    {
        return ValueType { .kind = ValueKind::Ref, .nullable = nullable, .heap = { .kind = kind } };
    }

    /// A GC instruction whose operand and result types are fixed, though no SignatureRow can spell them,
    /// as they name heaps: what it pops, bottom of the stack first, and what it pushes.
    struct FixedReferenceRow
    {
        Opcode opcode;                   ///< The instruction.
        std::array<ValueType, 2> params; ///< Its operand types; the first paramCount are used.
        uint8_t paramCount;              ///< How many operands it pops.
        ValueType result;                ///< The type it pushes.

        /// Its operand types, bottom of the stack first.
        [[nodiscard]] constexpr std::span<ValueType const> operands() const noexcept
        {
            return std::span { params }.first(paramCount);
        }
    };

    /// Every GC instruction of a fixed type (valid.ml): ref.eq compares two eqrefs; ref.i31 boxes an i32,
    /// i31.get_s and i31.get_u unbox it; array.len reads any array's length.
    constexpr auto FixedReferenceTable = std::to_array<FixedReferenceRow>({
        { .opcode = Opcode::RefEq,
          .params = { referenceTo(AbstractHeapType::Eq, binary::Nullable::Yes),
                      referenceTo(AbstractHeapType::Eq, binary::Nullable::Yes) },
          .paramCount = 2,
          .result = binary::I32 },
        { .opcode = Opcode::RefI31,
          .params = { binary::I32, {} },
          .paramCount = 1,
          .result = referenceTo(AbstractHeapType::I31, binary::Nullable::No) },
        { .opcode = Opcode::I31GetS,
          .params = { referenceTo(AbstractHeapType::I31, binary::Nullable::Yes), {} },
          .paramCount = 1,
          .result = binary::I32 },
        { .opcode = Opcode::I31GetU,
          .params = { referenceTo(AbstractHeapType::I31, binary::Nullable::Yes), {} },
          .paramCount = 1,
          .result = binary::I32 },
        { .opcode = Opcode::ArrayLen,
          .params = { referenceTo(AbstractHeapType::Array, binary::Nullable::Yes), {} },
          .paramCount = 1,
          .result = binary::I32 },
    });

    /// A conversion between the any and extern hierarchies, which keeps its operand's nullability.
    struct ConversionRow
    {
        Opcode opcode;         ///< The instruction.
        AbstractHeapType from; ///< The heap of the reference it takes.
        AbstractHeapType to;   ///< The heap of the reference it gives.
    };

    /// Every conversion (valid.ml's type_externop): any.convert_extern internalizes, extern.convert_any
    /// externalizes.
    constexpr auto ConversionTable = std::to_array<ConversionRow>({
        { .opcode = Opcode::AnyConvertExtern, .from = AbstractHeapType::Extern, .to = AbstractHeapType::Any },
        { .opcode = Opcode::ExternConvertAny, .from = AbstractHeapType::Any, .to = AbstractHeapType::Extern },
    });

    /// How a field or element read extends what it reads.
    enum class Extension : uint8_t
    {
        None,     ///< Not at all: struct.get and array.get, of a value type only.
        Signed,   ///< Sign-extends a packed value to an i32.
        Unsigned, ///< Zero-extends a packed value to an i32.
    };

    /// A struct or array read, and what it requires of the packing of what it reads.
    struct ReadRow
    {
        Opcode opcode;              ///< The instruction.
        Extension extension;        ///< How it extends; None reads a value type, the others a packed one.
        ValidationErrorCode misfit; ///< What reading the other kind of storage is.
    };

    /// Every struct and array read (valid.ml's StructGet and ArrayGet): one without an extension of
    /// packed storage, or one with an extension of unpacked storage, is invalid.
    constexpr auto ReadTable = std::to_array<ReadRow>({
        { .opcode = Opcode::StructGet,
          .extension = Extension::None,
          .misfit = ValidationErrorCode::PackedField },
        { .opcode = Opcode::StructGetS,
          .extension = Extension::Signed,
          .misfit = ValidationErrorCode::UnpackedField },
        { .opcode = Opcode::StructGetU,
          .extension = Extension::Unsigned,
          .misfit = ValidationErrorCode::UnpackedField },
        { .opcode = Opcode::ArrayGet,
          .extension = Extension::None,
          .misfit = ValidationErrorCode::PackedArray },
        { .opcode = Opcode::ArrayGetS,
          .extension = Extension::Signed,
          .misfit = ValidationErrorCode::UnpackedArray },
        { .opcode = Opcode::ArrayGetU,
          .extension = Extension::Unsigned,
          .misfit = ValidationErrorCode::UnpackedArray },
    });

    /// Whether every row of @p table names a GC instruction typed by code, once.
    template <typename Row, std::size_t Count>
    [[nodiscard]] consteval bool namesGarbageCollectionOpcodes(std::array<Row, Count> const& table) noexcept
    {
        for (auto const& row: table)
        {
            auto const info = std::ranges::find(binary::OpcodeTable, row.opcode, &binary::OpcodeInfo::opcode);
            if (info == binary::OpcodeTable.end() || info->proposal != Feature::GarbageCollection
                || info->signature != OpcodeSignature::Special
                || std::ranges::count(table, row.opcode, &Row::opcode) != 1)
                return false;
        }
        return true;
    }

    static_assert(namesGarbageCollectionOpcodes(FixedReferenceTable)
                      && namesGarbageCollectionOpcodes(ConversionTable)
                      && namesGarbageCollectionOpcodes(ReadTable),
                  "FixedReferenceTable, ConversionTable and ReadTable each name GC instructions once");

    /// Which outcome of a cast a br_on_cast or br_on_cast_fail branches on.
    enum class CastBranchTaken : uint8_t
    {
        OnSuccess, ///< br_on_cast: the label gets the target type, the fallthrough the difference.
        OnFailure, ///< br_on_cast_fail: the label gets the difference, the fallthrough the target type.
    };

    /// What a struct.new or an array.new takes its fields' or elements' values from.
    enum class InitialValues : uint8_t
    {
        Operands, ///< The operand stack: struct.new, array.new.
        Defaults, ///< Each type's default: struct.new_default, array.new_default.
    };

    /// @p source without what a failed cast to @p target rules out (valid.ml's diff_reftype): a null
    /// passes a cast to a nullable target, so what fails it is never null; otherwise it keeps its
    /// nullability. The heap stays @p source's.
    [[nodiscard]] constexpr ValueType castDifference(ValueType source, ValueType const& target) noexcept
    {
        if (target.nullable == binary::Nullable::Yes)
            source.nullable = binary::Nullable::No;
        return source;
    }

    // --- Lanes --------------------------------------------------------------------------------

    /// An instruction with a lane index immediate, and how many lanes it may name.
    struct LaneRow
    {
        Opcode opcode;     ///< The instruction.
        uint8_t laneCount; ///< Its lane index must be below this.
    };

    /// Every instruction with a lane index immediate (LaneIndex or MemArgLane).
    constexpr auto LaneTable = std::to_array<LaneRow>({
        { .opcode = Opcode::I8x16ExtractLaneS, .laneCount = 16 },
        { .opcode = Opcode::I8x16ExtractLaneU, .laneCount = 16 },
        { .opcode = Opcode::I8x16ReplaceLane, .laneCount = 16 },
        { .opcode = Opcode::I16x8ExtractLaneS, .laneCount = 8 },
        { .opcode = Opcode::I16x8ExtractLaneU, .laneCount = 8 },
        { .opcode = Opcode::I16x8ReplaceLane, .laneCount = 8 },
        { .opcode = Opcode::I32x4ExtractLane, .laneCount = 4 },
        { .opcode = Opcode::I32x4ReplaceLane, .laneCount = 4 },
        { .opcode = Opcode::I64x2ExtractLane, .laneCount = 2 },
        { .opcode = Opcode::I64x2ReplaceLane, .laneCount = 2 },
        { .opcode = Opcode::F32x4ExtractLane, .laneCount = 4 },
        { .opcode = Opcode::F32x4ReplaceLane, .laneCount = 4 },
        { .opcode = Opcode::F64x2ExtractLane, .laneCount = 2 },
        { .opcode = Opcode::F64x2ReplaceLane, .laneCount = 2 },
        { .opcode = Opcode::V128Load8Lane, .laneCount = 16 },
        { .opcode = Opcode::V128Load16Lane, .laneCount = 8 },
        { .opcode = Opcode::V128Load32Lane, .laneCount = 4 },
        { .opcode = Opcode::V128Load64Lane, .laneCount = 2 },
        { .opcode = Opcode::V128Store8Lane, .laneCount = 16 },
        { .opcode = Opcode::V128Store16Lane, .laneCount = 8 },
        { .opcode = Opcode::V128Store32Lane, .laneCount = 4 },
        { .opcode = Opcode::V128Store64Lane, .laneCount = 2 },
    });

    static_assert(
        [] {
            auto rows = std::size_t { 0 };
            for (auto const& info: binary::OpcodeTable)
            {
                auto const isLaneImmediate =
                    info.immediate == ImmediateKind::LaneIndex || info.immediate == ImmediateKind::MemArgLane;
                auto const row = std::ranges::find(LaneTable, info.opcode, &LaneRow::opcode);
                if (isLaneImmediate != (row != LaneTable.end()))
                    return false;
                // A lane load or store moves one lane: its width times the lane count is 16 bytes.
                if (auto const* access = binary::memoryAccessOf(info.opcode); access && isLaneImmediate)
                    if (access->width * row->laneCount != 16)
                        return false;
                rows += isLaneImmediate ? 1 : 0;
            }
            return rows == LaneTable.size();
        }(),
        "LaneTable holds every lane-index instruction once, and agrees with MemoryAccessTable's widths");

    /// The number of lanes a shuffle's lane indices choose from: both operands' 16 bytes.
    constexpr auto ShuffleLaneCount = 32U;

    /// Checks that @p type, if it names a concrete type, names one below @p typeCount: of the
    /// module's types, or of those before the type it is part of.
    [[nodiscard]] Check checkTypeIndex(ValueType const& type, std::size_t typeCount) noexcept
    {
        if (!binary::isConcreteRef(type))
            return {};
        return checkIndex(type.heap.typeIndex, typeCount, ValidationErrorCode::UnknownType);
    }

    // --- Limits -------------------------------------------------------------------------------

    /// Checks @p limits against @p range, as the interpreter's check_limits does: both bounds first,
    /// then their order. A bound past @p range is @p tooLarge, naming @p boundRow, the row of the
    /// bound its message spells (AddressBoundTable for a table, MemoryBoundTable for a memory).
    [[nodiscard]] Check checkLimits(binary::Limits const& limits,
                                    uint64_t range,
                                    ValidationErrorCode tooLarge,
                                    uint32_t boundRow)
    {
        auto const fits = (limits.min <= range) && (!limits.max || *limits.max <= range);
        if (!fits)
            return failNaming(tooLarge, boundRow);
        return check(!limits.max || limits.min <= *limits.max,
                     ValidationErrorCode::SizeMinimumMustNotBeGreaterThanMaximum);
    }

    [[nodiscard]] Check checkTable(TableType const& table)
    {
        return checkLimits(table.limits,
                           binary::maxTableSize(table),
                           ValidationErrorCode::TableSizeMustBeAtMost,
                           static_cast<uint32_t>(table.limits.addressType));
    }

    [[nodiscard]] Check checkMemory(MemoryType const& memory)
    {
        if (std::ranges::find(binary::ValidPageSizesLog2, memory.pageSizeLog2)
            == binary::ValidPageSizesLog2.end())
            return fail(ValidationErrorCode::InvalidCustomPageSize);
        return checkLimits(memory.limits,
                           binary::maxPages(memory),
                           ValidationErrorCode::MemorySizeMustBeAtMost,
                           memoryBoundRow(memory.limits.addressType, memory.pageSizeLog2))
            .and_then([&] {
                // valid.ml checks the limits first, then that a shared memory declares a maximum.
                return check(memory.sharing == binary::Sharing::Unshared || memory.limits.max.has_value(),
                             ValidationErrorCode::SharedMemoryMustHaveMaximum);
            });
    }

    /// The proposal a memory of @p type belongs to, if any: threads for a shared one.
    [[nodiscard]] constexpr std::optional<Feature> proposalOf(MemoryType const& type) noexcept
    {
        if (type.sharing == binary::Sharing::Shared)
            return Feature::Threads;
        return std::nullopt;
    }

    /// Whether @p proposal is one of @p unrunnable, the proposals the engine validated for does not run yet.
    [[nodiscard]] constexpr bool isUnrunnable(std::optional<Feature> proposal, FeatureSet unrunnable) noexcept
    {
        return proposal && unrunnable.has(*proposal);
    }

    /// The largest memarg offset a memory of i32 addresses admits.
    constexpr auto MaxI32Offset = uint64_t { 0xFFFF'FFFF };

    // --- The context ----------------------------------------------------------------------------

    /// The module's index spaces, as instructions and segments refer to them.
    struct Context
    {
        Module const& module;
        FeatureSet features;
        FeatureSet unrunnable;                   ///< The proposals refused once typed (checkSupported()).
        binary::DecodeLimits limits;             ///< The limits bodies are validated under.
        std::vector<uint32_t> functionTypes;     ///< The type index of every function, imports first.
        std::vector<TableType> tables;           ///< Every table, imports first.
        std::vector<MemoryType> memories;        ///< Every memory, imports first.
        std::vector<GlobalType> globals;         ///< Every global, imports first.
        std::vector<uint32_t> tagTypes;          ///< The type index of every tag, imports first.
        std::size_t importedGlobalCount = 0;     ///< How many of globals are imported.
        std::vector<uint32_t> declaredFunctions; ///< The functions ref.func may name; sorted, unique.
        std::vector<uint32_t> canonical;         ///< The canonical id of every type (canonicalTypeIds).
        IValidationObserver* observer;           ///< Told of each type comparison, if any is watching.

        /// The module's types as subtyping reads them: by canonical id, and by declared supertype.
        [[nodiscard]] ModuleTypeContext typeContext() const noexcept
        {
            return ModuleTypeContext { module.types, canonical, limits.maxSubtypeDepth };
        }

        /// Whether @p sub matches @p super, concrete types compared by their canonical ids and declared
        /// supertypes.
        [[nodiscard]] bool matches(ValueType const& sub, ValueType const& super) const noexcept
        {
            if (observer != nullptr)
                observer->typeCompared();
            // Numbers and vectors, nearly every operand a body pops, match when their kinds are equal:
            // decided here, so that only a reference pays for the type context and subtyping's call
            // (isSubtype() decides the same way).
            if (sub.kind != binary::ValueKind::Ref || super.kind != binary::ValueKind::Ref) [[likely]]
                return sub.kind == super.kind;
            return isSubtype(sub, super, typeContext());
        }

        [[nodiscard]] FuncType const& functionType(uint32_t function) const
        {
            return module.funcType(functionTypes[function]);
        }

        [[nodiscard]] std::expected<TableType const*, Fault> table(uint32_t index) const
        {
            if (index >= tables.size())
                return failNaming(ValidationErrorCode::UnknownTable, index);
            return &tables[index];
        }

        [[nodiscard]] std::expected<MemoryType const*, Fault> memory(uint32_t index) const
        {
            if (index >= memories.size())
                return failNaming(ValidationErrorCode::UnknownMemory, index);
            return &memories[index];
        }

        [[nodiscard]] Check function(uint32_t index) const
        {
            return checkIndex(index, functionTypes.size(), ValidationErrorCode::UnknownFunction);
        }

        [[nodiscard]] Check type(uint32_t index) const
        {
            return checkIndex(index, module.types.size(), ValidationErrorCode::UnknownType);
        }

        /// Checks that @p index names a function type: a known type, and not a struct or array type,
        /// as every place that takes a type index without GC requires (valid.ml's func_type).
        [[nodiscard]] Check funcType(uint32_t index) const
        {
            return type(index).and_then([&]() -> Check {
                if (binary::asFuncType(module.types[index]) == nullptr)
                    return failNaming(ValidationErrorCode::NonFunctionType, index);
                return {};
            });
        }

        /// The function type of tag @p index: its params are the payload's types.
        [[nodiscard]] std::expected<FuncType const*, Fault> tag(uint32_t index) const
        {
            if (index >= tagTypes.size())
                return failNaming(ValidationErrorCode::UnknownTag, index);
            return &module.funcType(tagTypes[index]);
        }

        /// Checks a tag's type: a known function type without results.
        [[nodiscard]] Check tagType(uint32_t typeIndex) const
        {
            return funcType(typeIndex).and_then([&] {
                return check(module.funcType(typeIndex).results.empty(),
                             ValidationErrorCode::NonEmptyTagResultType);
            });
        }

        /// Checks that @p type names a type of the module, if it names one at all.
        [[nodiscard]] Check valueType(ValueType const& type) const
        {
            return checkTypeIndex(type, module.types.size());
        }

        /// The struct type @p index names: a known type, and a struct type (valid.ml's struct_type).
        [[nodiscard]] std::expected<StructType const*, Fault> structType(uint32_t index) const
        {
            return compositeOf<StructType>(index, ValidationErrorCode::NonStructType);
        }

        /// The type of the elements of the array type @p index names: a known type, and an array type
        /// (valid.ml's array_type).
        [[nodiscard]] std::expected<FieldType const*, Fault> arrayElement(uint32_t index) const
        {
            return compositeOf<ArrayType>(index, ValidationErrorCode::NonArrayType)
                .transform([](ArrayType const* type) { return &type->element; });
        }

        /// The composite type of kind @p Composite that @p index names, or @p mismatch naming @p index.
        template <typename Composite>
        [[nodiscard]] std::expected<Composite const*, Fault> compositeOf(uint32_t index,
                                                                         ValidationErrorCode mismatch) const
        {
            return type(index).and_then([&]() -> std::expected<Composite const*, Fault> {
                if (auto const* const composite = std::get_if<Composite>(&module.types[index].composite))
                    return composite;
                return failNaming(mismatch, index);
            });
        }

        /// The type ref.func @p function pushes: a non-null reference to its function type.
        [[nodiscard]] ValueType functionReference(uint32_t function) const
        {
            return binary::concreteRef(functionTypes[function], binary::Nullable::No);
        }
    };

    /// Every function index a constant expression names with ref.func.
    void collectReferences(ConstExpr const& expression, std::vector<uint32_t>& out)
    {
        for (auto const& instruction: expression)
            if (instruction.opcode == Opcode::RefFunc)
                out.push_back(instruction.a);
    }

    /// The functions ref.func may name in a body (C.refs): every function index the module mentions
    /// outside its function bodies and its start section, table initializers included.
    [[nodiscard]] std::vector<uint32_t> declaredFunctionsOf(Module const& module)
    {
        auto declared = std::vector<uint32_t> {};
        for (auto const& global: module.globals)
            collectReferences(global.init, declared);
        for (auto const& table: module.tables)
            collectReferences(table.init, declared);
        for (auto const& entry: module.exports)
            if (entry.kind == ExternKind::Func)
                declared.push_back(entry.index);
        for (auto const& segment: module.elements)
        {
            collectReferences(segment.offset, declared);
            if (auto const* indices = std::get_if<std::vector<uint32_t>>(&segment.items))
                declared.insert(declared.end(), indices->begin(), indices->end());
            else
                for (auto const& item: std::get<std::vector<ConstExpr>>(segment.items))
                    collectReferences(item, declared);
        }
        for (auto const& segment: module.data)
            collectReferences(segment.offset, declared);
        std::ranges::sort(declared);
        auto const duplicates = std::ranges::unique(declared);
        declared.erase(duplicates.begin(), duplicates.end());
        return declared;
    }

    // --- Bodies -------------------------------------------------------------------------------

    /// What a body is validated against: its code, its locals, its results and the globals it sees.
    struct Body
    {
        std::span<Instruction const> instructions; ///< Its instructions, ending with the final end.
        Function const& sideTables;                ///< The function holding its br_table/select runs.
        std::span<ValueType const> params;         ///< Its parameters: its first locals.
        std::span<LocalRun const> localRuns;       ///< Its declared locals.
        std::span<ValueType const> results;        ///< Its result types.
        std::span<GlobalType const> globals;       ///< The globals it may refer to.
    };

    /// Where a body failed: what went wrong, at which of its instructions.
    struct BodyError
    {
        Fault fault;
        uint32_t instruction;
    };

    /// An operand stack entry: a value type, or nullopt for the spec's Unknown, the type of an
    /// operand popped from the polymorphic stack of unreachable code.
    using Operand = std::optional<ValueType>;

    /// Whether the rest of a control frame can be reached.
    enum class Reachability : uint8_t
    {
        Reachable,
        Unreachable,
    };

    /// A control frame of the validation algorithm.
    struct Frame
    {
        Opcode opcode;                      ///< Block, Loop, If, Else, TryTable; Block for a body's own.
        std::span<ValueType const> params;  ///< The types its block starts with.
        std::span<ValueType const> results; ///< The types its block ends with.
        std::size_t height;                 ///< The operand stack height at its start.
        std::size_t setLocalsHeight;        ///< How many locals were set at its start.
        Reachability reachability;          ///< Whether its remainder is reachable.
        uint64_t brTableStamp;              ///< The br_table that last checked a branch to it.

        /// The types a branch to this frame carries: a loop's are its params, any other's its results.
        [[nodiscard]] std::span<ValueType const> labelTypes() const noexcept
        {
            return opcode == Opcode::Loop ? params : results;
        }
    };

    /// A block's parameter and result types.
    struct BlockSignature
    {
        std::span<ValueType const> params;
        std::span<ValueType const> results;
    };

    /// (ref bot): what an Unknown operand is as a reference, a subtype of every reference type.
    constexpr auto BottomReference = ValueType {
        .kind = ValueKind::Ref,
        .nullable = binary::Nullable::No,
        .heap = { .kind = binary::AbstractHeapType::Bot },
    };

    /// @p reference without null: the type ref.as_non_null and br_on_null leave it with.
    [[nodiscard]] constexpr ValueType nonNullOf(ValueType reference) noexcept
    {
        reference.nullable = binary::Nullable::No;
        return reference;
    }

    [[nodiscard]] constexpr bool isNumber(Operand const& operand) noexcept
    {
        return !operand || (operand->kind != ValueKind::V128 && operand->kind != ValueKind::Ref);
    }

    [[nodiscard]] constexpr bool isVector(Operand const& operand) noexcept
    {
        return !operand || operand->kind == ValueKind::V128;
    }

    [[nodiscard]] constexpr bool isReference(Operand const& operand) noexcept
    {
        return !operand || operand->kind == ValueKind::Ref;
    }

    /// The spec appendix's validation algorithm over one body or constant expression.
    ///
    /// Its stacks are kept between bodies so that validating a module allocates them once.
    class BodyValidator
    {
      public:
        explicit BodyValidator(Context const& context) noexcept: _context { context } {}

        /// Types @p body.
        /// @param body The body and what it is typed against.
        /// @return Its frame shape when it is valid, else the first error and the instruction it is at.
        [[nodiscard]] std::expected<FrameShape, BodyError> validate(Body const& body)
        {
            _operands.clear();
            _frames.clear();
            _equalTop = {};
            _shape = FrameShape {};
            _peakOperands = 0;
            _localRunEnds.clear();
            startLocalInitialization();
            auto end = uint64_t { 0 };
            for (auto const& run: body.localRuns)
            {
                end += run.count;
                _localRunEnds.push_back(end);
            }

            // One instruction pushes at most one function type's results or one label's arity, which
            // a block type's params make up to maxParams, so checking after each keeps the stack within
            // that of the cap, however many operands the body would pile up. The slack is the wider of
            // the two, so that a valid body of few instructions and one wide label is never refused.
            auto const& limits = _context.limits;
            auto const slack = std::max(limits.maxParams, limits.maxResults);
            auto const maxOperands = std::min<uint64_t>(
                (uint64_t { limits.maxOperandsPerInstruction } * body.instructions.size()) + slack,
                std::numeric_limits<uint32_t>::max());
            pushFrame(Opcode::Block, BlockSignature { .params = {}, .results = body.results });
            for (auto const [index, instruction]: core::views::enumerate(body.instructions))
            {
                // The decoder resolves block structure: the final end closes the body's frame.
                Require(!_frames.empty());
                auto const result = step(body, instruction).and_then([&] {
                    return check(_peakOperands <= maxOperands,
                                 ValidationErrorCode::OperandStackLimitExceeded);
                });
                if (!result)
                    return std::unexpected { BodyError { .fault = result.error(),
                                                         .instruction = static_cast<uint32_t>(index) } };
            }
            Require(_frames.empty());
            // Checked: every step, the final end included, kept the peak within maxOperands, which
            // fits a uint32_t.
            _shape.maxOperands = static_cast<uint32_t>(_peakOperands);
            return _shape;
        }

      private:
        // --- The operand and control stacks, as the spec appendix names them ---

        void push(Operand const& operand)
        {
            _operands.push_back(operand);
            _peakOperands = std::max(_peakOperands, _operands.size());
        }

        void pushAll(std::span<ValueType const> types)
        {
            for (auto const& type: types)
                push(type);
        }

        [[nodiscard]] std::expected<Operand, Fault> pop()
        {
            auto const& frame = _frames.back();
            if (_operands.size() == frame.height)
            {
                if (frame.reachability == Reachability::Unreachable)
                    return Operand {};
                return fail(ValidationErrorCode::TypeMismatch);
            }
            auto const operand = _operands.back();
            shrinkTo(_operands.size() - 1);
            return operand;
        }

        [[nodiscard]] std::expected<Operand, Fault> pop(ValueType const& expected)
        {
            return pop().and_then([&](Operand const& actual) -> std::expected<Operand, Fault> {
                if (actual && !_context.matches(*actual, expected))
                    return fail(ValidationErrorCode::TypeMismatch);
                return actual;
            });
        }

        [[nodiscard]] Check popAll(std::span<ValueType const> types)
        {
            for (auto const& type: types | std::views::reverse)
                if (auto const popped = pop(type); !popped)
                    return fail(popped.error());
            return {};
        }

        /// Pops @p types at once, as valid.ml's pop does, and on a mismatch records the operands: those
        /// required, and the top ones of the block in their place, as many as there are up to as many
        /// as required, below which an unreachable block's polymorphic stack supplies Unknowns.
        [[nodiscard]] Check popRecording(std::span<ValueType const> types)
        {
            auto const& frame = _frames.back();
            auto const taken = std::min(types.size(), _operands.size() - frame.height);
            auto const supplied = frame.reachability == Reachability::Unreachable ? types.size() - taken : 0;
            auto const top = std::span { _operands }.last(taken);
            if (!matchingTop(types))
            {
                auto mismatch = OperandMismatch { .required = { types.begin(), types.end() },
                                                  .actual = std::vector<Operand>(supplied) };
                mismatch.actual.insert(mismatch.actual.end(), top.begin(), top.end());
                return fail(Fault { .code = ValidationErrorCode::TypeMismatch,
                                    .subject = std::nullopt,
                                    .mismatch = std::move(mismatch),
                                    .disabled = std::nullopt });
            }
            shrinkTo(_operands.size() - taken);
            return {};
        }

        /// Whether the top of the stack matches @p types in place, as popAll(types) would find it: an
        /// operand in its slot must match its type, and on an unreachable frame the slots below the
        /// frame's floor are Unknowns, which match any. Every way popAll fails is one TypeMismatch, so
        /// which slot fails first is unobservable and the check needs no order.
        /// @return How many of @p types the frame holds operands for, unless they do not match.
        [[nodiscard]] std::optional<std::size_t> matchingTop(std::span<ValueType const> types) const
        {
            auto const& frame = _frames.back();
            auto const taken = std::min(types.size(), _operands.size() - frame.height);
            if (taken < types.size() && frame.reachability == Reachability::Reachable)
                return std::nullopt;
            auto const matching =
                std::ranges::equal(std::span { _operands }.last(taken),
                                   types.last(taken),
                                   [this](Operand const& actual, ValueType const& required) {
                                       return !actual || _context.matches(*actual, required);
                                   });
            if (!matching)
                return std::nullopt;
            return taken;
        }

        /// Whether the top of the stack is @p types, slot for slot, as the last branch that passed
        /// through them left it: nothing below its top has been popped since, and the current frame
        /// holds all of it. Such a top matches @p types, subtyping being reflexive, without a look.
        [[nodiscard]] bool topIsRecorded(std::span<ValueType const> types) const noexcept
        {
            return types.data() == _equalTop.data() && types.size() == _equalTop.size()
                   && _operands.size() == _equalTopEnd
                   && _equalTopEnd >= _frames.back().height + types.size();
        }

        /// Checks the top of the stack against @p types in place: popAll(types) without the pops.
        [[nodiscard]] Check matchTop(std::span<ValueType const> types) const
        {
            if (topIsRecorded(types) || matchingTop(types))
                return {};
            return fail(ValidationErrorCode::TypeMismatch);
        }

        /// Types the operands a branch that may fall through carries (br_if, br_on_null,
        /// br_on_non_null): checks them against @p types in place and leaves @p types in their slots,
        /// the less precise types the spec's pop and push of them would leave. An unreachable frame's
        /// missing operands are supplied below the present ones. The top is then recorded, so that the
        /// next branch through the same types at the same height costs nothing.
        [[nodiscard]] Check passThrough(std::span<ValueType const> types)
        {
            if (topIsRecorded(types))
                return {};
            auto const taken = matchingTop(types);
            if (!taken)
                return fail(ValidationErrorCode::TypeMismatch);
            auto const present = _operands.end() - static_cast<std::ptrdiff_t>(*taken);
            auto const supplied = types.first(types.size() - *taken);
            std::ranges::copy(types.last(*taken), present);
            _operands.insert(present, supplied.begin(), supplied.end());
            _peakOperands = std::max(_peakOperands, _operands.size());
            _equalTop = types;
            _equalTopEnd = _operands.size();
            return {};
        }

        /// Pops the stack down to @p height, forgetting a recorded top it reaches into.
        void shrinkTo(std::size_t height)
        {
            _operands.resize(height);
            if (height < _equalTopEnd)
                _equalTop = {};
        }

        /// The reference on top of the stack, which ref.as_non_null and br_on_null take, without popping
        /// it: the reference interpreter's peek_ref. An Unknown operand, or none at all, is a (ref bot);
        /// only a top that is no reference fails, so that an empty stack fails at the pop, after the
        /// instruction's other checks.
        [[nodiscard]] std::expected<ValueType, Fault> peekReference() const
        {
            if (_operands.size() == _frames.back().height || !_operands.back())
                return BottomReference;
            if (_operands.back()->kind != ValueKind::Ref)
                return fail(ValidationErrorCode::TypeMismatch);
            return *_operands.back();
        }

        void pushFrame(Opcode opcode, BlockSignature const& signature)
        {
            _frames.push_back(Frame { .opcode = opcode,
                                      .params = signature.params,
                                      .results = signature.results,
                                      .height = _operands.size(),
                                      .setLocalsHeight = _setLocals.size(),
                                      .reachability = Reachability::Reachable,
                                      .brTableStamp = 0 });
            // The body's own frame, the function's label, is not one of its labels.
            _shape.maxLabels = std::max(_shape.maxLabels, static_cast<uint32_t>(_frames.size() - 1));
            pushAll(signature.params);
        }

        [[nodiscard]] std::expected<Frame, Fault> popFrame()
        {
            return popAll(_frames.back().results).and_then([this]() -> std::expected<Frame, Fault> {
                auto const frame = _frames.back();
                if (_operands.size() != frame.height)
                    return fail(ValidationErrorCode::TypeMismatch);
                _frames.pop_back();
                return frame;
            });
        }

        void markUnreachable()
        {
            auto& frame = _frames.back();
            shrinkTo(frame.height);
            frame.reachability = Reachability::Unreachable;
        }

        // --- Local initialization (typed function references) ---
        //
        // A local of a non-defaultable type starts unset; local.set and local.tee set it until the
        // end of the block they are in, and a block's else or end restores what was set at its
        // start. _setLocals is the stack of the locals set in the open blocks, each block keeping
        // its height (Frame::setLocalsHeight); _setStamps tells in O(1) whether one is set, by
        // holding _generation for it. The stamps are sized by the highest local index set so far
        // and never cleared between bodies: a new generation unsets all at once, so a body's cost
        // is that of its own sets, never of the locals it declares.

        void startLocalInitialization()
        {
            _setLocals.clear();
            ++_generation; // 64 bits: no validator lives through 2^64 bodies, so it never wraps
        }

        /// Whether local @p index, of @p type, is set: a parameter or a local with a default always is.
        [[nodiscard]] bool isSet(Body const& body, uint32_t index, ValueType const& type) const noexcept
        {
            if (index < body.params.size() || binary::isDefaultable(type))
                return true;
            return index < _setStamps.size() && _setStamps[index] == _generation;
        }

        /// Records @p index, a local of @p type, as set, unless it is already.
        void setLocal(Body const& body, uint32_t index, ValueType const& type)
        {
            if (isSet(body, index, type))
                return;
            if (index >= _setStamps.size())
                _setStamps.resize(std::size_t { index } + 1, 0);
            _setStamps[index] = _generation;
            _setLocals.push_back(index);
        }

        /// Unsets the locals set since @p height.
        void restoreLocals(std::size_t height)
        {
            for (auto const index: std::span { _setLocals }.subspan(height))
                _setStamps[index] = 0;
            _setLocals.resize(height);
        }

        /// Checks that local @p index, of @p type, may be read.
        [[nodiscard]] Check readable(Body const& body, uint32_t index, ValueType const& type) const
        {
            return check(isSet(body, index, type), ValidationErrorCode::UninitializedLocal);
        }

        // --- Lookups ---

        [[nodiscard]] std::expected<Frame const*, Fault> label(uint32_t depth) const
        {
            if (depth >= _frames.size())
                return failNaming(ValidationErrorCode::UnknownLabel, depth);
            return &_frames[_frames.size() - 1 - depth];
        }

        /// The frame of label @p depth, which label(depth) has found.
        [[nodiscard]] Frame& frameAt(uint32_t depth) noexcept { return _frames[_frames.size() - 1 - depth]; }

        [[nodiscard]] std::expected<ValueType, Fault> local(Body const& body, uint32_t index) const
        {
            if (index < body.params.size())
                return body.params[index];
            auto const declared = uint64_t { index } - body.params.size();
            auto const run = std::ranges::upper_bound(_localRunEnds, declared);
            if (run == _localRunEnds.end())
                return failNaming(ValidationErrorCode::UnknownLocal, index);
            return body.localRuns[static_cast<std::size_t>(run - _localRunEnds.begin())].type;
        }

        [[nodiscard]] std::expected<GlobalType const*, Fault> global(Body const& body, uint32_t index) const
        {
            if (index >= body.globals.size())
                return failNaming(ValidationErrorCode::UnknownGlobal, index);
            return &body.globals[index];
        }

        [[nodiscard]] Check elem(uint32_t index) const
        {
            return checkIndex(
                index, _context.module.elements.size(), ValidationErrorCode::UnknownElemSegment);
        }

        [[nodiscard]] Check data(uint32_t index) const
        {
            return checkIndex(index, _context.module.data.size(), ValidationErrorCode::UnknownDataSegment);
        }

        [[nodiscard]] std::expected<BlockSignature, Fault> blockSignature(
            Instruction const& instruction) const
        {
            switch (instruction.blockKind)
            {
                case binary::BlockType::Kind::Empty: return BlockSignature {};
                case binary::BlockType::Kind::Value:
                    return _context.valueType(instruction.type).transform([&] {
                        return BlockSignature { .params = {}, .results = std::span { &instruction.type, 1 } };
                    });
                case binary::BlockType::Kind::TypeIndex: break; // checked below the switch
            }
            return _context.funcType(instruction.a).transform([&] {
                auto const& type = _context.module.funcType(instruction.a);
                return BlockSignature { .params = type.params, .results = type.results };
            });
        }

        // --- Instructions ---

        /// Pops the operands of @p row and pushes its result.
        [[nodiscard]] Check applySignature(binary::SignatureRow const& row)
        {
            for (auto const kind: row.paramKinds() | std::views::reverse)
                if (auto const popped = pop(ValueType { .kind = kind }); !popped)
                    return fail(popped.error());
            for (auto const kind: row.resultKinds())
                push(ValueType { .kind = kind });
            return {};
        }

        [[nodiscard]] Check memoryAccess(MemoryAccess const& row, Instruction const& instruction)
        {
            // MemArg::memory is in b, its alignment exponent in a.
            auto const value = ValueType { .kind = row.value };
            return _context.memory(instruction.b).and_then([&](MemoryType const* memory) {
                auto const addressType = memory->limits.addressType;
                return check(instruction.a <= row.naturalAlignment(),
                             ValidationErrorCode::AlignmentMustNotBeLarger)
                    .and_then([&] {
                        return check(addressType == AddressType::I64 || instruction.c <= MaxI32Offset,
                                     ValidationErrorCode::OffsetOutOfRange);
                    })
                    .and_then([&] { return checkLanes(instruction); })
                    .and_then([&]() -> Check {
                        // A store pops the value it writes, and a lane access the vector it changes.
                        if (row.access == MemoryAccessKind::Store || row.shape == VectorShape::Lane)
                            if (auto const popped = pop(value); !popped)
                                return fail(popped.error());
                        if (auto const popped = pop(binary::addressValueType(addressType)); !popped)
                            return fail(popped.error());
                        if (row.access == MemoryAccessKind::Load)
                            push(value);
                        return {};
                    });
            });
        }

        /// Types an atomic access, wait or notify as valid.ml's check_memop in its Atomic mode: the memory,
        /// an alignment of exactly the access's width, the offset, then its operands after the address.
        /// Any memory admits one, shared or not.
        [[nodiscard]] Check atomicMemoryAccess(binary::AtomicMemoryOperands const& row,
                                               Instruction const& instruction)
        {
            // MemArg::memory is in b, its alignment exponent in a, its offset in c.
            return _context.memory(instruction.b).and_then([&](MemoryType const* memory) {
                auto const addressType = memory->limits.addressType;
                auto const natural = static_cast<uint32_t>(std::countr_zero(row.widthBytes));
                return check(instruction.a == natural, ValidationErrorCode::AtomicAlignmentMustBeNatural)
                    .and_then([&] {
                        return check(addressType == AddressType::I64 || instruction.c <= MaxI32Offset,
                                     ValidationErrorCode::OffsetOutOfRange);
                    })
                    .and_then([&]() -> Check {
                        auto const operands = std::span { row.operands }.first(row.operandCount);
                        for (auto const kind: operands | std::views::reverse)
                            if (auto const popped = pop(ValueType { .kind = kind }); !popped)
                                return fail(popped.error());
                        if (auto const popped = pop(binary::addressValueType(addressType)); !popped)
                            return fail(popped.error());
                        if (row.result)
                            push(ValueType { .kind = *row.result });
                        return {};
                    });
            });
        }

        /// Pops the operands of a bulk instruction, @p types from the bottom of the stack up.
        [[nodiscard]] Check popOperands(std::initializer_list<ValueType> types)
        {
            return popAll(std::span { types.begin(), types.size() });
        }

        /// The value type of a copy's count between memories or tables @p destination and @p source.
        template <typename Entity>
        [[nodiscard]] static ValueType copyCountOf(Entity const* destination, Entity const* source) noexcept
        {
            return binary::addressValueType(
                binary::copyCountType(destination->limits.addressType, source->limits.addressType));
        }

        /// The value type of the addresses of @p memory or table.
        template <typename Entity>
        [[nodiscard]] static ValueType addressOf(Entity const* entity) noexcept
        {
            return binary::addressValueType(entity->limits.addressType);
        }

        [[nodiscard]] Check pushAfter(std::expected<Operand, Fault> const& popped, ValueType const& type)
        {
            if (!popped)
                return fail(popped.error());
            push(type);
            return {};
        }

        /// Checks the lane immediates of @p instruction: a lane index below its LaneTable count,
        /// or a shuffle's 16 lane indices below ShuffleLaneCount. Any other instruction has none.
        [[nodiscard]] Check checkLanes(Instruction const& instruction) const
        {
            switch (binary::opcodeInfo(instruction.opcode).immediate)
            {
                case ImmediateKind::LaneIndex:
                case ImmediateKind::MemArgLane: {
                    auto const row = std::ranges::find(LaneTable, instruction.opcode, &LaneRow::opcode);
                    return check(instruction.lane < row->laneCount, ValidationErrorCode::InvalidLaneIndex);
                }
                case ImmediateKind::Shuffle:
                    return check(std::ranges::all_of(binary::v128LiteralOf(_context.module, instruction),
                                                     [](std::byte lane) {
                                                         return std::to_integer<unsigned>(lane)
                                                                < ShuffleLaneCount;
                                                     }),
                                 ValidationErrorCode::InvalidLaneIndex);
                default: return {};
            }
        }

        [[nodiscard]] Check step(Body const& body, Instruction const& instruction)
        {
            auto const& info = binary::opcodeInfo(instruction.opcode);
            if (info.signature != OpcodeSignature::Special)
                return checkLanes(instruction).and_then([&] {
                    return applySignature(binary::signatureInfo(info.signature));
                });
            if (auto const* access = binary::memoryAccessOf(instruction.opcode))
                return memoryAccess(*access, instruction);
            if (auto const atomic = binary::atomicMemoryOperandsOf(instruction.opcode))
                return atomicMemoryAccess(*atomic, instruction);
            return special(body, instruction);
        }

        /// Types the instructions SignatureTable and MemoryAccessTable leave to code.
        [[nodiscard]] Check special(Body const& body, Instruction const& instruction)
        {
            switch (instruction.opcode)
            {
                case Opcode::Unreachable: markUnreachable(); return {};

                case Opcode::Block:
                case Opcode::Loop:
                    return blockSignature(instruction).and_then([&](BlockSignature const& signature) {
                        return popAll(signature.params).transform([&] {
                            pushFrame(instruction.opcode, signature);
                        });
                    });
                case Opcode::If:
                    return blockSignature(instruction).and_then([&](BlockSignature const& signature) {
                        return pop(binary::I32)
                            .and_then([&](Operand const&) { return popAll(signature.params); })
                            .transform([&] { pushFrame(Opcode::If, signature); });
                    });
                case Opcode::TryTable:
                    // As valid.ml: the block type, then each clause against the labels around the
                    // try_table, whose own label its clauses cannot name.
                    return blockSignature(instruction).and_then([&](BlockSignature const& signature) {
                        return catchClauses(body, instruction)
                            .and_then([&] { return popAll(signature.params); })
                            .transform([&] { pushFrame(Opcode::TryTable, signature); });
                    });
                case Opcode::Throw:
                    return _context.tag(instruction.a).and_then([this](FuncType const* type) {
                        return popRecording(type->params).transform([this] { markUnreachable(); });
                    });
                case Opcode::ThrowRef:
                    return pop(binary::ExnRef).transform([this](Operand const&) { markUnreachable(); });
                case Opcode::Else:
                    return popFrame().transform([this](Frame const& frame) {
                        restoreLocals(frame.setLocalsHeight);
                        pushFrame(Opcode::Else,
                                  BlockSignature { .params = frame.params, .results = frame.results });
                    });
                case Opcode::End:
                    return popFrame().and_then([this](Frame const& frame) -> Check {
                        restoreLocals(frame.setLocalsHeight);
                        // An if without else passes its params through the missing else branch.
                        if (frame.opcode == Opcode::If
                            && !std::ranges::equal(
                                frame.params, frame.results, [this](auto const& param, auto const& result) {
                                    return _context.matches(param, result);
                                }))
                            return fail(ValidationErrorCode::TypeMismatch);
                        pushAll(frame.results);
                        return {};
                    });

                case Opcode::Br:
                    return label(instruction.a).and_then([this](Frame const* frame) {
                        return matchTop(frame->labelTypes()).transform([this] { markUnreachable(); });
                    });
                case Opcode::BrIf:
                    // The label first: the reference interpreter reports an unknown label before
                    // a missing condition.
                    return label(instruction.a).and_then([this](Frame const* frame) {
                        return pop(binary::I32).and_then([this, frame](Operand const&) {
                            return passThrough(frame->labelTypes());
                        });
                    });
                case Opcode::BrOnNull:
                    // As valid.ml: the reference peeked, the label looked up, then the operands popped.
                    return peekReference().and_then([&](ValueType const& reference) {
                        return label(instruction.a).and_then([&](Frame const* frame) {
                            return pop()
                                .and_then([&](Operand const&) { return passThrough(frame->labelTypes()); })
                                .transform([&] { push(nonNullOf(reference)); });
                        });
                    });
                case Opcode::BrOnNonNull:
                    // As valid.ml: the label first, whose last type must be a reference; the operand
                    // is then popped as that type admitting null, and the branch carries it non-null.
                    return label(instruction.a).and_then([&](Frame const* frame) -> Check {
                        auto const types = frame->labelTypes();
                        if (types.empty() || types.back().kind != ValueKind::Ref)
                            return fail(ValidationErrorCode::TypeMismatch);
                        auto const fallingThrough = types.first(types.size() - 1);
                        auto nullable = types.back();
                        nullable.nullable = binary::Nullable::Yes;
                        return pop(nullable).and_then(
                            [&](Operand const&) { return passThrough(fallingThrough); });
                    });
                case Opcode::BrTable: return brTable(body, instruction);
                case Opcode::Return: return matchTop(body.results).transform([this] { markUnreachable(); });

                case Opcode::Call:
                    return _context.function(instruction.a).and_then([&] {
                        return call(_context.functionType(instruction.a));
                    });
                case Opcode::CallIndirect:
                    return indirectTable(instruction).and_then([&](TableType const* table) {
                        return pop(addressOf(table)).and_then([&](Operand const&) {
                            return call(_context.module.funcType(instruction.a));
                        });
                    });

                case Opcode::CallRef:
                    return _context.funcType(instruction.a)
                        .and_then(
                            [&] { return pop(binary::concreteRef(instruction.a, binary::Nullable::Yes)); })
                        .and_then(
                            [&](Operand const&) { return call(_context.module.funcType(instruction.a)); });

                // The tail forms, as valid.ml: what a call checks of its immediates, then the callee's
                // results against the function's, then the call's operands popped, and the stack
                // polymorphic afterwards.
                case Opcode::ReturnCall:
                    return _context.function(instruction.a).and_then([&] {
                        return tailCall(body, _context.functionType(instruction.a), std::nullopt);
                    });
                case Opcode::ReturnCallIndirect:
                    return indirectTable(instruction).and_then([&](TableType const* table) {
                        return tailCall(body, _context.module.funcType(instruction.a), addressOf(table));
                    });
                case Opcode::ReturnCallRef:
                    return _context.funcType(instruction.a).and_then([&] {
                        return tailCall(body,
                                        _context.module.funcType(instruction.a),
                                        binary::concreteRef(instruction.a, binary::Nullable::Yes));
                    });

                case Opcode::Drop: return pop().transform([](Operand const&) {});
                case Opcode::Select: return select();
                case Opcode::SelectTyped: {
                    auto const types = binary::selectTypesOf(body.sideTables, instruction);
                    if (types.size() != 1)
                        return fail(ValidationErrorCode::InvalidResultArity);
                    auto const& type = types.front();
                    return _context.valueType(type)
                        .and_then([this] { return pop(binary::I32); })
                        .and_then([&](Operand const&) { return pop(type); })
                        .and_then([&](Operand const&) { return pushAfter(pop(type), type); });
                }

                case Opcode::LocalGet:
                    return local(body, instruction.a).and_then([&](ValueType const& type) {
                        return readable(body, instruction.a, type).transform([&] { push(type); });
                    });
                case Opcode::LocalSet:
                    return local(body, instruction.a).and_then([&](ValueType const& type) {
                        return pop(type).transform(
                            [&](Operand const&) { setLocal(body, instruction.a, type); });
                    });
                case Opcode::LocalTee:
                    return local(body, instruction.a).and_then([&](ValueType const& type) {
                        return pushAfter(pop(type), type).transform([&] {
                            setLocal(body, instruction.a, type);
                        });
                    });
                case Opcode::GlobalGet:
                    return global(body, instruction.a).transform([this](GlobalType const* type) {
                        push(type->type);
                    });
                case Opcode::GlobalSet:
                    return global(body, instruction.a).and_then([this](GlobalType const* type) -> Check {
                        if (type->mutability != Mutability::Var)
                            return fail(ValidationErrorCode::ImmutableGlobal);
                        return pop(type->type).transform([](Operand const&) {});
                    });

                case Opcode::TableGet:
                    return _context.table(instruction.a).and_then([this](TableType const* table) {
                        return pushAfter(pop(addressOf(table)), table->element);
                    });
                case Opcode::TableSet:
                    return _context.table(instruction.a).and_then([this](TableType const* table) {
                        return popOperands({ addressOf(table), table->element });
                    });
                case Opcode::TableSize:
                    return _context.table(instruction.a).transform([this](TableType const* table) {
                        push(addressOf(table));
                    });
                case Opcode::TableGrow:
                    return _context.table(instruction.a).and_then([this](TableType const* table) {
                        return popOperands({ table->element, addressOf(table) }).transform([&] {
                            push(addressOf(table));
                        });
                    });
                case Opcode::TableFill:
                    return _context.table(instruction.a).and_then([this](TableType const* table) {
                        return popOperands({ addressOf(table), table->element, addressOf(table) });
                    });
                case Opcode::TableCopy:
                    // a is the destination, b the source; the count is i64 only if both are.
                    return _context.table(instruction.a).and_then([&](TableType const* destination) {
                        return _context.table(instruction.b).and_then([&](TableType const* source) {
                            return check(_context.matches(source->element, destination->element),
                                         ValidationErrorCode::TypeMismatch)
                                .and_then([&] {
                                    return popOperands({ addressOf(destination),
                                                         addressOf(source),
                                                         copyCountOf(destination, source) });
                                });
                        });
                    });
                case Opcode::TableInit:
                    // a is the element segment, b the table; the interpreter looks the table up first.
                    return _context.table(instruction.b).and_then([&](TableType const* table) {
                        return elem(instruction.a).and_then([&] {
                            return check(_context.matches(_context.module.elements[instruction.a].type,
                                                          table->element),
                                         ValidationErrorCode::TypeMismatch)
                                .and_then([&] {
                                    return popOperands({ addressOf(table), binary::I32, binary::I32 });
                                });
                        });
                    });
                case Opcode::ElemDrop: return elem(instruction.a);

                case Opcode::MemorySize:
                    return _context.memory(instruction.a).transform([this](MemoryType const* memory) {
                        push(addressOf(memory));
                    });
                case Opcode::MemoryGrow:
                    return _context.memory(instruction.a).and_then([this](MemoryType const* memory) {
                        return pushAfter(pop(addressOf(memory)), addressOf(memory));
                    });
                case Opcode::MemoryFill:
                    return _context.memory(instruction.a).and_then([this](MemoryType const* memory) {
                        return popOperands({ addressOf(memory), binary::I32, addressOf(memory) });
                    });
                case Opcode::MemoryCopy:
                    // a is the destination, b the source; the count is i64 only if both are.
                    return _context.memory(instruction.a).and_then([&](MemoryType const* destination) {
                        return _context.memory(instruction.b).and_then([&](MemoryType const* source) {
                            return popOperands({ addressOf(destination),
                                                 addressOf(source),
                                                 copyCountOf(destination, source) });
                        });
                    });
                case Opcode::MemoryInit:
                    // a is the data segment, b the memory; the interpreter looks the memory up first.
                    return _context.memory(instruction.b).and_then([&](MemoryType const* memory) {
                        return data(instruction.a).and_then([&] {
                            return popOperands({ addressOf(memory), binary::I32, binary::I32 });
                        });
                    });
                case Opcode::DataDrop: return data(instruction.a);

                case Opcode::RefNull:
                    return _context.valueType(instruction.type).transform([&] { push(instruction.type); });
                case Opcode::RefIsNull:
                    return pop().and_then([this](Operand const& operand) -> Check {
                        if (!isReference(operand))
                            return fail(ValidationErrorCode::TypeMismatch);
                        push(binary::I32);
                        return {};
                    });
                case Opcode::RefAsNonNull:
                    return peekReference().and_then([this](ValueType const& reference) {
                        return pop().transform([&](Operand const&) { push(nonNullOf(reference)); });
                    });
                case Opcode::RefFunc:
                    return _context.function(instruction.a)
                        .and_then([&] {
                            if (!std::ranges::binary_search(_context.declaredFunctions, instruction.a))
                                return Check { failNaming(ValidationErrorCode::UndeclaredFunctionReference,
                                                          instruction.a) };
                            return Check {};
                        })
                        .transform([&] { push(_context.functionReference(instruction.a)); });

                default: break;
            }
            // The GC instructions are typed apart (aggregate()), out of line, so that this switch stays the
            // size it is without them and its hot cases inline as they would: a module without GC never
            // reaches them.
            if (binary::opcodeInfo(instruction.opcode).proposal == Feature::GarbageCollection)
                return aggregate(instruction);
            // uncovered-begin(special-default)
            // Every Special opcode has a case above or in aggregate(), a row in MemoryAccessTable, or atomic
            // operands (atomicMemoryOperandsOf: AtomicAccessTable or AtomicSynchronizationTable).
            core::todo(binary::opcodeInfo(instruction.opcode).text);
        }
        // uncovered-end(special-default)

        /// Types a GC instruction of the Special signature (special()'s, apart): out of line, and laid out
        /// apart from the hot code, which a module without GC never leaves for it.
        /// @param instruction A GC instruction.
        /// @return Whether it is well typed here.
        [[nodiscard]] ISOLINE_COLD Check aggregate(Instruction const& instruction)
        {
            switch (instruction.opcode)
            {
                case Opcode::RefEq:
                case Opcode::RefI31:
                case Opcode::I31GetS:
                case Opcode::I31GetU:
                case Opcode::ArrayLen: return fixedReference(instruction.opcode);
                case Opcode::AnyConvertExtern:
                case Opcode::ExternConvertAny: return conversion(instruction.opcode);
                case Opcode::RefTest:
                case Opcode::RefTestNull:
                    return castOperand(instruction.type).transform([this] { push(binary::I32); });
                case Opcode::RefCast:
                case Opcode::RefCastNull:
                    return castOperand(instruction.type).transform([&] { push(instruction.type); });
                case Opcode::BrOnCast: return brOnCast(instruction, CastBranchTaken::OnSuccess);
                case Opcode::BrOnCastFail: return brOnCast(instruction, CastBranchTaken::OnFailure);

                case Opcode::StructNew: return structNew(instruction.a, InitialValues::Operands);
                case Opcode::StructNewDefault: return structNew(instruction.a, InitialValues::Defaults);
                case Opcode::StructGet:
                case Opcode::StructGetS:
                case Opcode::StructGetU:
                    return structField(instruction).and_then([&](FieldType const* field) {
                        return checkRead(instruction.opcode, *field).and_then([&] {
                            return pushAfter(pop(objectReference(instruction.a)),
                                             binary::unpackedType(field->storage));
                        });
                    });
                case Opcode::StructSet:
                    return structField(instruction).and_then([&](FieldType const* field) {
                        return check(field->mutability == Mutability::Var,
                                     ValidationErrorCode::ImmutableField)
                            .and_then([&] {
                                return popOperands(
                                    { objectReference(instruction.a), binary::unpackedType(field->storage) });
                            });
                    });

                case Opcode::ArrayNew: return arrayNew(instruction.a, InitialValues::Operands);
                case Opcode::ArrayNewDefault: return arrayNew(instruction.a, InitialValues::Defaults);
                case Opcode::ArrayNewFixed:
                    return _context.arrayElement(instruction.a).and_then([&](FieldType const* element) {
                        return popRepeated(binary::unpackedType(element->storage), instruction.b)
                            .transform([&] { push(newObjectReference(instruction.a)); });
                    });
                case Opcode::ArrayNewData:
                    return arrayFromData(instruction).and_then([&](FieldType const*) {
                        return popOperands({ binary::I32, binary::I32 }).transform([&] {
                            push(newObjectReference(instruction.a));
                        });
                    });
                case Opcode::ArrayNewElem:
                    return arrayFromElements(instruction).and_then([&](FieldType const*) {
                        return popOperands({ binary::I32, binary::I32 }).transform([&] {
                            push(newObjectReference(instruction.a));
                        });
                    });
                case Opcode::ArrayGet:
                case Opcode::ArrayGetS:
                case Opcode::ArrayGetU:
                    return _context.arrayElement(instruction.a).and_then([&](FieldType const* element) {
                        return checkRead(instruction.opcode, *element).and_then([&] {
                            return popOperands({ objectReference(instruction.a), binary::I32 })
                                .transform([&] { push(binary::unpackedType(element->storage)); });
                        });
                    });
                case Opcode::ArraySet:
                    return mutableArray(instruction.a).and_then([&](FieldType const* element) {
                        return popOperands({ objectReference(instruction.a),
                                             binary::I32,
                                             binary::unpackedType(element->storage) });
                    });
                case Opcode::ArrayFill:
                    return mutableArray(instruction.a).and_then([&](FieldType const* element) {
                        return popOperands({ objectReference(instruction.a),
                                             binary::I32,
                                             binary::unpackedType(element->storage),
                                             binary::I32 });
                    });
                case Opcode::ArrayCopy: return arrayCopy(instruction);
                case Opcode::ArrayInitData:
                case Opcode::ArrayInitElem: {
                    // The destination's mutability first, then the segment, as valid.ml checks them.
                    auto const segment = [&] {
                        return instruction.opcode == Opcode::ArrayInitData ? arrayFromData(instruction)
                                                                           : arrayFromElements(instruction);
                    };
                    return mutableArray(instruction.a)
                        .and_then([&](FieldType const*) { return segment(); })
                        .and_then([&](FieldType const*) {
                            return popOperands(
                                { objectReference(instruction.a), binary::I32, binary::I32, binary::I32 });
                        });
                }

                default: break; // uncovered(aggregate-default)
            }
            // uncovered-begin(aggregate-default)
            // Every GC instruction special() hands here has a case above.
            core::todo(binary::opcodeInfo(instruction.opcode).text);
        }
        // uncovered-end(aggregate-default)

        // --- GC ---

        /// A nullable reference to the type @p typeIndex names: what a GC instruction takes its object as.
        [[nodiscard]] static ValueType objectReference(uint32_t typeIndex) noexcept
        {
            return binary::concreteRef(typeIndex, binary::Nullable::Yes);
        }

        /// A non-null reference to the type @p typeIndex names: what a struct.new or array.new pushes.
        [[nodiscard]] static ValueType newObjectReference(uint32_t typeIndex) noexcept
        {
            return binary::concreteRef(typeIndex, binary::Nullable::No);
        }

        /// Types @p opcode by its FixedReferenceTable row.
        [[nodiscard]] Check fixedReference(Opcode opcode)
        {
            auto const row = std::ranges::find(FixedReferenceTable, opcode, &FixedReferenceRow::opcode);
            return popAll(row->operands()).transform([&] { push(row->result); });
        }

        /// Types @p opcode by its ConversionTable row: the operand's nullability, looked at before the pop
        /// as valid.ml's peek_ref does, is the result's.
        [[nodiscard]] Check conversion(Opcode opcode)
        {
            auto const row = std::ranges::find(ConversionTable, opcode, &ConversionRow::opcode);
            return peekReference().and_then([&](ValueType const& reference) {
                return pushAfter(pop(referenceTo(row->from, reference.nullable)),
                                 referenceTo(row->to, reference.nullable));
            });
        }

        /// Checks that @p field, which @p opcode reads, is stored as its ReadTable row requires: packed for
        /// an extending read, unpacked for any other.
        [[nodiscard]] static Check checkRead(Opcode opcode, FieldType const& field)
        {
            auto const row = std::ranges::find(ReadTable, opcode, &ReadRow::opcode);
            auto const packed = field.storage.packed != binary::PackedType::None;
            return check(packed == (row->extension != Extension::None), row->misfit);
        }

        /// Pops what ref.test and ref.cast of @p target take: a reference of the hierarchy @p target belongs
        /// to, admitting null (valid.ml's top_of_heaptype), once @p target names only known types.
        [[nodiscard]] Check castOperand(ValueType const& target)
        {
            return _context.valueType(target).and_then([&] {
                auto const top = topOf(target.heap, _context.typeContext());
                return pop(referenceTo(top, binary::Nullable::Yes)).transform([](Operand const&) {});
            });
        }

        /// Types br_on_cast and br_on_cast_fail, as valid.ml: both types known, the target a subtype of
        /// the source, and a label whose last type takes what the branch carries (@p taken decides: the
        /// target, or the source without it, castDifference()); then the source and the label's other
        /// types are popped, those passed through, and the fallthrough's type pushed.
        [[nodiscard]] Check brOnCast(Instruction const& instruction, CastBranchTaken taken)
        {
            auto const source = instruction.castSource();
            auto const target = instruction.type;
            return _context.valueType(source)
                .and_then([&] { return _context.valueType(target); })
                .and_then([&] {
                    return check(_context.matches(target, source), ValidationErrorCode::TypeMismatch);
                })
                .and_then([&] { return label(instruction.a); })
                .and_then([&](Frame const* frame) -> Check {
                    auto const difference = castDifference(source, target);
                    auto const branching = taken == CastBranchTaken::OnSuccess ? target : difference;
                    auto const fallingThrough = taken == CastBranchTaken::OnSuccess ? difference : target;
                    auto const types = frame->labelTypes();
                    if (types.empty() || !_context.matches(branching, types.back()))
                        return fail(ValidationErrorCode::TypeMismatch);
                    return pop(source)
                        .and_then([&](Operand const&) { return passThrough(types.first(types.size() - 1)); })
                        .transform([&] { push(fallingThrough); });
                });
        }

        /// The field struct.get or struct.set @p instruction names: a's struct type's field b.
        [[nodiscard]] std::expected<FieldType const*, Fault> structField(Instruction const& instruction) const
        {
            return _context.structType(instruction.a)
                .and_then([&](StructType const* type) -> std::expected<FieldType const*, Fault> {
                    if (instruction.b >= type->fields.size())
                        return failNaming(ValidationErrorCode::UnknownField, instruction.b);
                    return &type->fields[instruction.b];
                });
        }

        /// Types struct.new and struct.new_default of type @p typeIndex: its fields' values popped, last
        /// field on top, or every field defaultable.
        [[nodiscard]] Check structNew(uint32_t typeIndex, InitialValues values)
        {
            return _context.structType(typeIndex).and_then([&](StructType const* type) -> Check {
                if (values == InitialValues::Defaults)
                {
                    if (!std::ranges::all_of(type->fields, [](FieldType const& field) {
                            return binary::isDefaultable(binary::unpackedType(field.storage));
                        }))
                        return fail(ValidationErrorCode::NonDefaultableField);
                }
                else
                {
                    for (auto const& field: type->fields | std::views::reverse)
                        if (auto const popped = pop(binary::unpackedType(field.storage)); !popped)
                            return fail(popped.error());
                }
                push(newObjectReference(typeIndex));
                return {};
            });
        }

        /// Types array.new and array.new_default of type @p typeIndex: the length, beneath it the elements'
        /// value unless the element type's default is taken, which it must have.
        [[nodiscard]] Check arrayNew(uint32_t typeIndex, InitialValues values)
        {
            return _context.arrayElement(typeIndex).and_then([&](FieldType const* element) -> Check {
                auto const type = binary::unpackedType(element->storage);
                if (values == InitialValues::Defaults)
                {
                    if (!binary::isDefaultable(type))
                        return fail(ValidationErrorCode::NonDefaultableArray);
                    return pushAfter(pop(binary::I32), newObjectReference(typeIndex));
                }
                return popOperands({ type, binary::I32 }).transform([&] {
                    push(newObjectReference(typeIndex));
                });
            });
        }

        /// The element type of the array type @p typeIndex names, which must be mutable: array.set,
        /// array.fill and the array.init forms write it.
        [[nodiscard]] std::expected<FieldType const*, Fault> mutableArray(uint32_t typeIndex) const
        {
            return _context.arrayElement(typeIndex).and_then(
                [](FieldType const* element) -> std::expected<FieldType const*, Fault> {
                    if (element->mutability != Mutability::Var)
                        return fail(ValidationErrorCode::ImmutableArray);
                    return element;
                });
        }

        /// The element type of the array @p instruction makes or fills from data segment b: a's array type,
        /// a known segment, and elements that bytes can make: numbers or vectors, packed ones included.
        [[nodiscard]] std::expected<FieldType const*, Fault> arrayFromData(
            Instruction const& instruction) const
        {
            return _context.arrayElement(instruction.a)
                .and_then([&](FieldType const* element) -> std::expected<FieldType const*, Fault> {
                    if (auto const known = data(instruction.b); !known)
                        return fail(known.error());
                    if (binary::unpackedType(element->storage).kind == ValueKind::Ref)
                        return fail(ValidationErrorCode::NonNumericArray);
                    return element;
                });
        }

        /// The element type of the array @p instruction makes or fills from element segment b: a's array
        /// type, a known segment, and a segment type that matches the elements'.
        [[nodiscard]] std::expected<FieldType const*, Fault> arrayFromElements(
            Instruction const& instruction) const
        {
            return _context.arrayElement(instruction.a)
                .and_then([&](FieldType const* element) -> std::expected<FieldType const*, Fault> {
                    if (auto const known = elem(instruction.b); !known)
                        return fail(known.error());
                    if (!_context.matches(_context.module.elements[instruction.b].type,
                                          binary::unpackedType(element->storage)))
                        return fail(ValidationErrorCode::TypeMismatch);
                    return element;
                });
        }

        /// Types array.copy: a's array type the destination, mutable; b's the source, whose elements are
        /// stored as a subtype of the destination's (isStorageSubtype()).
        [[nodiscard]] Check arrayCopy(Instruction const& instruction)
        {
            return _context.arrayElement(instruction.a).and_then([&](FieldType const* destination) {
                return _context.arrayElement(instruction.b).and_then([&](FieldType const* source) {
                    return check(destination->mutability == Mutability::Var,
                                 ValidationErrorCode::ImmutableArray)
                        .and_then([&] {
                            return check(isStorageSubtype(
                                             source->storage, destination->storage, _context.typeContext()),
                                         ValidationErrorCode::ArrayTypesDoNotMatch);
                        })
                        .and_then([&] {
                            return popOperands({ objectReference(instruction.a),
                                                 binary::I32,
                                                 objectReference(instruction.b),
                                                 binary::I32,
                                                 binary::I32 });
                        });
                });
            });
        }

        /// Pops @p count operands of @p type, as array.new_fixed does, however many it names: below an
        /// unreachable frame's floor the polymorphic stack supplies the rest without a pop each, so a count
        /// of 2^32 - 1 costs what the stack holds, not the count.
        [[nodiscard]] Check popRepeated(ValueType const& type, uint32_t count)
        {
            auto const& frame = _frames.back();
            auto const present = std::min<std::size_t>(count, _operands.size() - frame.height);
            if (present < count && frame.reachability == Reachability::Reachable)
                return fail(ValidationErrorCode::TypeMismatch);
            for (auto const& operand: std::span { _operands }.last(present))
                if (operand && !_context.matches(*operand, type))
                    return fail(ValidationErrorCode::TypeMismatch);
            shrinkTo(_operands.size() - present);
            return {};
        }

        [[nodiscard]] Check call(FuncType const& type)
        {
            return popAll(type.params).transform([&] { pushAll(type.results); });
        }

        /// The table call_indirect and return_call_indirect name: known, of functions, and the type
        /// they name known too.
        [[nodiscard]] std::expected<TableType const*, Fault> indirectTable(
            Instruction const& instruction) const
        {
            return _context.table(instruction.b)
                .and_then([&](TableType const* table) -> std::expected<TableType const*, Fault> {
                    return _context.funcType(instruction.a)
                        .and_then([this, table] {
                            return check(_context.matches(table->element, binary::FuncRef),
                                         ValidationErrorCode::TypeMismatch);
                        })
                        .transform([table] { return table; });
                });
        }

        /// Types a tail call of @p type from @p body: its results must match the function's, then
        /// @p callee, the operand naming the callee if any, is popped, and the parameters beneath it.
        [[nodiscard]] Check tailCall(Body const& body, FuncType const& type, std::optional<ValueType> callee)
        {
            auto const returnable = std::ranges::equal(
                type.results, body.results, [this](auto const& result, auto const& expected) {
                    return _context.matches(result, expected);
                });
            return check(returnable, ValidationErrorCode::TypeMismatch)
                .and_then([&]() -> Check {
                    if (!callee)
                        return {};
                    return pop(*callee).transform([](Operand const&) {});
                })
                .and_then([&] { return popAll(type.params); })
                .transform([this] { markUnreachable(); });
        }

        /// Checks the catch clauses of try_table @p instruction: each one's tag is known, and what it
        /// hands its label matches the label's types: the tag's params for catch, then the exnref,
        /// (ref exn), for catch_ref; nothing for catch_all, and the exnref for catch_all_ref.
        [[nodiscard]] Check catchClauses(Body const& body, Instruction const& instruction)
        {
            constexpr auto CaughtReference = binary::ValueType {
                .kind = ValueKind::Ref,
                .nullable = binary::Nullable::No,
                .heap = { .kind = binary::AbstractHeapType::Exn },
            };
            for (auto const& clause: binary::catchClausesOf(body.sideTables, instruction))
            {
                _handed.clear();
                if (binary::catchesByTag(clause.kind))
                {
                    auto const type = _context.tag(clause.tag);
                    if (!type)
                        return fail(type.error());
                    _handed.assign((*type)->params.begin(), (*type)->params.end());
                }
                if (binary::handsReference(clause.kind))
                    _handed.push_back(CaughtReference);
                auto const target = label(clause.label);
                if (!target)
                    return fail(target.error());
                auto const types = (*target)->labelTypes();
                if (!std::ranges::equal(_handed, types, [this](auto const& handed, auto const& required) {
                        return _context.matches(handed, required);
                    }))
                    return fail(ValidationErrorCode::TypeMismatch);
            }
            return {};
        }

        [[nodiscard]] Check select()
        {
            return pop(binary::I32).and_then([this](Operand const&) -> Check {
                auto const first = pop();
                if (!first)
                    return fail(first.error());
                auto const second = pop();
                if (!second)
                    return fail(second.error());
                // Without a type annotation, select takes numbers or vectors only.
                if (!(isNumber(*first) && isNumber(*second)) && !(isVector(*first) && isVector(*second)))
                    return fail(ValidationErrorCode::TypeMismatch);
                if (*first && *second && **first != **second)
                    return fail(ValidationErrorCode::TypeMismatch);
                // The appendix pushes t1, or t2 when t1 is Unknown. An Unknown t1 was either popped at
                // an unreachable frame's floor or is an earlier select's Unknown result, which that
                // select pushed right at the floor; either way nothing typed lies beneath it, so t2 is
                // Unknown too and t1 is always the answer.
                push(*first);
                return {};
            });
        }

        /// Types br_table in Isoline's own order: the default label's lookup, the condition, then each
        /// label's lookup, arity and types in turn, the default label's types last. valid.ml checks the
        /// default label's types first and pops the condition last, so a br_table with an unknown label
        /// and mismatching operands (block (result i32) i64.const 0 i32.const 0 br_table 5 0) is an
        /// unknown label here and a type mismatch there. Every label's types are matched against the
        /// same operands in place, so a label whose frame this br_table has checked, or whose types are
        /// those the label before it was checked against, is not checked again.
        [[nodiscard]] Check brTable(Body const& body, Instruction const& instruction)
        {
            auto const labels = binary::labelsOf(body.sideTables, instruction);
            auto const defaultLabel = label(labels.back());
            if (!defaultLabel)
                return fail(defaultLabel.error());
            auto const arity = (*defaultLabel)->labelTypes().size();
            ++_brTableStamp;
            // Every label has the default label's arity, so the types a label carries are those of
            // another exactly when they are the same span.
            auto const* checked = static_cast<ValueType const*>(nullptr);
            auto const checkTarget = [&](Frame& target) -> Check {
                auto const types = target.labelTypes();
                if (target.brTableStamp != _brTableStamp && types.data() != checked)
                {
                    if (auto const result = matchTop(types); !result)
                        return result;
                    checked = types.data();
                }
                target.brTableStamp = _brTableStamp;
                return {};
            };
            return pop(binary::I32)
                .and_then([&](Operand const&) -> Check {
                    for (auto const depth: labels.first(labels.size() - 1))
                    {
                        auto const target = label(depth);
                        if (!target)
                            return fail(target.error());
                        if ((*target)->labelTypes().size() != arity)
                            return fail(ValidationErrorCode::TypeMismatch);
                        if (auto const result = checkTarget(frameAt(depth)); !result)
                            return result;
                    }
                    return checkTarget(frameAt(labels.back()));
                })
                .transform([&] {
                    // Checking a label used to pop its operands and push them back, Unknowns supplied
                    // by an unreachable frame included, which the frame shape counts: in place, the
                    // high-water mark is what those pushes reached. The default label alone was popped.
                    if (labels.size() > 1)
                        _peakOperands = std::max(_peakOperands, _frames.back().height + arity);
                    markUnreachable();
                });
        }

        Context const& _context;
        std::vector<Operand> _operands;
        std::vector<Frame> _frames;
        std::vector<uint64_t> _localRunEnds;  ///< Per local run, the declared-local index past its end.
        std::span<ValueType const> _equalTop; ///< The types the top of the stack is, slot for slot.
        std::size_t _equalTopEnd = 0;         ///< The stack height _equalTop ends at.
        uint64_t _brTableStamp = 0;           ///< Counts the br_tables typed; a frame's stamp names one.
        std::vector<ValueType> _handed;       ///< Scratch for catchClauses: what a clause hands its label.
        std::vector<uint32_t> _setLocals;     ///< The non-defaultable locals set in the open blocks.
        std::vector<uint64_t> _setStamps;     ///< Per local index, _generation while it is set.
        uint64_t _generation = 0;             ///< The stamp of the body being validated; never 0.
        FrameShape _shape;                    ///< The high-water marks of the body being validated.
        std::size_t _peakOperands = 0;        ///< The operand high-water mark, before it is narrowed.
    };

    // --- The module ---------------------------------------------------------------------------

    /// The globals a constant expression sees, a prefix of the module's, imports first.
    struct VisibleGlobals
    {
        std::size_t count;                 ///< How many it sees.
        std::size_t withGarbageCollection; ///< How many it would see with GC enabled.
    };

    /// Validates one module: builds its context, then checks it in the interpreter's order.
    class ModuleValidator
    {
      public:
        ModuleValidator(Module const& module,
                        FeatureSet features,
                        FeatureSet unrunnable,
                        binary::DecodeLimits const& limits,
                        IValidationObserver* observer):
            _context { .module = module,
                       .features = features,
                       .unrunnable = unrunnable,
                       .limits = limits,
                       .functionTypes = {},
                       .tables = {},
                       .memories = {},
                       .globals = {},
                       .tagTypes = {},
                       .importedGlobalCount = 0,
                       .declaredFunctions = declaredFunctionsOf(module),
                       .canonical = {},
                       .observer = observer },
            _bodies { _context }
        {
        }

        [[nodiscard]] std::expected<ModuleShape, ValidationError> validate(BodyOrder order)
        {
            auto const bodies = [&](BodyOrder at) {
                return [this, at, order]() -> std::expected<void, ValidationError> {
                    return order == at ? checkBodies() : std::expected<void, ValidationError> {};
                };
            };
            return checkTypeSection()
                .and_then([this] { return checkImports(); })
                .and_then([this] { return checkTags(); })
                .and_then([this] { return checkFunctionTypes(); })
                .and_then([this] { return checkTypes(); })
                .and_then([this] { return checkTablesAndMemories(); })
                .and_then([this] { return checkGlobals(); })
                .and_then([this] { return checkElements(); })
                .and_then([this] { return checkData(); })
                .and_then(bodies(BodyOrder::InSectionOrder))
                .and_then([this] { return checkStart(); })
                .and_then([this] { return checkExports(); })
                .and_then(bodies(BodyOrder::Last))
                .and_then([this] { return checkCounts(); })
                .and_then([this] { return checkSupported(); })
                .transform([this] { return std::move(_shape); });
        }

      private:
        [[nodiscard]] Module const& module() const noexcept { return _context.module; }

        /// Checks that each type names only the types it may see, finds every type's canonical id, then
        /// checks each declared sub type against its supertype (checkSubtypeDeclaration()).
        ///
        /// A type's composite type may name every type of its own recursion group, itself and those after
        /// it included, and every type before the group. A sub type lists one supertype, a type before it:
        /// a second is MultipleSupertypes, one past its group UnknownType, and itself or a later type of
        /// its group ForwardSupertype, as valid.ml checks them. Every index is checked before any sub type
        /// is, so a declaration's field comparisons only meet types that exist, and canonical ids.
        ///
        /// Precondition (checked): the module's recursion groups partition its types, as the decoder
        /// and the text reader make them.
        [[nodiscard]] std::expected<void, ValidationError> checkTypeSection()
        {
            Require(binary::partitionsTypes(module().recursionGroups, module().types.size()));
            for (auto const& group: module().recursionGroups)
            {
                // Without GC a type names only the types before it, as a self-reference has no meaning.
                auto const visible = _context.features.has(Feature::GarbageCollection)
                                         ? std::size_t { group.first } + group.count
                                         : std::size_t { group.first };
                for (auto const index: std::views::iota(group.first, group.first + group.count))
                    if (auto const named = checkNamedTypes(index, visible); !named)
                        return moduleError(named.error());
            }
            _context.canonical = binary::canonicalTypeIds(module().types, module().recursionGroups);
            auto const types = _context.typeContext();
            auto const indices =
                std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(module().types.size()));
            // Every depth first: a comparison walks a chain at most maxSubtypeDepth steps, so a too-deep
            // chain a declaration's fields name would otherwise read as a mismatch, not as the limit it
            // exceeds.
            for (auto const index: indices)
                if (auto const depth = checkSubtypeDepth(index, types); !depth)
                    return std::unexpected { depth.error() };
            for (auto const index: indices)
                if (auto const declared = checkSubtypeDeclaration(index, types); !declared)
                    return std::unexpected { declared.error() };
            return {};
        }

        /// Checks the type indices type @p index names: its supertypes (one, before it) and its composite
        /// type's (below @p visible).
        [[nodiscard]] Check checkNamedTypes(uint32_t index, std::size_t visible) const
        {
            auto const& type = module().types[index];
            if (!type.furtherSupertypes.empty())
                return fail(ValidationErrorCode::MultipleSupertypes);
            if (type.supertype)
            {
                auto const supertype = *type.supertype;
                if (auto const known = checkIndex(supertype, visible, ValidationErrorCode::UnknownType);
                    !known)
                    return known;
                if (supertype >= index)
                    return failNaming(ValidationErrorCode::ForwardSupertype, supertype);
            }
            // The first index it names that it may not see, whatever kind of type it is.
            auto result = Check {};
            binary::forEachCompositeTypeIndex(type, [&](uint32_t named) {
                if (result)
                    result = checkIndex(named, visible, ValidationErrorCode::UnknownType);
            });
            return result;
        }

        [[nodiscard]] std::expected<void, ValidationError> checkImports()
        {
            for (auto const& import: module().imports)
            {
                auto result = Check {};
                switch (import.kind)
                {
                    case ExternKind::Func:
                        result = _context.funcType(import.typeIndex);
                        _context.functionTypes.push_back(import.typeIndex);
                        break;
                    case ExternKind::Table:
                        result = _context.valueType(import.table.element).and_then([&] {
                            return checkTable(import.table);
                        });
                        _context.tables.push_back(import.table);
                        break;
                    case ExternKind::Memory:
                        result = checkMemory(import.memory);
                        _context.memories.push_back(import.memory);
                        break;
                    case ExternKind::Global:
                        result = _context.valueType(import.global.type);
                        _context.globals.push_back(import.global);
                        ++_context.importedGlobalCount;
                        break;
                    case ExternKind::Tag:
                        result = _context.tagType(import.typeIndex);
                        _context.tagTypes.push_back(import.typeIndex);
                        break;
                }
                if (!result)
                    return moduleError(result.error());
            }
            return {};
        }

        /// Checks the defined tags, after the imported ones as valid.ml does, before the functions.
        [[nodiscard]] std::expected<void, ValidationError> checkTags()
        {
            for (auto const& tag: module().tags)
            {
                if (auto const result = _context.tagType(tag.typeIndex); !result)
                    return moduleError(result.error());
                _context.tagTypes.push_back(tag.typeIndex);
            }
            return {};
        }

        [[nodiscard]] std::expected<void, ValidationError> checkFunctionTypes()
        {
            for (auto const typeIndex: module().functions)
            {
                if (auto const result = _context.funcType(typeIndex); !result)
                    return moduleError(result.error());
                _context.functionTypes.push_back(typeIndex);
            }
            for (auto const& global: module().globals)
                _context.globals.push_back(global.type);
            for (auto const& table: module().tables)
                _context.tables.push_back(table.type);
            _context.memories.insert(
                _context.memories.end(), module().memories.begin(), module().memories.end());
            return {};
        }

        [[nodiscard]] std::expected<void, ValidationError> checkTypes() const
        {
            // Before multi-value, a function returns at most one value; with it the types are not scanned.
            if (_context.features.has(Feature::MultiValue))
                return {};
            if (std::ranges::all_of(module().types, [](binary::SubType const& type) {
                    auto const* const function = binary::asFuncType(type);
                    return function == nullptr || function->results.size() <= 1;
                }))
                return {};
            return moduleError(
                failDisabled(ValidationErrorCode::InvalidResultArity, Feature::MultiValue).error());
        }

        /// How many globals, imports first, a constant expression sees that GC would let see
        /// @p withGarbageCollection: as many with GC, the imported ones without it.
        [[nodiscard]] VisibleGlobals visibleGlobals(std::size_t withGarbageCollection) const noexcept
        {
            auto const count = _context.features.has(Feature::GarbageCollection)
                                   ? withGarbageCollection
                                   : _context.importedGlobalCount;
            return VisibleGlobals { .count = count, .withGarbageCollection = withGarbageCollection };
        }

        /// Types a constant expression of type @p type: constness first, as the interpreter checks
        /// it, then the stack algorithm over the globals it sees (@p visible): global.get names one of
        /// them, immutable. One GC would let it see is unknown, GC named as the proposal that admits it.
        [[nodiscard]] Check checkConstant(ConstExpr const& expression,
                                          ValueType const& type,
                                          VisibleGlobals const& visible)
        {
            for (auto const& instruction: expression)
            {
                auto const row = std::ranges::find(ConstantTable, instruction.opcode, &ConstantRow::opcode);
                if (row == ConstantTable.end())
                    return fail(ValidationErrorCode::ConstantExpressionRequired);
                if (row->required && !_context.features.has(*row->required))
                    return failDisabled(ValidationErrorCode::ConstantExpressionRequired, *row->required);
                if (instruction.opcode != Opcode::GlobalGet)
                    continue;
                if (instruction.a >= visible.count)
                {
                    // GC is the fix only for a global it would let the expression read: one it sees,
                    // immutable.
                    auto const admitted = instruction.a < visible.withGarbageCollection
                                          && _context.globals[instruction.a].mutability == Mutability::Const;
                    return fail(Fault { .code = ValidationErrorCode::UnknownGlobal,
                                        .subject = instruction.a,
                                        .mismatch = std::nullopt,
                                        .disabled = admitted ? std::optional { Feature::GarbageCollection }
                                                             : std::nullopt });
                }
                if (_context.globals[instruction.a].mutability != Mutability::Const)
                    return fail(ValidationErrorCode::ConstantExpressionRequired);
            }
            auto const body = Body {
                .instructions = expression,
                .sideTables = _constantSideTables,
                .params = {},
                .localRuns = {},
                .results = std::span { &type, 1 },
                .globals = std::span { _context.globals }.first(visible.count),
            };
            return _bodies.validate(body)
                .transform([](FrameShape const&) {})
                .transform_error([](BodyError const& error) { return error.fault; });
        }

        /// The globals a segment's constant expressions see, checked after every global (valid.ml's
        /// check_module): all of them with GC.
        [[nodiscard]] VisibleGlobals everyGlobal() const noexcept
        {
            return visibleGlobals(_context.globals.size());
        }

        /// Checks the defined globals in order: with GC each initializer sees the imported globals and
        /// the defined ones before it (valid.ml's check_global), without it the imported ones only.
        [[nodiscard]] std::expected<void, ValidationError> checkGlobals()
        {
            for (auto const [index, global]: core::views::enumerate(module().globals))
                if (auto const result = _context.valueType(global.type.type).and_then([&] {
                        return checkConstant(global.init,
                                             global.type.type,
                                             visibleGlobals(_context.importedGlobalCount + index));
                    });
                    !result)
                    return moduleError(result.error());
            return {};
        }

        /// Checks a defined table: its type, and that its slots start with a value of its element
        /// type: its initializer's, or the null, which a non-null element type has none of. Tables come
        /// before the globals (valid.ml's check_module), so an initializer sees the imported globals only.
        [[nodiscard]] Check checkDefinedTable(binary::Table const& table)
        {
            auto const& element = table.type.element;
            return _context.valueType(element).and_then([&] { return checkTable(table.type); }).and_then([&] {
                if (table.init.empty())
                    return check(binary::isDefaultable(element), ValidationErrorCode::TypeMismatch);
                return checkConstant(table.init, element, visibleGlobals(_context.importedGlobalCount));
            });
        }

        [[nodiscard]] std::expected<void, ValidationError> checkTablesAndMemories()
        {
            for (auto const& table: module().tables)
                if (auto const result = checkDefinedTable(table); !result)
                    return moduleError(result.error());
            for (auto const& memory: module().memories)
                if (auto const result = checkMemory(memory); !result)
                    return moduleError(result.error());
            return {};
        }

        [[nodiscard]] Check checkElement(binary::ElementSegment const& segment)
        {
            if (auto const result = _context.valueType(segment.type); !result)
                return result;
            if (auto const* indices = std::get_if<std::vector<uint32_t>>(&segment.items))
            {
                // Each index stands for (ref.func index): a reference to the function's type.
                for (auto const index: *indices)
                    if (auto const result = _context.function(index).and_then([&] {
                            return check(_context.matches(_context.functionReference(index), segment.type),
                                         ValidationErrorCode::TypeMismatch);
                        });
                        !result)
                        return result;
            }
            else
            {
                for (auto const& item: std::get<std::vector<ConstExpr>>(segment.items))
                    if (auto const result = checkConstant(item, segment.type, everyGlobal()); !result)
                        return result;
            }
            if (segment.mode != SegmentMode::Active)
                return {};
            return _context.table(segment.table).and_then([&](TableType const* table) {
                return checkConstant(
                           segment.offset, binary::addressValueType(table->limits.addressType), everyGlobal())
                    .and_then([&] {
                        return check(_context.matches(segment.type, table->element),
                                     ValidationErrorCode::TypeMismatch);
                    });
            });
        }

        [[nodiscard]] std::expected<void, ValidationError> checkElements()
        {
            for (auto const& segment: module().elements)
                if (auto const result = checkElement(segment); !result)
                    return moduleError(result.error());
            return {};
        }

        [[nodiscard]] std::expected<void, ValidationError> checkData()
        {
            for (auto const& segment: module().data)
            {
                if (segment.mode != SegmentMode::Active)
                    continue;
                auto const result = _context.memory(segment.memory).and_then([&](MemoryType const* memory) {
                    return checkConstant(
                        segment.offset, binary::addressValueType(memory->limits.addressType), everyGlobal());
                });
                if (!result)
                    return moduleError(result.error());
            }
            return {};
        }

        [[nodiscard]] std::expected<void, ValidationError> checkBodies()
        {
            auto const importedFunctions = _context.functionTypes.size() - module().functions.size();
            _shape.functions.reserve(module().code.size());
            for (auto const [index, function]: core::views::enumerate(module().code))
            {
                auto const functionIndex = static_cast<uint32_t>(importedFunctions + index);
                auto const& type = _context.functionType(functionIndex);
                for (auto const& run: function.locals)
                    if (auto const result = _context.valueType(run.type); !result)
                        return std::unexpected { errorAt(result.error(), functionIndex, NoInstruction) };
                auto const body = Body { .instructions = function.body,
                                         .sideTables = function,
                                         .params = type.params,
                                         .localRuns = function.locals,
                                         .results = type.results,
                                         .globals = _context.globals };
                auto const shape = _bodies.validate(body);
                if (!shape)
                    return std::unexpected { errorAt(
                        shape.error().fault, functionIndex, shape.error().instruction) };
                _shape.functions.push_back(*shape);
            }
            return {};
        }

        /// Refuses a module, valid in full, that uses a memory or an instruction of a proposal the engine it
        /// is validated for does not run yet (Context::unrunnable): its first such memory, imported ones
        /// first, else its first such instruction. Running after every other check, it never hides why an
        /// invalid module is invalid.
        [[nodiscard]] std::expected<void, ValidationError> checkSupported() const
        {
            // The decoder admits no memory and no instruction of a proposal whose feature is off, and a
            // module is validated under the features it was decoded under (ValidatedModule::load): with no
            // unrunnable feature on, the search below finds nothing, and this only skips it.
            auto const unrunnable = _context.unrunnable;
            if (!_context.features.intersects(unrunnable))
                return {};
            if (auto const memory =
                    std::ranges::find_if(_context.memories,
                                         [unrunnable](MemoryType const& type) {
                                             return isUnrunnable(proposalOf(type), unrunnable);
                                         });
                memory != _context.memories.end())
                return moduleError(Fault { .code = ValidationErrorCode::UnsupportedProposal,
                                           .subject = static_cast<uint32_t>(*proposalOf(*memory)),
                                           .mismatch = std::nullopt,
                                           .disabled = std::nullopt });
            auto const importedFunctions = _context.functionTypes.size() - module().functions.size();
            for (auto const [index, function]: core::views::enumerate(module().code))
                for (auto const [position, instruction]: core::views::enumerate(function.body))
                    if (auto const proposal = binary::opcodeInfo(instruction.opcode).proposal;
                        isUnrunnable(proposal, unrunnable))
                        return std::unexpected { errorAt(
                            Fault { .code = ValidationErrorCode::UnsupportedProposal,
                                    .subject = static_cast<uint32_t>(*proposal),
                                    .mismatch = std::nullopt,
                                    .disabled = std::nullopt },
                            static_cast<uint32_t>(importedFunctions + index),
                            static_cast<uint32_t>(position)) };
            return {};
        }

        [[nodiscard]] std::expected<void, ValidationError> checkStart() const
        {
            if (!module().start)
                return {};
            auto const index = *module().start;
            return atModule(_context.function(index).and_then([&] {
                auto const& type = _context.functionType(index);
                return check(type.params.empty() && type.results.empty(), ValidationErrorCode::StartFunction);
            }));
        }

        [[nodiscard]] Check checkExportIndex(binary::Export const& entry) const
        {
            switch (entry.kind)
            {
                case ExternKind::Func: return _context.function(entry.index);
                case ExternKind::Table: return _context.table(entry.index).transform([](TableType const*) {});
                case ExternKind::Memory:
                    return _context.memory(entry.index).transform([](MemoryType const*) {});
                case ExternKind::Global:
                    return checkIndex(
                        entry.index, _context.globals.size(), ValidationErrorCode::UnknownGlobal);
                case ExternKind::Tag: break; // checked below the switch
            }
            return checkIndex(entry.index, _context.tagTypes.size(), ValidationErrorCode::UnknownTag);
        }

        /// The index of the first export, in declaration order, whose name an earlier one has.
        ///
        /// Found by sorting rather than hashing: export names are the module's to choose, so a hash
        /// set's worst case, every name in one bucket, would be theirs to pick too.
        /// @return Its index, or nullopt when every name is unique.
        [[nodiscard]] std::optional<std::size_t> firstDuplicateExport() const
        {
            auto const& exports = module().exports;
            if (exports.size() < 2)
                return std::nullopt;
            auto order = std::vector<std::size_t> {};
            order.reserve(exports.size());
            for (auto const index: std::views::iota(std::size_t { 0 }, exports.size()))
                order.push_back(index);
            // Stable, so that of equal names the earlier declaration sorts first.
            std::ranges::stable_sort(
                order, {}, [&](std::size_t index) -> std::string_view { return exports[index].name; });
            auto first = std::optional<std::size_t> {};
            for (auto const position: std::views::iota(std::size_t { 1 }, order.size()))
                if (exports[order[position]].name == exports[order[position - 1]].name)
                    first = std::min(first.value_or(order[position]), order[position]);
            return first;
        }

        [[nodiscard]] std::expected<void, ValidationError> checkExports() const
        {
            auto const duplicate = firstDuplicateExport();
            auto const& exports = module().exports;
            for (auto const index: std::views::iota(std::size_t { 0 }, exports.size()))
            {
                auto const result = checkExportIndex(exports[index]).and_then([&] {
                    return check(index != duplicate, ValidationErrorCode::DuplicateExportName);
                });
                if (!result)
                    return moduleError(result.error());
            }
            return {};
        }

        [[nodiscard]] std::expected<void, ValidationError> checkCounts() const
        {
            // WebAssembly 2.0 still allows one memory; reference types lifted the MVP's one table.
            return atModule(checkUnlessEnabled(_context.memories.size() <= 1,
                                               _context.features,
                                               Feature::MultiMemory,
                                               ValidationErrorCode::MultipleMemories)
                                .and_then([this] {
                                    return checkUnlessEnabled(_context.tables.size() <= 1,
                                                              _context.features,
                                                              Feature::ReferenceTypes,
                                                              ValidationErrorCode::MultipleTables);
                                }));
        }

        Context _context;
        BodyValidator _bodies;
        Function _constantSideTables; ///< Constant expressions hold no br_table or typed select.
        ModuleShape _shape;           ///< The frame shapes of the bodies validated so far.
    };

    /// validateModule, telling @p observer of its work when there is one.
    std::expected<ModuleShape, ValidationError> validateWatched(binary::Module const& module,
                                                                FeatureSet const& features,
                                                                binary::DecodeLimits const& limits,
                                                                IValidationObserver* observer,
                                                                BodyOrder order,
                                                                FeatureSet unrunnable)
    {
        // A set decodeModule accepted is closed; this keeps a validator called with another set honest.
        Require(features.checkPrerequisites().has_value());
        return ModuleValidator { module, features, unrunnable, limits, observer }.validate(order);
    }

} // namespace

IValidationObserver::~IValidationObserver() = default;

std::expected<ModuleShape, ValidationError> validateModule(binary::Module const& module,
                                                           FeatureSet const& features,
                                                           binary::DecodeLimits const& limits)
{
    return validateWatched(module, features, limits, nullptr, BodyOrder::InSectionOrder, UnrunnableProposals);
}

std::expected<ModuleShape, ValidationError> validateModule(binary::Module const& module,
                                                           FeatureSet const& features,
                                                           binary::DecodeLimits const& limits,
                                                           BodyOrder order,
                                                           FeatureSet unrunnable)
{
    Require(UnrunnableProposals.includes(unrunnable));
    return validateWatched(module, features, limits, nullptr, order, unrunnable);
}

std::expected<ModuleShape, ValidationError> validateModule(binary::Module const& module,
                                                           FeatureSet const& features,
                                                           binary::DecodeLimits const& limits,
                                                           IValidationObserver& observer)
{
    return validateWatched(
        module, features, limits, &observer, BodyOrder::InSectionOrder, UnrunnableProposals);
}

} // namespace isoline::validate
