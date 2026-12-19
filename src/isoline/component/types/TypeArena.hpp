// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/validate/TypeMatching.hpp>

namespace isoline::component::types
{

/// A value type interned in a TypeArena: an index of its value types.
struct TypeId
{
    uint32_t value = 0; ///< The index.

    /// Ids compare by their index.
    auto operator<=>(TypeId const&) const = default;
};

/// The identity of one TypeArena, unique in the process: what Values are tagged with (D9), so that a
/// TypeId is never read in an arena it does not belong to.
struct TypeArenaId
{
    uint64_t value = 0; ///< The identity.

    /// Ids compare by their value.
    auto operator<=>(TypeArenaId const&) const = default;
};

/// A resource type: nominal, so each definition (and each `(sub resource)` import or export) mints a
/// fresh one, never equal to another however alike their representations are.
struct ResourceTypeId
{
    uint32_t value = 0; ///< The index of its ResourceTypeInfo in the arena.

    /// Ids compare by their index.
    auto operator<=>(ResourceTypeId const&) const = default;
};

/// A function type held by a TypeArena.
struct FunctionTypeId
{
    uint32_t value = 0; ///< The index.

    /// Ids compare by their index.
    auto operator<=>(FunctionTypeId const&) const = default;
};

/// A component type held by a TypeArena.
struct ComponentTypeId
{
    uint32_t value = 0; ///< The index.

    /// Ids compare by their index.
    auto operator<=>(ComponentTypeId const&) const = default;
};

/// An instance type held by a TypeArena.
struct InstanceTypeId
{
    uint32_t value = 0; ///< The index.

    /// Ids compare by their index.
    auto operator<=>(InstanceTypeId const&) const = default;
};

/// What a value type is: a primitive, in binary::PrimitiveValueType's order, then every compound
/// `defvaltype` of Binary.md.
enum class ValueKind : uint8_t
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
    ErrorContext,
    List,
    FixedList,
    Record,
    Tuple,
    Variant,
    Enum,
    Option,
    Result,
    Flags,
    Map,
    Own,
    Borrow,
    Stream,
    Future,
};

/// The last ValueKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastValueKind = ValueKind::Future;

/// The number of ValueKind enumerators, as LastValueKind counts them.
inline constexpr auto ValueKindCount = static_cast<std::size_t>(LastValueKind) + 1;

/// The last primitive ValueKind: the kinds up to it are binary::PrimitiveValueType's, in its order.
inline constexpr auto LastPrimitiveKind = ValueKind::ErrorContext;

/// What a specialized value type stands for (Explainer, "Specialized value types"): the canonical ABI
/// lays it out as that type.
enum class Despecialized : uint8_t
{
    Itself,  ///< Not specialized.
    Record,  ///< `tuple`: a record whose fields are labelled "0", "1", ….
    Variant, ///< `enum`, `option` and `result`: a variant of their cases.
};

/// One row of ValueKindTable: a value kind, its name, its byte and what it despecializes to.
struct ValueKindRow
{
    ValueKind kind;              ///< The kind; equal to the row's index.
    std::string_view text;       ///< Its name in the text format.
    uint8_t binaryCode;          ///< Its byte: `primvaltype`'s for a primitive, else `defvaltype`'s.
    Despecialized despecialized; ///< What the canonical ABI lays it out as.
};

/// Every value kind, one row per ValueKind enumerator, in enumerator order.
inline constexpr auto ValueKindTable = std::to_array<ValueKindRow>({
    { .kind = ValueKind::Bool, .text = "bool", .binaryCode = 0x7F, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::S8, .text = "s8", .binaryCode = 0x7E, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::U8, .text = "u8", .binaryCode = 0x7D, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::S16, .text = "s16", .binaryCode = 0x7C, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::U16, .text = "u16", .binaryCode = 0x7B, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::S32, .text = "s32", .binaryCode = 0x7A, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::U32, .text = "u32", .binaryCode = 0x79, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::S64, .text = "s64", .binaryCode = 0x78, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::U64, .text = "u64", .binaryCode = 0x77, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::F32, .text = "f32", .binaryCode = 0x76, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::F64, .text = "f64", .binaryCode = 0x75, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Char, .text = "char", .binaryCode = 0x74, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::String,
      .text = "string",
      .binaryCode = 0x73,
      .despecialized = Despecialized::Itself },
    { .kind = ValueKind::ErrorContext,
      .text = "error-context",
      .binaryCode = 0x64,
      .despecialized = Despecialized::Itself },
    { .kind = ValueKind::List, .text = "list", .binaryCode = 0x70, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::FixedList,
      .text = "list",
      .binaryCode = 0x67,
      .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Record,
      .text = "record",
      .binaryCode = 0x72,
      .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Tuple, .text = "tuple", .binaryCode = 0x6F, .despecialized = Despecialized::Record },
    { .kind = ValueKind::Variant,
      .text = "variant",
      .binaryCode = 0x71,
      .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Enum, .text = "enum", .binaryCode = 0x6D, .despecialized = Despecialized::Variant },
    { .kind = ValueKind::Option,
      .text = "option",
      .binaryCode = 0x6B,
      .despecialized = Despecialized::Variant },
    { .kind = ValueKind::Result,
      .text = "result",
      .binaryCode = 0x6A,
      .despecialized = Despecialized::Variant },
    { .kind = ValueKind::Flags, .text = "flags", .binaryCode = 0x6E, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Map, .text = "map", .binaryCode = 0x63, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Own, .text = "own", .binaryCode = 0x69, .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Borrow,
      .text = "borrow",
      .binaryCode = 0x68,
      .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Stream,
      .text = "stream",
      .binaryCode = 0x66,
      .despecialized = Despecialized::Itself },
    { .kind = ValueKind::Future,
      .text = "future",
      .binaryCode = 0x65,
      .despecialized = Despecialized::Itself },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ValueKindTable)
        {
            if (static_cast<std::size_t>(row.kind) != index)
                return false;
            ++index;
        }
        return index == ValueKindCount;
    }(),
    "ValueKindTable must hold one row per ValueKind, at the index of its enumerator");

static_assert(
    [] {
        for (auto const& primitive: binary::PrimitiveValueTypeTable)
        {
            auto const& row = ValueKindTable[static_cast<std::size_t>(primitive.type)];
            if (row.binaryCode != primitive.byte || row.text != primitive.text)
                return false;
        }
        return binary::PrimitiveValueTypeTable.size() == static_cast<std::size_t>(LastPrimitiveKind) + 1;
    }(),
    "the primitive ValueKinds are binary::PrimitiveValueTypeTable's, in its order, with its bytes");

static_assert(
    [] {
        for (auto const& compound: binary::DefinedValueTypeTable)
        {
            auto const matches = [&](ValueKindRow const& row) {
                return row.binaryCode == compound.byte && row.text == compound.keyword
                       && row.kind > LastPrimitiveKind;
            };
            auto count = 0;
            for (auto const& row: ValueKindTable)
                count += matches(row) ? 1 : 0;
            if (count != 1)
                return false;
        }
        return binary::DefinedValueTypeTable.size() + static_cast<std::size_t>(LastPrimitiveKind) + 1
               == ValueKindCount;
    }(),
    "each compound ValueKind is one row of binary::DefinedValueTypeTable, with its byte and keyword");

/// The table row describing @p kind.
/// @param kind A value kind.
/// @return Its row in ValueKindTable.
[[nodiscard]] constexpr ValueKindRow const& valueKindRow(ValueKind kind) noexcept
{
    return ValueKindTable[static_cast<std::size_t>(kind)];
}

/// Whether @p kind is a primitive.
/// @param kind A value kind.
/// @return true for the kinds of binary::PrimitiveValueType.
[[nodiscard]] constexpr bool isPrimitive(ValueKind kind) noexcept
{
    return kind <= LastPrimitiveKind;
}

/// The value kind of a primitive.
/// @param primitive A primitive value type.
/// @return Its ValueKind, at the same position.
[[nodiscard]] constexpr ValueKind kindOf(binary::PrimitiveValueType primitive) noexcept
{
    return static_cast<ValueKind>(primitive);
}

/// A name or label a type holds: immutable and shared, so copying a type, as a resource substitution
/// does, copies a pointer, never the name's bytes (a name may be ComponentLimits::maxNameBytes long).
class SharedName
{
  public:
    /// The empty name.
    SharedName(): SharedName(std::string {}) {}

    /// A name of @p text, taking it over.
    /// @param text The name. Implicit, so a type is built from names as from strings.
    /// @throws std::bad_alloc When the name cannot be stored.
    SharedName(std::string text): _text { std::make_shared<std::string const>(std::move(text)) } {}

    /// A name of @p text, copied.
    /// @param text The name. Implicit, as above.
    SharedName(char const* text): SharedName(std::string { text }) {}

    /// The name's text.
    /// @return It, valid while any copy of the name lives.
    [[nodiscard]] std::string const& str() const noexcept { return *_text; }

    /// Names compare by their text.
    [[nodiscard]] bool operator==(SharedName const& other) const noexcept { return str() == other.str(); }

    /// Names order by their text.
    [[nodiscard]] std::strong_ordering operator<=>(SharedName const& other) const noexcept
    {
        return str() <=> other.str();
    }

  private:
    std::shared_ptr<std::string const> _text;
};

/// The handles a value type holds somewhere inside it: a bitmask of the handle kinds, since a type may hold
/// several.
enum class HandleContent : uint8_t
{
    None = 0b000,   ///< No handle.
    Own = 0b001,    ///< An `own` somewhere.
    Borrow = 0b010, ///< A `borrow` somewhere.
    End = 0b100,    ///< A `stream` or a `future` somewhere, whose payload's handles count too.
};

/// The handles of either operand.
/// @return Their union.
[[nodiscard]] constexpr HandleContent operator|(HandleContent lhs, HandleContent rhs) noexcept
{
    return static_cast<HandleContent>(static_cast<uint8_t>(lhs) | static_cast<uint8_t>(rhs));
}

/// Whether @p content holds a handle of the kinds in @p kinds.
/// @param content What a type holds.
/// @param kinds The handle kinds asked about.
/// @return true when the two share a kind.
[[nodiscard]] constexpr bool holds(HandleContent content, HandleContent kinds) noexcept
{
    return (static_cast<uint8_t>(content) & static_cast<uint8_t>(kinds)) != 0;
}

/// The two measures wasm-tools bounds every type by (`TypeInfo`, wasmparser 0.263.0,
/// src/validator/types.rs:192-260): its nesting depth and its effective size, the number of nodes a
/// walk of it visits when nothing is shared.
struct TypeMeasure
{
    uint32_t depth = 1;         ///< 1 for a type that holds no other; 1 + the deepest child's otherwise.
    uint32_t effectiveSize = 1; ///< 1 + the effective sizes of its children, each counted every time.

    /// Two measures are equal when their depths and sizes are.
    bool operator==(TypeMeasure const&) const = default;
};

/// A value type, as a TypeArena holds it: a kind and what the kind takes, every inner type by TypeId.
///
/// What the fields hold, by kind:
/// - children: a record's fields, a variant's case payloads (empty for a case without one), a tuple's
///   elements; one element for list, fixed list, option, stream and future (empty for an element-less
///   stream or future); result's ok then error payloads (each possibly empty); map's key then value.
/// - labels: a record's fields, a variant's cases, a flags' or an enum's labels, as encoded.
/// - resource: an own's or a borrow's resource type.
/// - length: a fixed-length list's length.
/// - nominal: the definition the type is, for the rule that an exported or imported type names only
///   exported or imported types (wasm-tools' type ids, which are distinct per definition and per
///   export or import of a type): 0 for a type no definition made, such as an inline primitive, else a
///   number the validator gives each definition. Two definitions of one structure thus stay two types;
///   subtyping and equality ignore it.
/// - resourceAlias: for Own and Borrow, which entry of the type index space named the resource (the
///   `alias` of its TypeIdentity), for the same rule; subtyping and equality ignore it too.
/// depth, effectiveSize and handles are computed by TypeArena::intern(), which replaces any value given.
struct DefinedType
{
    ValueKind kind = ValueKind::Bool;               ///< What the type is.
    std::vector<std::optional<TypeId>> children {}; ///< Its inner types, in order (see above).
    std::vector<SharedName> labels {};              ///< Its labels, in order (see above).
    std::optional<ResourceTypeId> resource {};      ///< For Own and Borrow: the resource type.
    uint32_t length = 0;                            ///< For FixedList: the number of elements.
    uint32_t nominal = 0;                           ///< The definition it is (see above).
    uint32_t resourceAlias = 0;                     ///< For Own and Borrow: the resource's entry.
    uint32_t depth = 1;                             ///< Its nesting depth (TypeMeasure::depth).
    uint32_t effectiveSize = 1;                     ///< Its effective size (TypeMeasure::effectiveSize).
    HandleContent handles = HandleContent::None;    ///< The handles it holds, itself included.

    /// Two types are equal when every field is; the computed ones follow from the others.
    bool operator==(DefinedType const&) const = default;
};

/// The payload of a stream or future type: its one child, or none, its children then empty (DefinedType).
/// @param type A stream or a future type (checked).
/// @return The payload's type, if any.
[[nodiscard]] std::optional<TypeId> payloadOf(DefinedType const& type) noexcept;

/// Any entry of a component's type index space: a value type, a function, component or instance
/// type, or a resource type.
using AnyTypeId = std::variant<TypeId, FunctionTypeId, ComponentTypeId, InstanceTypeId, ResourceTypeId>;

/// An import or export of sort value: its value type.
struct ValueExtern
{
    TypeId type; ///< The value's type.

    /// Two externs are equal when their types are.
    bool operator==(ValueExtern const&) const = default;
};

/// The identity of one entry of a type index space, as the rule that exported and imported types name
/// only exported or imported types compares entries (wasm-tools' ComponentAnyTypeId, whose ids are
/// fresh for every export or import of a type: TypeAlloc::with_unique): the type, and which copy of
/// it the entry is. A value type's copies are distinct TypeIds (DefinedType::nominal), so its alias is
/// always 0; a resource's, a function's, a component's and an instance's copies share their id and are
/// told apart by alias, 0 for the type as defined, imported as `(sub resource)` or minted.
struct TypeIdentity
{
    AnyTypeId type {};  ///< The type.
    uint32_t alias = 0; ///< Which copy of it.

    /// Identities compare by their type, then their copy.
    auto operator<=>(TypeIdentity const&) const = default;
};

/// An import or export of sort type: the type it binds, which for `(sub resource)` is a fresh resource.
///
/// As wasm-tools' ComponentEntityType::Type, it records both the entry it adds to the type index space
/// (its own copy of the type: `created`) and the entry it named (`referenced`), which the visibility
/// rule reads; they are the same entry for `(sub resource)` and for the exports of an instance made of
/// inline exports.
struct TypeExtern
{
    AnyTypeId type;     ///< The type bound: the entry the extern adds (`created`).
    uint32_t alias = 0; ///< Which copy of @ref type the entry is (TypeIdentity::alias).
    /// The entry the declaration named (`referenced`); empty when it is the one the extern adds.
    std::optional<TypeIdentity> referenced {};

    /// The identity of the entry the extern adds.
    /// @return Its type and copy.
    [[nodiscard]] TypeIdentity created() const noexcept
    {
        return TypeIdentity { .type = type, .alias = alias };
    }

    /// The identity of the entry the declaration named.
    /// @return It, which is created() unless the extern made a copy.
    [[nodiscard]] TypeIdentity referencedIdentity() const noexcept { return referenced.value_or(created()); }

    /// Two externs are equal when they bind the same entries.
    bool operator==(TypeExtern const&) const = default;
};

/// A core function type held by a TypeArena, canonical within it: two ids are equal exactly when their
/// types are equivalent (the core spec's type equivalence, which without GC is structural, concrete
/// references compared by the types they name).
struct CoreFunctionTypeId
{
    uint32_t value = 0; ///< The index.

    /// Ids compare by their index.
    auto operator<=>(CoreFunctionTypeId const&) const = default;
};

/// A core module type held by a TypeArena: an embedded module's, or one a `core:moduletype` declares.
struct CoreModuleTypeId
{
    uint32_t value = 0; ///< The index.

    /// Ids compare by their index.
    auto operator<=>(CoreModuleTypeId const&) const = default;
};

/// A core instance type held by a TypeArena.
struct CoreInstanceTypeId
{
    uint32_t value = 0; ///< The index.

    /// Ids compare by their index.
    auto operator<=>(CoreInstanceTypeId const&) const = default;
};

/// A core import's or export's type in an arena's canonical ids: isoline::validate::CoreExternType,
/// whose function or tag type index, and the type index of every concrete reference of its table or
/// global type, is the value of a CoreFunctionTypeId of the arena.
using CoreEntityType = isoline::validate::CoreExternType;

/// One import of a core module type.
struct CoreImportType
{
    SharedName module;   ///< Its module name.
    SharedName name;     ///< Its field name.
    CoreEntityType type; ///< What it imports.

    /// Two imports are equal when their names and types are.
    bool operator==(CoreImportType const&) const = default;
};

/// One export of a core module or instance type.
struct CoreExportType
{
    SharedName name;     ///< Its name.
    CoreEntityType type; ///< What it exports.

    /// Two exports are equal when their names and types are.
    bool operator==(CoreExportType const&) const = default;
};

/// A core module type: its imports, each (module, name) once as the component model requires, and its
/// exports, each name once.
struct CoreModuleTypeInfo
{
    std::vector<CoreImportType> imports {}; ///< The imports, in order.
    std::vector<CoreExportType> exports {}; ///< The exports, in order.
    /// Its measure: depth 1 and the module's type size (wasm-tools' TypeInfo::core(type_size)).
    TypeMeasure measure {};
    std::vector<uint32_t> importsByName {}; ///< Computed by TypeArena::add(): imports ordered by name.
    std::vector<uint32_t> exportsByName {}; ///< Computed by TypeArena::add(): exports ordered by name.

    /// Two module types are equal when every field is.
    bool operator==(CoreModuleTypeInfo const&) const = default;
};

/// A core instance type: an instantiation of a core module type, whose exports are that type's, or a
/// core instance of inline exports.
struct CoreInstanceTypeInfo
{
    std::optional<CoreModuleTypeId> instantiated {}; ///< The module instantiated, if it is an instantiation.
    std::vector<CoreExportType> exports {};          ///< The inline exports, for an instance of them.
    TypeMeasure measure {};                          ///< Its measure: its exports' combined.
    std::vector<uint32_t> exportsByName {}; ///< Computed by TypeArena::add(): inline exports by name.

    /// Two instance types are equal when every field is.
    bool operator==(CoreInstanceTypeInfo const&) const = default;
};

/// What an import or an export is, interned: types::ExternType of R4, the counterpart of the AST's
/// binary::ExternDesc.
using ExternType =
    std::variant<FunctionTypeId, ValueExtern, TypeExtern, ComponentTypeId, InstanceTypeId, CoreModuleTypeId>;

/// A named import or export of a component or instance type.
struct NamedExtern
{
    SharedName name; ///< The extern name, as encoded.
    ExternType type; ///< What it is.

    /// Two externs are equal when their names and types are.
    bool operator==(NamedExtern const&) const = default;
};

/// A function type: its parameters and result, every type interned.
struct FunctionTypeInfo
{
    binary::Asyncness asyncness = binary::Asyncness::Sync; ///< Whether it is `async`.
    std::vector<std::pair<SharedName, TypeId>> params {};  ///< The parameters, labelled, in order.
    std::optional<TypeId> result {};                       ///< The result's type, if any.
    TypeMeasure measure {};                                ///< Computed by TypeArena::add().
    /// The handles its parameters and result hold; computed by TypeArena::add().
    HandleContent handles = HandleContent::None;

    /// Two function types are equal when every field is.
    bool operator==(FunctionTypeInfo const&) const = default;
};

/// Whether a function, component or instance type names a resource type anywhere inside it.
enum class ResourceReference : uint8_t
{
    None, ///< No resource, so no resource substitution changes it.
    Some, ///< At least one, bound inside the type or not.
};

/// Where a component or instance type binds one of its resources: the resource, and the path of
/// extern indices that leads to the `(sub resource)` declaring it (wasm-tools' resource paths,
/// ComponentType::imported_resources, wasmparser 0.263.0 src/validator/component_types.rs:1015-1040).
///
/// The first index is into the type's imports or exports; each further one is into the exports of the
/// instance type the previous one names.
struct ResourcePath
{
    ResourceTypeId resource;       ///< The resource bound.
    std::vector<uint32_t> path {}; ///< The extern indices leading to its declaration.

    /// Two paths are equal when their resources and indices are.
    bool operator==(ResourcePath const&) const = default;
};

/// A component type: its imports and exports, in declaration order, and the resources it binds.
///
/// Its imported resources are universally quantified: an instantiation supplies them. Its defined
/// resources are existential: each instantiation mints them afresh (validate::freshResourcesFor()).
struct ComponentTypeInfo
{
    std::vector<NamedExtern> imports {};            ///< The imports, in order.
    std::vector<NamedExtern> exports {};            ///< The exports, in order.
    std::vector<ResourcePath> importedResources {}; ///< Its imported resources; paths into imports.
    std::vector<ResourcePath> definedResources {};  ///< Its defined resources; paths into exports.
    TypeMeasure measure {};                         ///< Computed by TypeArena::add().
    /// Whether an import or export names a resource; computed by TypeArena::add().
    ResourceReference resources = ResourceReference::None;

    /// Two component types are equal when every field is.
    bool operator==(ComponentTypeInfo const&) const = default;
};

/// An instance type: its exports, in declaration order, and the resources it defines.
///
/// Only an instance type as declared defines resources, through `(export "r" (type (sub resource)))`;
/// importing or exporting an instance of it mints them afresh, so the instance's own type defines none
/// (wasm-tools' ComponentInstanceType::defined_resources).
struct InstanceTypeInfo
{
    std::vector<NamedExtern> exports {};           ///< The exports, in order.
    std::vector<ResourcePath> definedResources {}; ///< The resources it defines; paths into exports.
    TypeMeasure measure {};                        ///< Computed by TypeArena::add().
    /// Whether an export names a resource; computed by TypeArena::add().
    ResourceReference resources = ResourceReference::None;

    /// Two instance types are equal when every field is.
    bool operator==(InstanceTypeInfo const&) const = default;
};

/// Which resource type stands for which: each mapped resource is replaced by its image, every other is
/// kept; and which value type stands for which, as an instantiation renames the types a component imports
/// to the arguments' (wasm-tools' Remapping::types, register_type_renamings). Ordered by resource and by
/// type, so a lookup is O(log n) whatever they are.
class ResourceSubstitution
{
  public:
    /// Maps the value type @p from to @p to, replacing an earlier image of @p from.
    /// @param from The type replaced: an imported type's own copy.
    /// @param to Its image.
    void renameType(TypeId from, TypeId to) { _types.insert_or_assign(from, to); }

    /// The image of a value type the substitution renames.
    /// @param from A type.
    /// @return Its image, or nothing when it is not renamed.
    [[nodiscard]] std::optional<TypeId> typeImage(TypeId from) const
    {
        auto const entry = _types.find(from);
        if (entry == _types.end())
            return std::nullopt;
        return entry->second;
    }

    /// Whether it renames any value type: then a type naming no resource may still change.
    [[nodiscard]] bool renamesTypes() const noexcept { return !_types.empty(); }

    /// Maps @p from to @p to, replacing an earlier image of @p from.
    /// @param from The resource replaced.
    /// @param to Its image.
    void bind(ResourceTypeId from, ResourceTypeId to) { _images.insert_or_assign(from, to); }

    /// The image of a resource.
    /// @param from A resource.
    /// @return Its image, or nothing when it is not mapped.
    [[nodiscard]] std::optional<ResourceTypeId> find(ResourceTypeId from) const
    {
        auto const entry = _images.find(from);
        if (entry == _images.end())
            return std::nullopt;
        return entry->second;
    }

    /// The image of a resource, itself when it is not mapped.
    /// @param from A resource.
    /// @return Its image.
    [[nodiscard]] ResourceTypeId apply(ResourceTypeId from) const { return find(from).value_or(from); }

    /// Every mapping, ordered by the resource replaced.
    /// @return The resources and their images.
    [[nodiscard]] std::map<ResourceTypeId, ResourceTypeId> const& images() const noexcept { return _images; }

    /// The number of resources mapped and types renamed.
    /// @return The count.
    [[nodiscard]] std::size_t size() const noexcept { return _images.size() + _types.size(); }

  private:
    std::map<ResourceTypeId, ResourceTypeId> _images;
    std::map<TypeId, TypeId> _types {};
};

/// A resource type's definition: its representation and destructor, as its definition gives them; an
/// imported or exported `(sub resource)` is abstract, an i32 without a destructor.
struct ResourceTypeInfo
{
    binary::CoreValueKind rep = binary::CoreValueKind::I32; ///< Its representation.
    std::optional<uint32_t> destructor {};                  ///< The core function that destroys one.

    /// Two definitions are equal when their fields are; their resource types never are.
    bool operator==(ResourceTypeInfo const&) const = default;
};

/// A type past one of the arena's caps: which cap, and its value for the refusal's text.
struct TypeLimitError
{
    /// TypeDepth, TypeSize, Types, ResourceTypes or SubstitutedTypes.
    ComponentLimit limit = ComponentLimit::TypeSize;
    uint64_t value = 0; ///< The cap's value.

    /// Two errors are equal when their limits and values are.
    bool operator==(TypeLimitError const&) const = default;
};

/// The types of one component and everything nested in it: value types hash-consed, so that
/// structurally equal value types share one TypeId, found through an index ordered by structure (no
/// hash: a lookup takes O(log n) structural comparisons whatever the types, so no crafted input makes
/// interning quadratic); function, component and instance types held in
/// definition order; resource types nominal, one per newResource().
///
/// Every type is measured as it is added, bottom-up from its children's measures (wasm-tools'
/// TypeInfo::combine, wasmparser 0.263.0 src/validator/types.rs:238-247): a type whose depth exceeds
/// ComponentLimits::maxTypeDepth, or whose effective size reaches ComponentLimits::maxTypeSize, is
/// refused, so no type the arena holds is deeper or larger, and nothing ever walks it recursively. The
/// arena holds one entry per type added: at most one per definition its validation interns, plus at
/// most maxSubstitutedTypes that its resource substitutions create, so its memory is linear in the
/// component's.
///
/// An arena is movable and not copyable: its TypeArenaId names exactly one set of types.
class TypeArena
{
  public:
    /// An arena holding the primitives only, each at the TypeId of its ValueKind.
    /// @param limits The caps it enforces: maxTypeDepth, maxTypeSize, maxResourceTypes and
    ///               maxSubstitutedTypes.
    /// @throws std::bad_alloc When the primitives cannot be stored.
    explicit TypeArena(ComponentLimits const& limits);

    TypeArena(TypeArena const&) = delete;
    TypeArena& operator=(TypeArena const&) = delete;
    /// Moves the types; @p other is left empty and must not be used but to be destroyed or assigned.
    TypeArena(TypeArena&& other) noexcept;
    /// Moves the types; @p other is left empty and must not be used but to be destroyed or assigned.
    TypeArena& operator=(TypeArena&& other) noexcept;
    ~TypeArena();

    /// The arena's identity, unique in the process.
    /// @return The id it was created with.
    [[nodiscard]] TypeArenaId id() const noexcept { return _id; }

    /// Interns a value type: its measure and handles are computed from its children (which the arena
    /// must hold, checked), and a structurally equal type already held is returned instead of a new one.
    /// @param type The type; its depth, effectiveSize and handles are replaced.
    /// @return Its id, or the cap it exceeds: TypeDepth past maxTypeDepth, TypeSize at maxTypeSize.
    [[nodiscard]] std::expected<TypeId, TypeLimitError> intern(DefinedType type);

    /// A value type of the arena.
    /// @param id A TypeId the arena returned (checked).
    /// @return Its type.
    [[nodiscard]] DefinedType const& operator[](TypeId id) const noexcept;

    /// The id of a primitive, which every arena holds.
    /// @param kind A primitive kind (checked).
    /// @return Its TypeId.
    [[nodiscard]] TypeId primitive(ValueKind kind) const noexcept;

    /// The despecialized form of a value type (Explainer, "Specialized value types"): a tuple's record
    /// of fields "0", "1", …, an enum's variant of payload-less cases, an option's variant of `none`
    /// and `some`, a result's variant of `ok` and `error`; any other type itself.
    /// @param id A value type of the arena (checked).
    /// @return The despecialized type's id, interned, or the cap that interning it exceeds.
    [[nodiscard]] std::expected<TypeId, TypeLimitError> despecialize(TypeId id);

    /// Adds a function type, measured from its parameters and result.
    /// @param type The type; its measure is replaced.
    /// @return Its id, or the cap it exceeds.
    [[nodiscard]] std::expected<FunctionTypeId, TypeLimitError> add(FunctionTypeInfo type);

    /// Adds a component type, measured from its imports and exports.
    /// @param type The type; its measure is replaced.
    /// @return Its id, or the cap it exceeds.
    [[nodiscard]] std::expected<ComponentTypeId, TypeLimitError> add(ComponentTypeInfo type);

    /// Adds an instance type, measured from its exports.
    /// @param type The type; its measure is replaced.
    /// @return Its id, or the cap it exceeds.
    [[nodiscard]] std::expected<InstanceTypeId, TypeLimitError> add(InstanceTypeInfo type);

    /// Rewrites an extern type with @p substitution applied to every resource it names: each value,
    /// function, component and instance type naming a mapped resource is replaced by a copy naming its
    /// image (wasm-tools' remap_component_entity, wasmparser 0.263.0 src/validator/component_types.rs).
    /// Types naming none are kept, so the work is the number of types that name a resource, each
    /// rewritten once however often it is shared; it walks an explicit stack, never recursing.
    /// @param type An extern type whose types the arena holds.
    /// @param substitution The resources to replace.
    /// @return The rewritten type, or SubstitutedTypes once the arena's substitutions in all would
    ///         exceed maxSubstitutedTypes units (a rewritten type costs one, plus one per type it
    ///         names), or the cap a rewritten type exceeds. Names are shared with the originals.
    [[nodiscard]] std::expected<ExternType, TypeLimitError> substitute(
        ExternType const& type, ResourceSubstitution const& substitution);

    /// An instance type of @p exports with @p substitution applied, defining no resources: the type an
    /// import or export of an instance type that defines resources gets once they are minted afresh,
    /// and the type of an instantiation. Its names are shared with @p exports, never copied.
    /// @param exports The exports, whose types the arena holds.
    /// @param substitution The resources to replace.
    /// @return The instance type, or the cap it exceeds; it and its exports are charged to
    ///         maxSubstitutedTypes like the types substitute() creates.
    [[nodiscard]] std::expected<InstanceTypeId, TypeLimitError> substitutedInstance(
        std::vector<NamedExtern> exports, ResourceSubstitution const& substitution);

    /// Interns a recursion group of core types in the arena's canonical space, iso-recursively: an equal
    /// group already held is returned instead of a new one, so equal ids are exactly equivalent types.
    ///
    /// Precondition (checked): every concrete type index in @p form is a CoreFunctionTypeId value the
    /// arena returned, or a reference into the group (binary::intraGroupReference()) to a position
    /// within it, as binary::groupForm() writes a section's group once its earlier types are interned.
    /// @param form The group's types, in order, in group form.
    /// @return The id of its first type; the group's other types follow it in order.
    /// @throws std::bad_alloc When the group cannot be stored.
    [[nodiscard]] CoreFunctionTypeId internGroup(std::vector<isoline::binary::SubType> form);

    /// Interns a core function type as a final one with no supertype, alone in its recursion group, as
    /// internGroup() does.
    /// @param type The function type, its concrete references in the arena's ids.
    /// @return Its id.
    /// @throws std::bad_alloc When the type cannot be stored.
    [[nodiscard]] CoreFunctionTypeId intern(isoline::binary::FuncType type);

    /// A core function type of the arena.
    /// @param id An id the arena returned for a function type (checked).
    /// @return Its type, concrete references in the arena's ids.
    [[nodiscard]] isoline::binary::FuncType const& operator[](CoreFunctionTypeId id) const noexcept;

    /// The number of core types the arena holds.
    /// @return The count.
    [[nodiscard]] std::size_t coreFunctionTypeCount() const noexcept { return _coreFunctions.size(); }

    /// The core types the arena holds, by id, and their recursion groups: a type section, each concrete
    /// reference below its group's end, as binary::jointCanonicalTypeIds() reads one.
    /// @return The section, valid until the arena interns another type.
    [[nodiscard]] isoline::binary::TypeSection coreTypeSection() const noexcept
    {
        return isoline::binary::TypeSection { .types = _coreFunctions, .groups = _coreGroups };
    }

    /// Adds a core module type; its name indices are computed.
    /// @param type The type, its imports unique by (module, name) and its exports by name.
    /// @return Its id.
    [[nodiscard]] CoreModuleTypeId add(CoreModuleTypeInfo type);

    /// Adds a core instance type; its name index is computed.
    /// @param type The type, its inline exports unique by name.
    /// @return Its id.
    [[nodiscard]] CoreInstanceTypeId add(CoreInstanceTypeInfo type);

    /// A core module type of the arena. @param id An id the arena returned (checked). @return Its type.
    [[nodiscard]] CoreModuleTypeInfo const& operator[](CoreModuleTypeId id) const noexcept;
    /// A core instance type of the arena. @param id An id the arena returned (checked). @return Its type.
    [[nodiscard]] CoreInstanceTypeInfo const& operator[](CoreInstanceTypeId id) const noexcept;

    /// The exports of a core instance type: its module's for an instantiation.
    /// @param id A core instance type of the arena (checked).
    /// @return Its exports, in order.
    [[nodiscard]] std::span<CoreExportType const> exportsOf(CoreInstanceTypeId id) const;

    /// The export of a core instance type of a name, found in O(log n) comparisons.
    /// @param id A core instance type of the arena (checked).
    /// @param name The export's name.
    /// @return The export, or nothing when it has none of that name.
    [[nodiscard]] CoreExportType const* findExport(CoreInstanceTypeId id, std::string_view name) const;

    /// The export of a core module type of a name, found in O(log n) comparisons.
    /// @param id A core module type of the arena (checked).
    /// @param name The export's name.
    /// @return The export, or nothing when it has none of that name.
    [[nodiscard]] CoreExportType const* findExport(CoreModuleTypeId id, std::string_view name) const;

    /// The import of a core module type of a module and field name, found in O(log n) comparisons.
    /// @param id A core module type of the arena (checked).
    /// @param module The import's module name.
    /// @param name The import's field name.
    /// @return The import, or nothing when it has none of those names.
    [[nodiscard]] CoreImportType const* findImport(CoreModuleTypeId id,
                                                   std::string_view module,
                                                   std::string_view name) const;

    /// Mints a fresh resource type, distinct from every other.
    /// @param definition Its representation and destructor.
    /// @return Its id, or ResourceTypes once maxResourceTypes are held.
    [[nodiscard]] std::expected<ResourceTypeId, TypeLimitError> newResource(ResourceTypeInfo definition);

    /// A function type of the arena. @param id An id the arena returned (checked). @return Its type.
    [[nodiscard]] FunctionTypeInfo const& operator[](FunctionTypeId id) const noexcept;
    /// A component type of the arena. @param id An id the arena returned (checked). @return Its type.
    [[nodiscard]] ComponentTypeInfo const& operator[](ComponentTypeId id) const noexcept;
    /// An instance type of the arena. @param id An id the arena returned (checked). @return Its type.
    [[nodiscard]] InstanceTypeInfo const& operator[](InstanceTypeId id) const noexcept;
    /// A resource type of the arena. @param id An id the arena returned (checked). @return Its definition.
    [[nodiscard]] ResourceTypeInfo const& operator[](ResourceTypeId id) const noexcept;

    /// The measure of any type of the arena: a resource's is that of a type holding no other.
    /// @param type A type the arena holds (checked).
    /// @return Its measure.
    [[nodiscard]] TypeMeasure measure(AnyTypeId type) const;

    /// The measure an import or export contributes to the component or instance type declaring it
    /// (ComponentEntityType::info, wasmparser 0.263.0 src/validator/component_types.rs:985-994).
    /// @param type An extern type whose types the arena holds (checked).
    /// @return The measure of the type it names.
    [[nodiscard]] TypeMeasure measure(ExternType const& type) const;

    /// Combines a child's measure into an aggregate's, as wasm-tools combines each child of a type in
    /// turn (TypeInfo::combine): the depth becomes the deeper of the two, the child one level down; the
    /// sizes add.
    /// @param aggregate The measure so far.
    /// @param child The measure of the next child.
    /// @return The combined measure, or TypeDepth past maxTypeDepth, or TypeSize at maxTypeSize.
    [[nodiscard]] std::expected<TypeMeasure, TypeLimitError> combine(TypeMeasure aggregate,
                                                                     TypeMeasure child) const noexcept;

    /// The number of value types the arena holds, the primitives included.
    /// @return The count.
    [[nodiscard]] std::size_t valueTypeCount() const noexcept { return _store->types.size(); }

    /// The structural comparisons interning has made so far: the measure of its work, which tests
    /// bound (a lookup makes O(log n) of them).
    /// @return The count.
    [[nodiscard]] std::size_t structuralComparisons() const noexcept { return _store->comparisons; }

    /// Whether a type names a resource anywhere inside it, from the flags computed when it was added:
    /// never a walk.
    /// @param type A type the arena holds (checked).
    /// @return true for a resource, and for a type that holds a handle or names a resource.
    [[nodiscard]] bool namesResource(AnyTypeId type) const;
    /// The image of @p id under @p substitution where no rebuild decides it: a resource's, a renamed
    /// type's, and a type that cannot change itself; none for one rebuilt from its children.
    [[nodiscard]] std::optional<AnyTypeId> directImage(AnyTypeId id,
                                                       ResourceSubstitution const& substitution) const;

    /// The units the arena's resource substitutions have charged so far: each type they created, plus
    /// the types it names.
    /// @return The count, at most maxSubstitutedTypes.
    [[nodiscard]] std::size_t substitutedTypes() const noexcept { return _substitutedTypes; }

  private:
    [[nodiscard]] std::expected<ExternType, TypeLimitError> substituteNamed(
        ExternType const& type, ResourceSubstitution const& substitution);
    [[nodiscard]] std::expected<void, TypeLimitError> chargeSubstitution(std::size_t units);
    [[nodiscard]] std::expected<TypeMeasure, TypeLimitError> measureChildren(
        std::vector<std::optional<TypeId>> const& children) const;

    TypeArenaId _id;
    uint32_t _maxTypeDepth;
    uint32_t _maxTypeSize;
    uint32_t _maxResourceTypes;
    uint32_t _maxSubstitutedTypes;
    std::size_t _substitutedTypes = 0;
    /// The value types, on the heap so that the index's order, which reads them, survives a move.
    struct ValueStore
    {
        std::vector<DefinedType> types; ///< By TypeId.
        std::size_t comparisons = 0;    ///< See structuralComparisons().
    };

    /// Orders value type indices by their types' structure.
    struct StructuralOrder
    {
        ValueStore* store; ///< The types the indices name.

        [[nodiscard]] bool operator()(uint32_t lhs, uint32_t rhs) const;
    };

    std::unique_ptr<ValueStore> _store;
    std::set<uint32_t, StructuralOrder> _index; ///< Every value type's index, ordered by structure.
    std::vector<FunctionTypeInfo> _functions;
    std::vector<ComponentTypeInfo> _components;
    std::vector<InstanceTypeInfo> _instances;
    std::vector<ResourceTypeInfo> _resources;
    std::vector<isoline::binary::SubType> _coreFunctions;     ///< By CoreFunctionTypeId.
    std::vector<isoline::binary::RecursionGroup> _coreGroups; ///< The groups of the types.
    std::map<std::vector<isoline::binary::SubType>, uint32_t>
        _coreGroupIndex; ///< Each group form's first id.
    std::vector<CoreModuleTypeInfo> _coreModules;
    std::vector<CoreInstanceTypeInfo> _coreInstances;
};

} // namespace isoline::component::types
