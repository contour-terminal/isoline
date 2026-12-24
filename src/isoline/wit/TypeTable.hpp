// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <isoline/text/TextError.hpp>
#include <isoline/wit/Ast.hpp>

namespace isoline::wit
{

/// An index into a TypeTable.
using TypeId = uint32_t;
/// An index into Resolve's interfaces.
using InterfaceId = uint32_t;
/// An index into Resolve's worlds.
using WorldId = uint32_t;
/// An index into Resolve's functions.
using FunctionId = uint32_t;

/// What a resolved type is.
enum class TypeKind : uint8_t
{
    Bool,
    S8,
    U8,
    S16,
    U16,
    S32,
    U32,
    S64,
    U64,
    F32,
    F64,
    Char,
    String,
    List,         ///< children: the element; fixedLength for a fixed-length list.
    Option,       ///< children: the payload.
    Result,       ///< payloads: the ok type, then the error type, each absent or present.
    Tuple,        ///< children: the elements.
    Record,       ///< children: the field types; labels: the field names.
    Variant,      ///< labels: the case names; payloads: each case's payload, absent or present.
    Enum,         ///< labels: the cases.
    Flags,        ///< labels: the flags.
    Resource,     ///< functions: its constructor, methods and static functions.
    Own,          ///< children: the resource.
    Borrow,       ///< children: the resource.
    Future,       ///< payloads: the payload, absent or present.
    Stream,       ///< payloads: the element, absent or present.
    Map,          ///< children: the key, then the value.
    ErrorContext, ///< Nothing.
    Alias,        ///< children: the type named: a `type x = …`, or a type brought in by `use`.
};

/// The last TypeKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastTypeKind = TypeKind::Alias;

/// One resolved type. A named type (a definition, or a type a `use` brings into scope) has a name and
/// an owner; an anonymous one (`list<u8>`) has neither and is interned, so that one structure is one
/// TypeId.
struct Type
{
    TypeKind kind = TypeKind::Bool; ///< What it is.
    std::string name;               ///< Its name; empty for an anonymous type.
    std::optional<InterfaceId>
        owner;                    ///< The interface that names it; none for anonymous ones and world types.
    std::optional<WorldId> world; ///< The world that names it, for a world's own type.
    std::vector<TypeId> children; ///< Its element types, as TypeKind says.
    std::vector<std::string> labels;             ///< Its field, case or flag names, as TypeKind says.
    std::vector<std::optional<TypeId>> payloads; ///< Its optional element types, as TypeKind says.
    std::optional<uint32_t> fixedLength;         ///< A fixed-length list's length.
    std::vector<FunctionId> functions;           ///< A resource's functions, in declaration order.
    Gate gate;                                   ///< Its effective gate.
    std::string docs;                            ///< Its doc comments.
    text::SourcePosition position;               ///< Where it is defined; the start for an anonymous type.
};

/// The resolved types of a package graph: named types appended, anonymous types interned.
class TypeTable
{
  public:
    /// Adds a named type.
    /// @param type The type, with its name and owner.
    /// @return Its id.
    [[nodiscard]] TypeId add(Type type);

    /// The id of an anonymous type: an existing one of the same structure, or a new one.
    /// @param type The type, without a name or owner.
    /// @return Its id.
    [[nodiscard]] TypeId intern(Type type);

    /// The type an id names.
    [[nodiscard]] Type const& at(TypeId id) const { return _types.at(id); }

    /// The type an id names, to complete a named type after its slot was added.
    [[nodiscard]] Type& at(TypeId id) { return _types.at(id); }

    /// How many types the table holds.
    [[nodiscard]] std::size_t size() const noexcept { return _types.size(); }

  private:
    /// An anonymous type's structure: what interning compares.
    using Structure = std::
        tuple<TypeKind, std::vector<TypeId>, std::vector<std::optional<TypeId>>, std::optional<uint32_t>>;

    std::vector<Type> _types;               ///< Every type, by id.
    std::map<Structure, TypeId> _anonymous; ///< The anonymous types by structure.
};

} // namespace isoline::wit
