// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/validate/CoreTypes.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/validate/TypeMatching.hpp>

namespace isoline::component::validate
{

namespace
{
    using isoline::binary::AbstractHeapType;

    /// One row of AbstractHeapWords: how an abstract heap is spelled in a reference type, nullable or
    /// not (AbstractHeapType::as_str, wasmparser 0.263.0 src/readers/core/types.rs:1653-1676).
    struct AbstractHeapWord
    {
        std::string_view nullable; ///< In `<word>ref`.
        std::string_view nonNull;  ///< In `(ref <word>)`.
    };

    /// Per isoline::binary::AbstractHeapType up to Concrete, in its order; Bot is never a declared type.
    constexpr auto AbstractHeapWords = std::to_array<AbstractHeapWord>({
        { .nullable = "func", .nonNull = "func" },
        { .nullable = "extern", .nonNull = "extern" },
        { .nullable = "exn", .nonNull = "exn" },
        { .nullable = "nullfunc", .nonNull = "nofunc" },
        { .nullable = "nullextern", .nonNull = "noextern" },
        { .nullable = "nullexn", .nonNull = "noexn" },
        { .nullable = "", .nonNull = "" },
        { .nullable = "any", .nonNull = "any" },
        { .nullable = "eq", .nonNull = "eq" },
        { .nullable = "i31", .nonNull = "i31" },
        { .nullable = "struct", .nonNull = "struct" },
        { .nullable = "array", .nonNull = "array" },
        { .nullable = "null", .nonNull = "none" },
    });

    static_assert(AbstractHeapWords.size() == static_cast<std::size_t>(AbstractHeapType::Concrete),
                  "one spelling per abstract heap type");

    /// The numeric types' spellings, by isoline::binary::ValueKind up to V128.
    constexpr auto NumberWords = std::to_array<std::string_view>({ "i32", "i64", "f32", "f64", "v128" });

    static_assert(NumberWords.size() == static_cast<std::size_t>(isoline::binary::ValueKind::Ref),
                  "one spelling per numeric value kind");

    void appendTypes(std::string& text,
                     std::string_view keyword,
                     std::vector<isoline::binary::ValueType> const& types)
    {
        if (types.empty())
            return;
        text += std::format(" ({}", keyword);
        for (auto const& type: types)
            text += " " + coreValueTypeText(type);
        text += ")";
    }
} // namespace

std::string coreValueTypeText(isoline::binary::ValueType const& type)
{
    if (type.kind != isoline::binary::ValueKind::Ref)
        return std::string { NumberWords[static_cast<std::size_t>(type.kind)] };
    auto const isNullable = type.nullable == isoline::binary::Nullable::Yes;
    if (type.heap.kind == AbstractHeapType::Concrete)
        return std::format("(ref {}{})", isNullable ? "null " : "", type.heap.typeIndex);
    auto const& word = AbstractHeapWords[static_cast<std::size_t>(type.heap.kind)];
    if (isNullable)
        return std::format("{}ref", word.nullable);
    return std::format("(ref {})", word.nonNull);
}

std::string coreFunctionTypeText(isoline::binary::FuncType const& type)
{
    auto text = std::string { "(func" };
    appendTypes(text, "param", type.params);
    appendTypes(text, "result", type.results);
    return text + ")";
}

uint32_t coreEntitySize(types::TypeArena const& arena, types::CoreEntityType const& type)
{
    if (type.kind != isoline::binary::ExternKind::Func && type.kind != isoline::binary::ExternKind::Tag)
        return 1;
    auto const& function = arena[types::CoreFunctionTypeId { .value = type.typeIndex }];
    return static_cast<uint32_t>(2 + function.params.size() + function.results.size());
}

namespace
{
    /// The core validator's error for an export of an index its kind's space does not hold, by ExternKind.
    constexpr auto UnknownIndexCodes = std::to_array<isoline::validate::ValidationErrorCode>({
        isoline::validate::ValidationErrorCode::UnknownFunction,
        isoline::validate::ValidationErrorCode::UnknownTable,
        isoline::validate::ValidationErrorCode::UnknownMemory,
        isoline::validate::ValidationErrorCode::UnknownGlobal,
        isoline::validate::ValidationErrorCode::UnknownTag,
    });
    static_assert(UnknownIndexCodes.size() == isoline::binary::ExternKindCount,
                  "UnknownIndexCodes holds one code per ExternKind, in its order");

    /// A module's types interned into an arena's canonical space, in section order, and the rewriting
    /// of a module's types into it: what both coreModuleTypeOf()s share.
    class ModuleTypeReader
    {
      public:
        ModuleTypeReader(types::TypeArena& arena, isoline::binary::TypeSection section): _arena { arena }
        {
            _scope.reserve(section.types.size());
            for (auto const& group: section.groups)
            {
                // A validated module names only its own group and the groups before it.
                auto const first = _arena.internGroup(isoline::binary::groupForm(
                    section.types, group, [this](uint32_t index) { return _scope[index].value; }));
                for (auto const position: std::views::iota(uint32_t { 0 }, group.count))
                    _scope.push_back(types::CoreFunctionTypeId { .value = first.value + position });
            }
        }

        /// @p value with a concrete reference to the section rewritten to the arena's canonical id.
        [[nodiscard]] isoline::binary::ValueType rewrite(isoline::binary::ValueType value) const
        {
            if (value.kind == isoline::binary::ValueKind::Ref
                && value.heap.kind == isoline::binary::AbstractHeapType::Concrete)
            {
                Require(value.heap.typeIndex < _scope.size()); // a validated module names its own types
                value.heap.typeIndex = _scope[value.heap.typeIndex].value;
            }
            return value;
        }

        /// @p entity, in the section's indices, in the arena's.
        [[nodiscard]] isoline::validate::CoreExternType canonical(
            isoline::validate::CoreExternType entity) const
        {
            using isoline::binary::ExternKind;
            if (entity.kind == ExternKind::Func || entity.kind == ExternKind::Tag)
            {
                Require(entity.typeIndex < _scope.size());
                entity.typeIndex = _scope[entity.typeIndex].value;
            }
            entity.table.element = rewrite(entity.table.element);
            entity.global.type = rewrite(entity.global.type);
            return entity;
        }

        /// @p info with its measure: depth 1 and the module's type size.
        [[nodiscard]] types::CoreModuleTypeInfo measured(types::CoreModuleTypeInfo info) const
        {
            auto size = uint64_t { 1 };
            for (auto const& import: info.imports)
                size += coreEntitySize(_arena, import.type);
            for (auto const& entry: info.exports)
                size += coreEntitySize(_arena, entry.type);
            info.measure = types::TypeMeasure {
                .depth = 1, .effectiveSize = static_cast<uint32_t>(std::min<uint64_t>(size, UINT32_MAX))
            };
            return info;
        }

      private:
        types::TypeArena& _arena;
        std::vector<types::CoreFunctionTypeId> _scope {};
    };

    /// The extern type an api description names, in its module's section indices.
    [[nodiscard]] isoline::validate::CoreExternType externTypeOf(
        isoline::api::ExternType const& type, std::span<isoline::binary::SubType const> section)
    {
        using isoline::binary::ExternKind;
        using isoline::validate::CoreExternType;
        // A description's function type lies inside one SubType of the section: the last one that does not
        // start after it, found in O(log n) as the section is an array.
        auto const indexOf = [&](isoline::binary::FuncType const* function) {
            auto const after =
                std::ranges::partition_point(section, [function](isoline::binary::SubType const& entry) {
                    return !std::less<void const*> {}(static_cast<void const*>(function),
                                                      static_cast<void const*>(&entry));
                });
            Require(after != section.begin());
            auto const index = static_cast<uint32_t>(after - section.begin() - 1);
            Require(isoline::binary::asFuncType(section[index])
                    == function); // it points into its module's section
            return index;
        };
        return std::visit(
            core::Overloaded {
                [&](isoline::binary::FuncType const* function) {
                    return CoreExternType { .kind = ExternKind::Func, .typeIndex = indexOf(function) };
                },
                [](isoline::binary::TableType const* table) {
                    return CoreExternType { .kind = ExternKind::Table, .table = *table };
                },
                [](isoline::binary::MemoryType const* memory) {
                    return CoreExternType { .kind = ExternKind::Memory, .memory = *memory };
                },
                [](isoline::binary::GlobalType const* global) {
                    return CoreExternType { .kind = ExternKind::Global, .global = *global };
                },
                [&](isoline::api::TagType const& tag) {
                    return CoreExternType { .kind = ExternKind::Tag, .typeIndex = indexOf(tag.type) };
                },
            },
            type);
    }
} // namespace

std::expected<types::CoreModuleTypeInfo, isoline::validate::ValidationError> coreModuleTypeOf(
    types::TypeArena& arena, isoline::binary::Module const& module)
{
    using isoline::binary::ExternKind;
    using isoline::validate::CoreExternType;
    auto const reader = ModuleTypeReader {
        arena, isoline::binary::TypeSection { .types = module.types, .groups = module.recursionGroups }
    };
    auto info = types::CoreModuleTypeInfo {};
    info.imports.reserve(module.imports.size());
    // Each index space, by kind: the imports of its kind first, then the module's own definitions.
    auto spaces = std::array<std::vector<CoreExternType>, isoline::binary::ExternKindCount> {};
    auto const spaceOf = [&](ExternKind kind) -> std::vector<CoreExternType>& {
        return spaces[static_cast<std::size_t>(kind)];
    };
    for (auto const& import: module.imports)
    {
        auto const entity = isoline::validate::externTypeOf(import);
        info.imports.push_back(
            types::CoreImportType { .module = std::string { isoline::binary::importModuleOf(module, import) },
                                    .name = import.name,
                                    .type = reader.canonical(entity) });
        spaceOf(import.kind).push_back(entity);
    }
    for (auto const typeIndex: module.functions)
        spaceOf(ExternKind::Func)
            .push_back(CoreExternType { .kind = ExternKind::Func, .typeIndex = typeIndex });
    for (auto const& table: module.tables)
        spaceOf(ExternKind::Table)
            .push_back(CoreExternType { .kind = ExternKind::Table, .table = table.type });
    for (auto const& memory: module.memories)
        spaceOf(ExternKind::Memory)
            .push_back(CoreExternType { .kind = ExternKind::Memory, .memory = memory });
    for (auto const& global: module.globals)
        spaceOf(ExternKind::Global)
            .push_back(CoreExternType { .kind = ExternKind::Global, .global = global.type });
    for (auto const& tag: module.tags)
        spaceOf(ExternKind::Tag)
            .push_back(CoreExternType { .kind = ExternKind::Tag, .typeIndex = tag.typeIndex });
    info.exports.reserve(module.exports.size());
    for (auto const& entry: module.exports)
    {
        auto const& space = spaceOf(entry.kind);
        if (entry.index >= space.size())
            return std::unexpected { isoline::validate::ValidationError {
                UnknownIndexCodes[static_cast<std::size_t>(entry.kind)],
                isoline::validate::NoFunction,
                isoline::validate::NoInstruction,
                entry.index } };
        info.exports.push_back(
            types::CoreExportType { .name = entry.name, .type = reader.canonical(space[entry.index]) });
    }
    return reader.measured(std::move(info));
}

types::CoreModuleTypeInfo coreModuleTypeOf(types::TypeArena& arena, isoline::api::Module const& module)
{
    auto const section = module.types();
    auto const reader = ModuleTypeReader {
        arena, isoline::binary::TypeSection { .types = section, .groups = module.recursionGroups() }
    };
    auto info = types::CoreModuleTypeInfo {};
    info.imports.reserve(module.imports().size());
    for (auto const& import: module.imports())
        info.imports.push_back(
            types::CoreImportType { .module = std::string { import.module },
                                    .name = std::string { import.name },
                                    .type = reader.canonical(externTypeOf(import.type, section)) });
    info.exports.reserve(module.exports().size());
    for (auto const& entry: module.exports())
        info.exports.push_back(
            types::CoreExportType { .name = std::string { entry.name },
                                    .type = reader.canonical(externTypeOf(entry.type, section)) });
    return reader.measured(std::move(info));
}

isoline::binary::CompositeKind ArenaTypeContext::compositeKind(uint32_t index) const noexcept
{
    auto const types = _arena->coreTypeSection().types;
    ISOLINE_PRECONDITION(index < types.size());
    return isoline::binary::compositeKindOf(types[index].composite);
}

bool ArenaTypeContext::isConcreteSubtype(uint32_t sub, uint32_t super) const noexcept
{
    auto const types = _arena->coreTypeSection().types;
    ISOLINE_PRECONDITION(sub < types.size() && super < types.size());
    // The type itself, then its supertypes; each lies before the one naming it, so the walk ends.
    for (auto current = std::optional<uint32_t> { sub }; current; current = types[*current].supertype)
    {
        auto const index = *current;
        if (index == super)
            return true;
        auto const& supertype = types[index].supertype;
        ISOLINE_PRECONDITION(!supertype || *supertype < index);
    }
    return false;
}

std::expected<void, CoreMismatch> matchCoreEntity(types::TypeArena const& subArena,
                                                  types::CoreEntityType const& sub,
                                                  types::TypeArena const& superArena,
                                                  types::CoreEntityType const& required,
                                                  CoreTypeSpace const& space)
{
    using isoline::binary::ExternKind;
    auto const& context = space.context;
    auto const shifted = [](isoline::binary::ValueType type, uint32_t offset) {
        if (isoline::binary::isConcreteRef(type))
            type.heap.typeIndex += offset;
        return type;
    };
    if (sub.kind != required.kind)
        return std::unexpected { coreMismatch(
            CoreMismatchCode::KindMismatch, coreKindWord(required.kind), coreKindWord(sub.kind)) };
    static_assert(isoline::binary::ExternKindCount == 5, "a new core extern kind needs its rule here");
    switch (sub.kind)
    {
        case ExternKind::Func:
        case ExternKind::Tag: {
            auto const provided = space.subOffset + sub.typeIndex;
            auto const expected = space.superOffset + required.typeIndex;
            // A tag matches both ways: an exception's payload is read by the tag's type.
            if (!context.isConcreteSubtype(provided, expected)
                || (sub.kind == ExternKind::Tag && !context.isConcreteSubtype(expected, provided)))
                return std::unexpected { coreMismatch(
                    CoreMismatchCode::FunctionType,
                    coreFunctionTypeText(
                        superArena[types::CoreFunctionTypeId { .value = required.typeIndex }]),
                    coreFunctionTypeText(subArena[types::CoreFunctionTypeId { .value = sub.typeIndex }])) };
            return {};
        }
        case ExternKind::Table:
            if (!isoline::validate::isEquivalent(shifted(sub.table.element, space.subOffset),
                                                 shifted(required.table.element, space.superOffset),
                                                 context))
                return std::unexpected { coreMismatch(CoreMismatchCode::TableElementType,
                                                      coreValueTypeText(required.table.element),
                                                      coreValueTypeText(sub.table.element)) };
            if (sub.table.limits.addressType != required.table.limits.addressType)
                return std::unexpected { coreMismatch(CoreMismatchCode::TableIndexType) };
            if (!isoline::validate::limitsMatch(sub.table.limits, required.table.limits))
                return std::unexpected { coreMismatch(CoreMismatchCode::TableLimits) };
            return {};
        case ExternKind::Memory:
            // SubtypeCx::memory_type (component_types.rs:4130-4155): the shared flag first.
            if (sub.memory.sharing != required.memory.sharing)
                return std::unexpected { coreMismatch(CoreMismatchCode::MemoryShared) };
            if (sub.memory.limits.addressType != required.memory.limits.addressType)
                return std::unexpected { coreMismatch(CoreMismatchCode::MemoryIndexType) };
            if (sub.memory.pageSizeLog2 != required.memory.pageSizeLog2)
                return std::unexpected { coreMismatch(CoreMismatchCode::MemoryPageSize) };
            if (!isoline::validate::limitsMatch(sub.memory.limits, required.memory.limits))
                return std::unexpected { coreMismatch(CoreMismatchCode::MemoryLimits) };
            return {};
        case ExternKind::Global: break; // matched below the switch
    }
    if (sub.global.mutability != required.global.mutability)
        return std::unexpected { coreMismatch(CoreMismatchCode::GlobalMutability) };
    if (!isoline::validate::globalTypeMatches(
            isoline::binary::GlobalType { .type = shifted(sub.global.type, space.subOffset),
                                          .mutability = sub.global.mutability },
            isoline::binary::GlobalType { .type = shifted(required.global.type, space.superOffset),
                                          .mutability = required.global.mutability },
            context))
        return std::unexpected { coreMismatch(CoreMismatchCode::GlobalType,
                                              coreValueTypeText(required.global.type),
                                              coreValueTypeText(sub.global.type)) };
    return {};
}

} // namespace isoline::component::validate
