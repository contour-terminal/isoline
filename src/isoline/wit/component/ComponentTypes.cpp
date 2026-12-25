// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/component/ComponentTypes.hpp>

#include <array>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <isoline/meta/Check.hpp>

namespace isoline::wit::component
{

namespace
{

    namespace types = isoline::component::types;

    /// A WIT kind and the component value kind it is; Alias and Resource are not value kinds of their
    /// own (an alias is what it names, a resource named as a value an `own`).
    struct KindRow
    {
        TypeKind wit;          ///< The WIT kind.
        types::ValueKind kind; ///< The value kind.
    };

    constexpr auto KindRows = std::to_array<KindRow>({
        { .wit = TypeKind::Bool, .kind = types::ValueKind::Bool },
        { .wit = TypeKind::S8, .kind = types::ValueKind::S8 },
        { .wit = TypeKind::U8, .kind = types::ValueKind::U8 },
        { .wit = TypeKind::S16, .kind = types::ValueKind::S16 },
        { .wit = TypeKind::U16, .kind = types::ValueKind::U16 },
        { .wit = TypeKind::S32, .kind = types::ValueKind::S32 },
        { .wit = TypeKind::U32, .kind = types::ValueKind::U32 },
        { .wit = TypeKind::S64, .kind = types::ValueKind::S64 },
        { .wit = TypeKind::U64, .kind = types::ValueKind::U64 },
        { .wit = TypeKind::F32, .kind = types::ValueKind::F32 },
        { .wit = TypeKind::F64, .kind = types::ValueKind::F64 },
        { .wit = TypeKind::Char, .kind = types::ValueKind::Char },
        { .wit = TypeKind::String, .kind = types::ValueKind::String },
        { .wit = TypeKind::List, .kind = types::ValueKind::List },
        { .wit = TypeKind::Option, .kind = types::ValueKind::Option },
        { .wit = TypeKind::Result, .kind = types::ValueKind::Result },
        { .wit = TypeKind::Tuple, .kind = types::ValueKind::Tuple },
        { .wit = TypeKind::Record, .kind = types::ValueKind::Record },
        { .wit = TypeKind::Variant, .kind = types::ValueKind::Variant },
        { .wit = TypeKind::Enum, .kind = types::ValueKind::Enum },
        { .wit = TypeKind::Flags, .kind = types::ValueKind::Flags },
        { .wit = TypeKind::Resource, .kind = types::ValueKind::Own },
        { .wit = TypeKind::Own, .kind = types::ValueKind::Own },
        { .wit = TypeKind::Borrow, .kind = types::ValueKind::Borrow },
        { .wit = TypeKind::Future, .kind = types::ValueKind::Future },
        { .wit = TypeKind::Stream, .kind = types::ValueKind::Stream },
        { .wit = TypeKind::Map, .kind = types::ValueKind::Map },
        { .wit = TypeKind::ErrorContext, .kind = types::ValueKind::ErrorContext },
    });

    [[nodiscard]] WitError capError(types::TypeLimitError const& limit)
    {
        return WitError { .code = WitErrorCode::UnsupportedFeature,
                          .file = {},
                          .position = {},
                          .subject = "a type past the component limit " + std::to_string(limit.value) };
    }

    [[nodiscard]] bool isPrimitive(TypeKind kind) noexcept
    {
        return kind <= TypeKind::String;
    }

} // namespace

TypeId ComponentTypeBuilder::underlying(TypeId type) const
{
    auto steps = std::size_t { 0 };
    while (_resolve.typeAt(type).kind == TypeKind::Alias && steps++ < _resolve.typeCount())
        type = _resolve.typeAt(type).children.front();
    return type;
}

std::optional<WitResult<types::TypeId>> LinkerResourceBinding::handle(TypeId resource, types::ValueKind kind)
{
    auto const found = _resources.find(resource);
    if (found == _resources.end())
        return std::nullopt;
    auto made =
        kind == types::ValueKind::Borrow ? _linker.borrowType(found->second) : _linker.ownType(found->second);
    if (!made)
        return WitResult<types::TypeId> { std::unexpected {
            WitError { .code = WitErrorCode::UnsupportedFeature,
                       .file = {},
                       .position = {},
                       .subject = made.error().message() } } };
    return WitResult<types::TypeId> { *made };
}

ComponentTypeBuilder::ComponentTypeBuilder(Resolve const& resolve,
                                           types::TypeArena& arena,
                                           IResourceBinding* binding) noexcept:
    _resolve { resolve }, _arena { arena }, _binding { binding }
{
    ISOLINE_PRECONDITION(binding == nullptr || &binding->arena() == &arena);
}

WitResult<types::ResourceTypeId> ComponentTypeBuilder::resource(TypeId resource)
{
    auto const definition = underlying(resource);
    if (_resolve.typeAt(definition).kind != TypeKind::Resource)
        return std::unexpected { WitError { .code = WitErrorCode::TypeMismatch,
                                            .file = {},
                                            .position = _resolve.typeAt(resource).position,
                                            .subject =
                                                _resolve.typeAt(resource).name + " is not a resource" } };
    if (auto const found = _resources.find(definition); found != _resources.end())
        return found->second;
    // A bound resource is the one its handle types name: the binding's, never a minted one.
    if (_binding != nullptr)
        if (auto bound = _binding->handle(definition, types::ValueKind::Own))
        {
            if (!*bound)
                return std::unexpected { std::move(bound->error()) };
            auto const id = *_arena[**bound].resource;
            _resources.emplace(definition, id);
            return id;
        }
    auto minted = _arena.newResource(types::ResourceTypeInfo {});
    if (!minted)
        return std::unexpected { capError(minted.error()) };
    _resources.emplace(definition, *minted);
    return *minted;
}

WitResult<types::TypeId> ComponentTypeBuilder::handle(TypeId resource, types::ValueKind kind)
{
    auto minted = this->resource(resource);
    if (!minted)
        return std::unexpected { std::move(minted.error()) };
    if (_binding != nullptr)
        if (auto bound = _binding->handle(underlying(resource), kind))
            return std::move(*bound);
    auto handle = types::DefinedType {};
    handle.kind = kind;
    handle.resource = *minted;
    auto interned = _arena.intern(std::move(handle));
    if (!interned)
        return std::unexpected { capError(interned.error()) };
    return *interned;
}

WitResult<types::TypeId> ComponentTypeBuilder::build(TypeId id)
{
    auto const& type = _resolve.typeAt(id);
    auto const row = std::ranges::find(KindRows, type.kind, &KindRow::wit);
    if (isPrimitive(type.kind))
        return _arena.primitive(row->kind);
    auto defined = types::DefinedType {};
    defined.kind = row->kind;
    auto const child = [this](TypeId part) {
        return _types.at(underlying(part));
    };
    switch (type.kind)
    {
        case TypeKind::Resource:
        case TypeKind::Own:
        case TypeKind::Borrow:
            // A bound resource's handle is the binding's; an unbound one's is interned over a minted
            // resource.
            return handle(type.kind == TypeKind::Resource ? id : type.children.front(), row->kind);
        case TypeKind::Record:
            for (auto const part: type.children)
                defined.children.emplace_back(child(part));
            defined.labels.assign(type.labels.begin(), type.labels.end());
            break;
        case TypeKind::Variant:
            for (auto const& payload: type.payloads)
                defined.children.push_back(payload ? std::optional { child(*payload) } : std::nullopt);
            defined.labels.assign(type.labels.begin(), type.labels.end());
            break;
        case TypeKind::Enum:
        case TypeKind::Flags: defined.labels.assign(type.labels.begin(), type.labels.end()); break;
        case TypeKind::Result:
        case TypeKind::Future:
        case TypeKind::Stream:
            for (auto const& payload: type.payloads)
                defined.children.push_back(payload ? std::optional { child(*payload) } : std::nullopt);
            // A stream or future without a payload has no child at all (DefinedType).
            if (type.kind != TypeKind::Result && !type.payloads.front())
                defined.children.clear();
            break;
        case TypeKind::List:
        case TypeKind::Option:
        case TypeKind::Tuple:
        case TypeKind::Map:
        case TypeKind::ErrorContext:
        case TypeKind::Alias:
        case TypeKind::Bool:
        case TypeKind::S8:
        case TypeKind::U8:
        case TypeKind::S16:
        case TypeKind::U16:
        case TypeKind::S32:
        case TypeKind::U32:
        case TypeKind::S64:
        case TypeKind::U64:
        case TypeKind::F32:
        case TypeKind::F64:
        case TypeKind::Char:
        case TypeKind::String:
            for (auto const part: type.children)
                defined.children.emplace_back(child(part));
            break;
    }
    auto interned = _arena.intern(std::move(defined));
    if (!interned)
        return std::unexpected { capError(interned.error()) };
    return *interned;
}

WitResult<types::TypeId> ComponentTypeBuilder::type(TypeId root)
{
    // Post-order over the type's parts, aliases followed, each built once.
    auto stack = std::vector<std::pair<TypeId, std::size_t>> { { underlying(root), 0 } };
    while (!stack.empty())
    {
        auto& [id, next] = stack.back();
        if (_types.contains(id))
        {
            stack.pop_back();
            continue;
        }
        auto const& type = _resolve.typeAt(id);
        auto parts = std::vector<TypeId> {};
        if (type.kind != TypeKind::Own && type.kind != TypeKind::Borrow && type.kind != TypeKind::Resource)
        {
            parts = type.children;
            for (auto const& payload: type.payloads)
                if (payload)
                    parts.push_back(*payload);
        }
        if (next < parts.size())
        {
            auto const part = underlying(parts[next++]);
            if (!_types.contains(part))
                stack.emplace_back(part, 0);
            continue;
        }
        auto built = build(id);
        if (!built)
            return built;
        _types.emplace(id, *built);
        stack.pop_back();
    }
    // An alias's parts were followed, so its children are built under their own ids: record the alias.
    auto const result = _types.at(underlying(root));
    _types.emplace(root, result);
    return result;
}

WitResult<isoline::component::api::FunctionTypeSpec> ComponentTypeBuilder::function(FunctionId id)
{
    auto const& function = _resolve.functionAt(id);
    auto spec = isoline::component::api::FunctionTypeSpec {};
    spec.asyncness = function.asyncness == ast::Asyncness::Async
                         ? isoline::component::binary::Asyncness::Async
                         : isoline::component::binary::Asyncness::Sync;
    if (function.kind == ast::FunctionKind::Method)
    {
        auto self = handle(*function.resource, types::ValueKind::Borrow);
        if (!self)
            return std::unexpected { std::move(self.error()) };
        spec.params.emplace_back("self", *self);
    }
    for (auto const& [name, param]: function.params)
    {
        auto built = type(param);
        if (!built)
            return std::unexpected { std::move(built.error()) };
        spec.params.emplace_back(name, *built);
    }
    if (function.result)
    {
        auto built = type(*function.result);
        if (!built)
            return std::unexpected { std::move(built.error()) };
        spec.result = *built;
    }
    else if (function.kind == ast::FunctionKind::Constructor)
    {
        auto built = type(*function.resource);
        if (!built)
            return std::unexpected { std::move(built.error()) };
        spec.result = *built;
    }
    return spec;
}

} // namespace isoline::wit::component
