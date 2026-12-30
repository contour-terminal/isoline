// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/FeatureSupport.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::compiler
{

namespace
{
    using binary::AbstractHeapType;
    using binary::ValueKind;

    /// Which heaps a TypeFeatureRow matches.
    enum class HeapMatch : uint8_t
    {
        AnyHeap,  ///< Every type of the row's kind.
        ThisHeap, ///< A reference into the row's heap only.
    };

    /// A form of value type that needs a feature: what checkValueType() refuses when that feature is
    /// deferred, and checkModule() when its target does not lower it.
    struct TypeFeatureRow
    {
        ValueKind kind;        ///< The type's kind.
        HeapMatch match;       ///< Whether the heap matters.
        AbstractHeapType heap; ///< The heap it must point into, for ThisHeap.
        Feature feature;       ///< The feature such a type needs.
    };

    /// Every form of value type that needs a feature, in the order checkValueType() tries them.
    constexpr auto TypeFeatureTable = std::to_array<TypeFeatureRow>({
        { .kind = ValueKind::V128,
          .match = HeapMatch::AnyHeap,
          .heap = AbstractHeapType::Func,
          .feature = Feature::Simd },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::Concrete,
          .feature = Feature::TypedFunctionReferences },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::Exn,
          .feature = Feature::ExceptionHandling },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::NoExn,
          .feature = Feature::ExceptionHandling },
        // The heaps of GC's any hierarchy, which P20b compiles: a reference into one is a GC reference.
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::Any,
          .feature = Feature::GarbageCollection },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::Eq,
          .feature = Feature::GarbageCollection },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::I31,
          .feature = Feature::GarbageCollection },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::Struct,
          .feature = Feature::GarbageCollection },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::Array,
          .feature = Feature::GarbageCollection },
        { .kind = ValueKind::Ref,
          .match = HeapMatch::ThisHeap,
          .heap = AbstractHeapType::None,
          .feature = Feature::GarbageCollection },
    });

    /// A module position that needs a feature by being there at all, whatever types it names.
    enum class Position : uint8_t
    {
        Tag,          ///< A tag, defined or imported.
        SharedMemory, ///< A shared memory, defined or imported: the code reaches it only through its view.
    };

    /// The last Position enumerator, for checking PositionFeatureTable's size.
    constexpr auto LastPosition = Position::SharedMemory;

    /// A position that needs a feature: what ModuleCheck refuses when that feature is not admitted.
    struct PositionFeatureRow
    {
        Position position; ///< The position; equal to the row's index.
        Feature feature;   ///< The feature a module holding it needs.
    };

    /// Every position that needs a feature, in Position order.
    constexpr auto PositionFeatureTable = std::to_array<PositionFeatureRow>({
        { .position = Position::Tag, .feature = Feature::ExceptionHandling },
        { .position = Position::SharedMemory, .feature = Feature::Threads },
    });

    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: PositionFeatureTable)
                if (static_cast<std::size_t>(row.position) != index++)
                    return false;
            return index == static_cast<std::size_t>(LastPosition) + 1;
        }(),
        "PositionFeatureTable must hold one row per Position, at the index of its enumerator");

    /// The refusal of a use of @p feature.
    [[nodiscard]] std::unexpected<CompileError> unsupported(Feature feature,
                                                            std::optional<uint32_t> function) noexcept
    {
        return std::unexpected { CompileError {
            .code = CompileErrorCode::UnsupportedFeature, .feature = feature, .function = function } };
    }

    /// Checks @p opcode, in a body or, with no function, in a constant expression: refused unless every
    /// feature it needs is in @p admitted.
    [[nodiscard]] std::expected<void, CompileError> checkOpcodeIn(binary::Opcode opcode,
                                                                  std::optional<uint32_t> function,
                                                                  FeatureSet admitted) noexcept
    {
        auto const required = binary::opcodeInfo(opcode).required;
        // What every admitted instruction takes: one test, not a walk of CompilerFeatureTable.
        if (admitted.includes(required))
            return {};
        auto const refused = std::ranges::find_if(CompilerFeatureTable, [&](CompilerFeatureRow const& row) {
            return !admitted.has(row.feature) && required.has(row.feature);
        });
        ISOLINE_INVARIANT(refused != CompilerFeatureTable.end()); // the table has a row per Feature
        return unsupported(refused->feature, function);
    }

    /// Checks @p type: refused when a TypeFeatureTable row matches it whose feature is not in @p admitted.
    [[nodiscard]] std::expected<void, CompileError> checkValueTypeIn(binary::ValueType const& type,
                                                                     std::optional<uint32_t> function,
                                                                     FeatureSet admitted) noexcept
    {
        for (auto const& row: TypeFeatureTable)
        {
            auto const matches =
                type.kind == row.kind && (row.match == HeapMatch::AnyHeap || type.heap.kind == row.heap);
            if (matches && !admitted.has(row.feature))
                return unsupported(row.feature, function);
        }
        return {};
    }

    /// Applies @p check to each element of @p range, in order, up to the first refusal.
    /// @return Nothing; or that refusal.
    template <typename Range, typename Check>
    [[nodiscard]] std::expected<void, CompileError> each(Range const& range, Check const& check) noexcept
    {
        for (auto const& element: range)
            if (auto checked = check(element); !checked)
                return checked;
        return {};
    }

    /// checkModuleWithin()'s walk: every position of a module, each checked against one set of admitted
    /// features.
    class ModuleCheck
    {
      public:
        /// A walk admitting @p admitted.
        /// @param admitted The features whose modules compile.
        explicit ModuleCheck(FeatureSet admitted) noexcept: _admitted { admitted } {}

        /// Checks @p decoded: its types, imports, memories, tables, tags, globals, element and data segments,
        /// then its bodies.
        [[nodiscard]] std::expected<void, CompileError> run(binary::Module const& decoded) const
        {
            auto function = uint32_t { 0 };
            return each(decoded.types, [this](binary::SubType const& type) { return checkSubType(type); })
                .and_then([&] {
                    return each(decoded.imports,
                                [this](binary::Import const& import) { return checkImport(import); });
                })
                .and_then([&] {
                    return each(decoded.memories,
                                [this](binary::MemoryType const& type) { return checkMemoryType(type); });
                })
                .and_then([&] {
                    return each(decoded.tables, [this](binary::Table const& table) {
                        return checkTyped(table.type.element, table.init);
                    });
                })
                .and_then([&] { return checkTags(decoded); })
                .and_then([&] {
                    return each(decoded.globals, [this](binary::Global const& global) {
                        return checkTyped(global.type.type, global.init);
                    });
                })
                .and_then([&] {
                    return each(decoded.elements, [this](binary::ElementSegment const& segment) {
                        return checkElementSegment(segment);
                    });
                })
                .and_then([&] {
                    return each(decoded.data, [this](binary::DataSegment const& segment) {
                        return checkExpression(segment.offset);
                    });
                })
                .and_then([&] {
                    return each(decoded.code,
                                [&](binary::Function const& code) { return checkBody(code, function++); });
                });
        }

      private:
        /// Checks a use of @p position: refused when the feature its row names is not admitted.
        [[nodiscard]] std::expected<void, CompileError> checkPosition(Position position) const noexcept
        {
            auto const feature = PositionFeatureTable[static_cast<std::size_t>(position)].feature;
            if (!_admitted.has(feature))
                return unsupported(feature, std::nullopt);
            return {};
        }

        /// Checks @p type.
        [[nodiscard]] std::expected<void, CompileError> checkType(
            binary::ValueType const& type, std::optional<uint32_t> function) const noexcept
        {
            return checkValueTypeIn(type, function, _admitted);
        }

        /// Checks the value types of a struct's fields or an array's element (a packed one needs nothing).
        [[nodiscard]] std::expected<void, CompileError> checkStorageTypes(
            binary::SubType const& type) const noexcept
        {
            auto const checkField =
                [this](binary::FieldType const& field) -> std::expected<void, CompileError> {
                if (field.storage.packed != binary::PackedType::None)
                    return {};
                return checkType(field.storage.value, std::nullopt);
            };
            if (auto const* structType = std::get_if<binary::StructType>(&type.composite))
                return each(structType->fields, checkField);
            return checkField(std::get<binary::ArrayType>(type.composite).element);
        }

        /// Checks @p types, in order.
        [[nodiscard]] std::expected<void, CompileError> checkTypes(
            std::span<binary::ValueType const> types, std::optional<uint32_t> function) const noexcept
        {
            return each(
                types, [this, function](binary::ValueType const& type) { return checkType(type, function); });
        }

        /// Checks the value types @p instruction's immediates name: a block type of the value form, a typed
        /// select's types, ref.null's heap. A block type of the type-index form names a function type, which
        /// the walk checks with the type section.
        [[nodiscard]] std::expected<void, CompileError> checkImmediateTypes(
            binary::Instruction const& instruction,
            binary::Function const* body,
            std::optional<uint32_t> function) const noexcept
        {
            switch (binary::opcodeInfo(instruction.opcode).immediate)
            {
                case binary::ImmediateKind::BlockType:
                case binary::ImmediateKind::TryTable:
                    if (instruction.blockKind == binary::BlockType::Kind::Value)
                        return checkType(instruction.type, function);
                    return {};
                case binary::ImmediateKind::HeapType: return checkType(instruction.type, function);
                case binary::ImmediateKind::SelectTypes:
                    ISOLINE_INVARIANT(body != nullptr);
                    return checkTypes(binary::selectTypesOf(*body, instruction), function);
                default: return {};
            }
        }

        /// Checks one instruction: its opcode, then the value types its immediates name.
        /// @param instruction The instruction.
        /// @param body The function it is in, whose side tables hold a typed select's types; none for a
        ///             constant expression, which has no typed select.
        /// @param function The function's code index; none for a constant expression.
        [[nodiscard]] std::expected<void, CompileError> checkInstruction(
            binary::Instruction const& instruction,
            binary::Function const* body,
            std::optional<uint32_t> function) const noexcept
        {
            return checkOpcodeIn(instruction.opcode, function, _admitted).and_then([&] {
                return checkImmediateTypes(instruction, body, function);
            });
        }

        /// Checks every instruction of @p constant, a constant expression.
        [[nodiscard]] std::expected<void, CompileError> checkExpression(
            binary::ConstExpr const& constant) const noexcept
        {
            return each(constant, [this](binary::Instruction const& next) {
                return checkInstruction(next, nullptr, std::nullopt);
            });
        }

        /// Checks a definition's type, then its constant expression.
        [[nodiscard]] std::expected<void, CompileError> checkTyped(
            binary::ValueType const& type, binary::ConstExpr const& constant) const noexcept
        {
            return checkType(type, std::nullopt).and_then([&] { return checkExpression(constant); });
        }

        /// Checks a function type of the type section, which every function, import, tag and block of the
        /// type-index form names.
        [[nodiscard]] std::expected<void, CompileError> checkFunctionType(
            binary::FuncType const& type) const noexcept
        {
            return checkTypes(type.params, std::nullopt).and_then([&] {
                return checkTypes(type.results, std::nullopt);
            });
        }

        /// Checks a type of the type section: a final function type as its value types allow; a struct or an
        /// array type, or a function type open to subtypes (whose call_indirect takes the subtype check),
        /// needs garbage collection, which a target lowers once its admitted features hold it (P20b: x86-64's
        /// by Task 23, offered by Task 26). A final function type never declares a supertype here: the
        /// supertype comes earlier and is open, so it is refused first.
        [[nodiscard]] std::expected<void, CompileError> checkSubType(
            binary::SubType const& type) const noexcept
        {
            auto const* const function = binary::asFuncType(type);
            if ((function == nullptr || type.finality != binary::Finality::Final)
                && !_admitted.has(Feature::GarbageCollection))
                return unsupported(Feature::GarbageCollection, std::nullopt);
            if (function == nullptr)
                return checkStorageTypes(type);
            return checkFunctionType(*function);
        }

        /// Checks a memory's type: a shared one needs threads.
        [[nodiscard]] std::expected<void, CompileError> checkMemoryType(
            binary::MemoryType const& type) const noexcept
        {
            if (type.sharing == binary::Sharing::Shared)
                return checkPosition(Position::SharedMemory);
            return {};
        }

        /// Checks an import's own type positions: a table's element, a global's type; a tag is its
        /// position's row. A function's type is the type section's.
        [[nodiscard]] std::expected<void, CompileError> checkImport(
            binary::Import const& import) const noexcept
        {
            switch (import.kind)
            {
                case binary::ExternKind::Table: return checkType(import.table.element, std::nullopt);
                case binary::ExternKind::Global: return checkType(import.global.type, std::nullopt);
                case binary::ExternKind::Tag: return checkPosition(Position::Tag);
                case binary::ExternKind::Memory: return checkMemoryType(import.memory);
                case binary::ExternKind::Func: return {};
            }
            // Every ExternKind is a case above.
            core::unreachable(); // uncovered(extern-kind-without-case)
        } // uncovered(extern-kind-without-case)

        /// Checks an element segment: its type, its offset, and its items when they are expressions.
        [[nodiscard]] std::expected<void, CompileError> checkElementSegment(
            binary::ElementSegment const& segment) const noexcept
        {
            auto const* items = std::get_if<std::vector<binary::ConstExpr>>(&segment.items);
            return checkTyped(segment.type, segment.offset).and_then([&] {
                return items != nullptr
                           ? each(*items,
                                  [this](binary::ConstExpr const& item) { return checkExpression(item); })
                           : std::expected<void, CompileError> {};
            });
        }

        /// Checks the tags: any is refused by its position's row.
        [[nodiscard]] std::expected<void, CompileError> checkTags(
            binary::Module const& decoded) const noexcept
        {
            if (decoded.tags.empty())
                return {};
            return checkPosition(Position::Tag);
        }

        /// Checks one body: its locals, then each instruction, dead code included.
        [[nodiscard]] std::expected<void, CompileError> checkBody(binary::Function const& code,
                                                                  uint32_t function) const noexcept
        {
            return each(code.locals,
                        [this, function](binary::LocalRun const& run) {
                            return checkType(run.type, function);
                        })
                .and_then([&] {
                    return each(code.body, [&](binary::Instruction const& next) {
                        return checkInstruction(next, &code, function);
                    });
                });
        }

        FeatureSet _admitted; ///< The features whose modules compile.
    };
} // namespace

std::expected<void, CompileError> checkOpcode(binary::Opcode opcode, uint32_t function) noexcept
{
    return checkOpcodeIn(opcode, function, translatedFeatures());
}

std::expected<void, CompileError> checkOpcodeWithin(binary::Opcode opcode,
                                                    uint32_t function,
                                                    FeatureSet lowered) noexcept
{
    return checkOpcodeIn(opcode, function, lowered);
}

std::expected<void, CompileError> checkValueType(binary::ValueType const& type,
                                                 std::optional<uint32_t> function) noexcept
{
    return checkValueTypeIn(type, function, translatedFeatures());
}

std::expected<void, CompileError> checkValueTypeWithin(binary::ValueType const& type,
                                                       std::optional<uint32_t> function,
                                                       FeatureSet lowered) noexcept
{
    return checkValueTypeIn(type, function, lowered);
}

std::expected<void, CompileError> checkValuesLowered(intermediate::Function const& function,
                                                     FeatureSet lowered,
                                                     uint32_t codeIndex) noexcept
{
    if (lowered.has(Feature::Simd))
        return {};
    auto const values = std::views::iota(uint32_t { 0 }, function.valueCount());
    if (std::ranges::none_of(values, [&](uint32_t value) {
            return function.typeOf(intermediate::ValueId { value }) == intermediate::Type::V128;
        }))
        return {};
    return std::unexpected { CompileError {
        .code = CompileErrorCode::UnsupportedFeature, .feature = Feature::Simd, .function = codeIndex } };
}

machine::WideValues wideValuesOf(validate::ValidatedModule const& module)
{
    auto const isWide = [](binary::ValueType const& type) {
        return type.kind == binary::ValueKind::V128;
    };
    auto const anyWide = [&](std::span<binary::ValueType const> types) {
        return std::ranges::any_of(types, isWide);
    };
    auto const wideInstruction = [&](binary::Function const& body, binary::Instruction const& instruction) {
        auto const required = binary::opcodeInfo(instruction.opcode).required;
        if (required.has(Feature::Simd) || required.has(Feature::RelaxedSimd))
            return true;
        switch (binary::opcodeInfo(instruction.opcode).immediate)
        {
            case binary::ImmediateKind::BlockType:
            case binary::ImmediateKind::TryTable:
                return instruction.blockKind == binary::BlockType::Kind::Value && isWide(instruction.type);
            case binary::ImmediateKind::SelectTypes: return anyWide(binary::selectTypesOf(body, instruction));
            default: return false;
        }
    };
    auto const& decoded = module.module();
    auto const wide =
        std::ranges::any_of(decoded.types,
                            [&](binary::SubType const& type) {
                                auto const* const function = binary::asFuncType(type);
                                return function != nullptr
                                       && (anyWide(function->params) || anyWide(function->results));
                            })
        || std::ranges::any_of(decoded.imports,
                               [&](binary::Import const& import) {
                                   return import.kind == binary::ExternKind::Global
                                          && isWide(import.global.type);
                               })
        || std::ranges::any_of(decoded.globals,
                               [&](binary::Global const& global) { return isWide(global.type.type); })
        || std::ranges::any_of(decoded.code, [&](binary::Function const& body) {
               return std::ranges::any_of(body.locals,
                                          [&](binary::LocalRun const& run) { return isWide(run.type); })
                      || std::ranges::any_of(body.body, [&](binary::Instruction const& instruction) {
                             return wideInstruction(body, instruction);
                         });
           });
    return wide ? machine::WideValues::Yes : machine::WideValues::No;
}

std::expected<void, CompileError> checkModule(validate::ValidatedModule const& module,
                                              machine::Architecture target)
{
    return checkModuleWithin(module, moduleFeatures(target));
}

std::expected<void, CompileError> checkModuleWithin(validate::ValidatedModule const& module,
                                                    FeatureSet admitted)
{
    return ModuleCheck { admitted }.run(module.module());
}

} // namespace isoline::compiler
