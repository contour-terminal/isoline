// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/translation/ExceptionTranslation.hpp>

#include <algorithm>
#include <cstddef>
#include <span>

#include <isoline/Features.hpp>
#include <isoline/binary/Opcode.hpp>

namespace isoline::compiler::translation
{

namespace
{
    /// Whether any of @p types holds an exnref.
    [[nodiscard]] bool anyException(std::span<binary::ValueType const> types) noexcept
    {
        return std::ranges::any_of(types, [](binary::ValueType const& type) {
            return exceptionReferenceOf(type) == ExceptionReference::Yes;
        });
    }

    /// Whether @p instruction of @p body is one of exception handling, or names an exnref in its immediates.
    [[nodiscard]] bool usesExceptions(binary::Function const& body, binary::Instruction const& instruction)
    {
        auto const& info = binary::opcodeInfo(instruction.opcode);
        if (info.required.has(Feature::ExceptionHandling))
            return true;
        switch (info.immediate)
        {
            case binary::ImmediateKind::BlockType:
                return instruction.blockKind == binary::BlockType::Kind::Value
                       && exceptionReferenceOf(instruction.type) == ExceptionReference::Yes;
            case binary::ImmediateKind::HeapType:
                return exceptionReferenceOf(instruction.type) == ExceptionReference::Yes;
            case binary::ImmediateKind::SelectTypes:
                return anyException(binary::selectTypesOf(body, instruction));
            default: return false;
        }
    }
} // namespace

ExceptionReference exceptionReferenceOf(binary::ValueType const& type) noexcept
{
    auto const isException = type.kind == binary::ValueKind::Ref
                             && (type.heap.kind == binary::AbstractHeapType::Exn
                                 || type.heap.kind == binary::AbstractHeapType::NoExn);
    return isException ? ExceptionReference::Yes : ExceptionReference::No;
}

RootReference rootReferenceOf(binary::ValueType const& type,
                              TracedReferences traced,
                              binary::Module const& module) noexcept
{
    if (type.kind != binary::ValueKind::Ref)
        return RootReference::No;
    auto const objects = traced == TracedReferences::ExceptionsAndObjects;
    switch (TracedHeapTable[static_cast<std::size_t>(type.heap.kind)].tracedBy)
    {
        case TracedBy::Never: return RootReference::No;
        case TracedBy::Exceptions: return RootReference::Yes;
        case TracedBy::Objects: return objects ? RootReference::Yes : RootReference::No;
        case TracedBy::Composite:
            // Validation holds a concrete heap to the type section; a function type's reference is a
            // function's, never traced.
            if (!objects || type.heap.typeIndex >= module.types.size())
                return RootReference::No;
            return binary::compositeKindOf(module.types[type.heap.typeIndex].composite)
                           == binary::CompositeKind::Func
                       ? RootReference::No
                       : RootReference::Yes;
    }
    return RootReference::No; // uncovered(traced-by-without-case)
}

ExceptionSites exceptionSitesOf(binary::Module const& module)
{
    auto const
        uses = !module.tags.empty() || std::ranges::any_of(module.types, [](binary::SubType const& type) {
            auto const* const function = binary::asFuncType(type);
            return function != nullptr && (anyException(function->params) || anyException(function->results));
        }) || std::ranges::any_of(module.imports, [](binary::Import const& import) {
            return import.kind == binary::ExternKind::Tag
                   || (import.kind == binary::ExternKind::Global
                       && exceptionReferenceOf(import.global.type) == ExceptionReference::Yes)
                   || (import.kind == binary::ExternKind::Table
                       && exceptionReferenceOf(import.table.element) == ExceptionReference::Yes);
        }) || std::ranges::any_of(module.globals, [](binary::Global const& global) {
            return exceptionReferenceOf(global.type.type) == ExceptionReference::Yes;
        }) || std::ranges::any_of(module.tables, [](binary::Table const& table) {
            return exceptionReferenceOf(table.type.element) == ExceptionReference::Yes;
        }) || std::ranges::any_of(module.code, [](binary::Function const& body) {
            return std::ranges::any_of(body.locals,
                                       [](binary::LocalRun const& run) {
                                           return exceptionReferenceOf(run.type) == ExceptionReference::Yes;
                                       })
                   || std::ranges::any_of(body.body, [&body](binary::Instruction const& instruction) {
                          return usesExceptions(body, instruction);
                      });
        });
    return uses ? ExceptionSites::AtEveryCall : ExceptionSites::None;
}

} // namespace isoline::compiler::translation
