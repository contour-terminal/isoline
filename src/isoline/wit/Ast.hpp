// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <isoline/text/TextError.hpp>
#include <isoline/wit/Version.hpp>

namespace isoline::wit
{

/// A package's name: `namespace:name@version`.
struct PackageName
{
    std::string packageNamespace;   ///< The namespace, before the `:`.
    std::string name;               ///< The package's name, after the `:`.
    std::optional<Version> version; ///< The version after `@`; none when the name has none.
};

/// What kind of feature gate an item carries (WIT.md, "Feature Gates").
enum class GateKind : uint8_t
{
    None,     ///< No gate of its own: the item inherits its container's.
    Since,    ///< `@since(version = …)`: stable since that version.
    Unstable, ///< `@unstable(feature = …)`: present only when the feature is enabled.
};

/// The feature gate of an item: its kind, and `@deprecated` beside it.
struct Gate
{
    GateKind kind = GateKind::None; ///< Which gate the item carries.
    std::optional<Version> since;   ///< The version of `@since`; set for GateKind::Since only.
    std::string feature;            ///< The feature of `@unstable`; set for GateKind::Unstable only.
    std::optional<Version>
        deprecated; ///< The version of `@deprecated`, which needs a `@since` or `@unstable`.
};

/// The syntax tree of one WIT file, flat: type expressions are indices into one vector per document,
/// and no node holds another of its own type, so that neither building nor walking it recurses.
namespace ast
{

    /// An index into Document::typeExpressions.
    using TypeExpressionId = uint32_t;

    /// What a type expression is (WIT.md's `ty`).
    enum class TypeExpressionKind : uint8_t
    {
        Primitive,    ///< `bool`, `s8`–`s64`, `u8`–`u64`, `f32`, `f64`, `char` or `string`: the name.
        Named,        ///< A type named by an identifier: the name.
        List,         ///< `list<T>`, or `list<T, N>` with a fixed length: one child.
        Option,       ///< `option<T>`: one child.
        Result,       ///< `result`, `result<T>`, `result<_, E>` or `result<T, E>`: as ResultShape says.
        Tuple,        ///< `tuple<T, …>`: one child per element.
        Future,       ///< `future` or `future<T>`: no child or one.
        Stream,       ///< `stream` or `stream<T>`: no child or one.
        Own,          ///< `own<R>`: the resource's name.
        Borrow,       ///< `borrow<R>`: the resource's name.
        Map,          ///< `map<K, V>`: two children.
        ErrorContext, ///< `error-context`.
    };

    /// Which of a result's types are present; each present one is a child, the ok type first.
    enum class ResultShape : uint8_t
    {
        Empty,      ///< `result`.
        OkOnly,     ///< `result<T>`.
        ErrorOnly,  ///< `result<_, E>`.
        OkAndError, ///< `result<T, E>`.
    };

    /// One type expression.
    struct TypeExpression
    {
        TypeExpressionKind kind = TypeExpressionKind::Primitive; ///< What it is.
        std::string name; ///< A Primitive's, Named's, Own's or Borrow's name; else empty.
        std::vector<TypeExpressionId> children; ///< Its element types, in source order.
        std::optional<uint32_t> fixedLength;    ///< A List's fixed length; none for a list of any length.
        ResultShape resultShape = ResultShape::Empty; ///< A Result's present types; Empty for other kinds.
        text::SourcePosition position;                ///< Where it starts.
    };

    /// What a function is to its container.
    enum class FunctionKind : uint8_t
    {
        Freestanding, ///< An interface's or a world's function.
        Method,       ///< A resource's method: it takes the resource by borrow first.
        Static,       ///< A resource's `static` function.
        Constructor,  ///< A resource's `constructor`.
    };

    /// Whether a function is `async`.
    enum class Asyncness : uint8_t
    {
        Sync,  ///< A plain `func`.
        Async, ///< An `async func`.
    };

    /// One named, typed parameter or record field.
    struct NamedType
    {
        std::string name;              ///< Its name.
        TypeExpressionId type = 0;     ///< Its type.
        std::string docs;              ///< Its doc comments, joined by line breaks.
        text::SourcePosition position; ///< Where its name is.
    };

    /// A function, a method, a static function or a constructor.
    struct Function
    {
        std::string name;                               ///< Its name; `constructor` for a constructor.
        FunctionKind kind = FunctionKind::Freestanding; ///< What it is to its container.
        Asyncness asyncness = Asyncness::Sync;          ///< Whether it is `async`.
        std::vector<NamedType> params;                  ///< Its parameters, in order.
        std::optional<TypeExpressionId> result;         ///< Its result type; none for no result.
        Gate gate;                                      ///< Its own gate.
        std::string docs;                               ///< Its doc comments.
        text::SourcePosition position;                  ///< Where its name is.
    };

    /// What a type definition defines.
    enum class TypeDefinitionKind : uint8_t
    {
        Alias,    ///< `type name = T;`.
        Record,   ///< `record name { field: T, … }`.
        Variant,  ///< `variant name { case, case(T), … }`.
        Enum,     ///< `enum name { case, … }`.
        Flags,    ///< `flags name { flag, … }`.
        Resource, ///< `resource name;` or `resource name { … }`.
    };

    /// One case of a variant, an enum or a flags type.
    struct Case
    {
        std::string name;                     ///< Its name.
        std::optional<TypeExpressionId> type; ///< A variant case's payload type; none otherwise.
        std::string docs;                     ///< Its doc comments.
        text::SourcePosition position;        ///< Where its name is.
    };

    /// A named type an interface or a world defines.
    struct TypeDefinition
    {
        TypeDefinitionKind kind = TypeDefinitionKind::Alias; ///< What it defines.
        std::string name;                                    ///< Its name.
        std::optional<TypeExpressionId> target;              ///< An Alias's type; none for the other kinds.
        std::vector<NamedType> fields;                       ///< A Record's fields, in order.
        std::vector<Case> cases;         ///< A Variant's, an Enum's or a Flags type's cases, in order.
        std::vector<Function> functions; ///< A Resource's functions, in order.
        Gate gate;                       ///< Its own gate.
        std::string docs;                ///< Its doc comments.
        text::SourcePosition position;   ///< Where its name is.
    };

    /// Where a `use`, an `include`, an `import` or an `export` points: an interface or world of this
    /// package (`name`), or of another (`namespace:package/name@version`).
    struct UsePath
    {
        std::optional<PackageName> package; ///< The other package; none for this package's.
        std::string name;                   ///< The interface's or world's name.
        text::SourcePosition position;      ///< Where the path starts.
    };

    /// One name a `use` brings into scope, and the name it is known by.
    struct UseName
    {
        std::string name;              ///< The name used.
        std::optional<std::string> as; ///< The local name after `as`; none for the name itself.
        text::SourcePosition position; ///< Where the name is.
    };

    /// A `use`: in an interface or a world, `use path.{names};`; at the top level, `use path as name;`.
    struct Use
    {
        UsePath path;                  ///< The interface the names come from, or the one used.
        std::vector<UseName> names;    ///< The names an interface's or world's `use` brings in.
        std::optional<std::string> as; ///< A top-level `use`'s local name; none for the path's own.
        Gate gate;                     ///< Its own gate.
        text::SourcePosition position; ///< Where the `use` is.
    };

    /// An interface: one defined by name in a package, or inline in a world's import or export.
    struct Interface
    {
        std::string name;                  ///< Its name; empty for an inline one.
        std::vector<Use> uses;             ///< Its `use` items, in order.
        std::vector<TypeDefinition> types; ///< Its type definitions, in order.
        std::vector<Function> functions;   ///< Its functions, in order.
        Gate gate;                         ///< Its own gate.
        std::string docs;                  ///< Its doc comments.
        text::SourcePosition position;     ///< Where its name is.
    };

    /// What an item of a world is.
    enum class WorldItemKind : uint8_t
    {
        ImportPath,           ///< `import path;`.
        ExportPath,           ///< `export path;`.
        ImportNamedInterface, ///< `import name: interface { … }`.
        ExportNamedInterface, ///< `export name: interface { … }`.
        ImportNamedFunction,  ///< `import name: func(…);`.
        ExportNamedFunction,  ///< `export name: func(…);`.
        ImportNamedPath,      ///< `import name: path;`.
        ExportNamedPath,      ///< `export name: path;`.
        Use,                  ///< `use path.{names};`.
        Type,                 ///< A type definition.
        Include,              ///< `include path;` or `include path with { a as b, … }`.
    };

    /// One rename of an `include … with { from as to }`.
    struct IncludeRename
    {
        std::string from;              ///< The included world's name.
        std::string to;                ///< The name it takes in the including world.
        text::SourcePosition position; ///< Where the rename is.
    };

    /// One item of a world. Which members are set depends on its kind; the others are empty.
    struct WorldItem
    {
        WorldItemKind kind = WorldItemKind::ImportPath; ///< What it is.
        std::string name;                               ///< A named import's or export's name.
        std::optional<UsePath> path;               ///< A path item's, a named path's or an include's target.
        std::optional<Interface> inlineInterface;  ///< A named interface's body.
        std::optional<Function> function;          ///< A named function.
        std::optional<Use> use;                    ///< A Use item.
        std::optional<TypeDefinition> type;        ///< A Type item.
        std::vector<IncludeRename> includeRenames; ///< An Include's renames.
        Gate gate;                                 ///< Its own gate.
        std::string docs;                          ///< Its doc comments.
        text::SourcePosition position;             ///< Where the item starts.
    };

    /// A world.
    struct World
    {
        std::string name;              ///< Its name.
        std::vector<WorldItem> items;  ///< Its items, in order.
        Gate gate;                     ///< Its own gate.
        std::string docs;              ///< Its doc comments.
        text::SourcePosition position; ///< Where its name is.
    };

    /// The items of one package in a file: the file's own package, or a nested one.
    struct PackageItems
    {
        std::vector<Use> topLevelUses;     ///< Its top-level `use` items, in order.
        std::vector<Interface> interfaces; ///< Its interfaces, in order.
        std::vector<World> worlds;         ///< Its worlds, in order.
    };

    /// A nested package: `package a:b@1.0.0 { … }` inside a file.
    struct NestedPackage
    {
        PackageName name;              ///< Its name.
        PackageItems items;            ///< Its items.
        std::string docs;              ///< Its doc comments.
        text::SourcePosition position; ///< Where its `package` is.
    };

    /// One parsed WIT file.
    struct Document
    {
        std::string file;                            ///< The file name it was read as.
        std::optional<PackageName> package;          ///< Its `package` declaration; none without one.
        PackageItems items;                          ///< The items of its own package.
        std::vector<NestedPackage> nestedPackages;   ///< The packages nested in it, in order.
        std::vector<TypeExpression> typeExpressions; ///< Every type expression of the file.
        uint32_t itemCount = 0;                      ///< The syntax nodes it holds (WitLimits::maxItems).
    };

} // namespace ast

} // namespace isoline::wit
