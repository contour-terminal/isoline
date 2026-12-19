// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/text/TextError.hpp>
#include <isoline/wit/Ast.hpp>
#include <isoline/wit/TypeTable.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace isoline::wit
{

/// One WIT file of a package: its name, which errors report, and its text.
struct SourceFile
{
    std::string path; ///< The file's name, as errors report it.
    std::string text; ///< Its text.
};

/// The files of one package: one directory of WIT files, any of which may also nest packages.
struct PackageSource
{
    std::vector<SourceFile> files; ///< Its files, in the order they are read.
};

/// Which `@unstable` features are enabled. An `@unstable` item whose feature is not enabled is dropped
/// when resolving, as if it were not written.
struct GateConfig
{
    std::vector<std::string>
        enabledFeatures; ///< The enabled features; empty: every `@unstable` item dropped.
};

/// A resolved function: an interface's, a world's, or a resource's.
struct Function
{
    std::string name;                                         ///< Its name; `constructor` for a constructor.
    ast::FunctionKind kind = ast::FunctionKind::Freestanding; ///< What it is to its container.
    ast::Asyncness asyncness = ast::Asyncness::Sync;          ///< Whether it is `async`.
    std::optional<TypeId> resource; ///< The resource of a method, static function or constructor.
    std::vector<std::pair<std::string, TypeId>>
        params;                    ///< Its parameters, without a method's implicit `self`.
    std::optional<TypeId> result;  ///< Its result type; none for no result.
    Gate gate;                     ///< Its effective gate.
    std::string docs;              ///< Its doc comments.
    text::SourcePosition position; ///< Where it is declared.
};

/// A resolved interface: a package's named one, or a world's inline one.
struct Interface
{
    std::string name;                   ///< Its name; for an inline interface, its import or export name.
    std::optional<PackageName> package; ///< Its package; none for an inline interface.
    std::optional<WorldId> world;       ///< The world an inline interface belongs to.
    std::vector<TypeId> types; ///< Its named types, those `use` brings in included, in declaration order.
    std::vector<FunctionId> functions; ///< Its freestanding functions, in declaration order.
    std::vector<InterfaceId> uses;     ///< The interfaces its `use` items name, each once, in order.
    Gate gate;                         ///< Its effective gate.
    std::string docs;                  ///< Its doc comments.
};

/// Whether a world entry is imported or exported.
enum class Direction : uint8_t
{
    Import,
    Export,
};

/// A world entry's key by a plain name: named imports and exports, named functions, a world's types.
struct PlainName
{
    std::string name; ///< The name.
    auto operator<=>(PlainName const&) const = default;
};

/// A world entry's key, as wit-parser keys them: an interface key de-duplicates (the same interface
/// imported twice is one entry); a plain name conflicts (`DuplicateName`).
using WorldKey = std::variant<PlainName, InterfaceId>;

/// What a world entry imports or exports.
enum class EntryKind : uint8_t
{
    Interface, ///< An interface: WorldEntryItem::id is an InterfaceId.
    Function,  ///< A function: a FunctionId.
    Type,      ///< A type: a TypeId.
};

/// What a world entry imports or exports: its kind and its id among the graph's of that kind. Not a
/// variant of the ids, which are all one integer type.
struct WorldEntryItem
{
    EntryKind kind = EntryKind::Interface; ///< Which ids @ref id is one of.
    uint32_t id = 0;                       ///< The id.

    /// Items are equal when their kinds and ids are.
    bool operator==(WorldEntryItem const&) const = default;
};

/// One entry of a world.
struct WorldEntry
{
    Direction direction = Direction::Import; ///< Imported or exported.
    WorldKey key;                            ///< Its key.
    WorldEntryItem item;                     ///< What it imports or exports.
};

/// A resolved world, its includes elaborated: every entry is its own or an included world's, and every
/// interface an entry's interface uses is imported too, before it, unless the world exports it.
struct World
{
    std::string name;                ///< Its name.
    PackageName package;             ///< Its package.
    std::vector<WorldEntry> entries; ///< Its entries, in elaboration order.
    Gate gate;                       ///< Its effective gate.
    std::string docs;                ///< Its doc comments.
};

/// A resolved package graph: every package's interfaces, worlds, functions and types, their names
/// resolved, `use` and `include` elaborated, and `@unstable` items not enabled dropped.
class Resolve
{
  public:
    /// The world a qualified name names: `namespace:package/world`, with `@version` when the package
    /// has one.
    /// @param qualified The name.
    /// @return The world, or nothing.
    [[nodiscard]] std::optional<WorldId> findWorld(std::string_view qualified) const;

    /// The interface a qualified name names, as findWorld() names worlds.
    [[nodiscard]] std::optional<InterfaceId> findInterface(std::string_view qualified) const;

    /// The type an id names.
    [[nodiscard]] Type const& typeAt(TypeId id) const { return _types.at(id); }

    /// The function an id names.
    [[nodiscard]] Function const& functionAt(FunctionId id) const { return _functions.at(id); }

    /// The interface an id names.
    [[nodiscard]] Interface const& interfaceAt(InterfaceId id) const { return _interfaces.at(id); }

    /// The world an id names.
    [[nodiscard]] World const& worldAt(WorldId id) const { return _worlds.at(id); }

    /// How many interfaces, inline ones included, the graph holds.
    [[nodiscard]] std::size_t interfaceCount() const noexcept { return _interfaces.size(); }

    /// How many worlds the graph holds.
    [[nodiscard]] std::size_t worldCount() const noexcept { return _worlds.size(); }

    /// How many types the graph holds.
    [[nodiscard]] std::size_t typeCount() const noexcept { return _types.size(); }

  private:
    friend class Resolver;

    TypeTable _types;                   ///< Every type.
    std::vector<Function> _functions;   ///< Every function.
    std::vector<Interface> _interfaces; ///< Every interface, in resolution order.
    std::vector<World> _worlds;         ///< Every world, in resolution order.
};

/// Resolves a package graph: parses every file, names every package, orders the packages' interfaces
/// and worlds by their `use` and `include` edges (Kahn's algorithm; a cycle is refused), and resolves
/// each in that order, with no recursion over the input.
///
/// A versioned reference resolves only to a package of exactly that version; a version-less one to
/// the package of that name without a version, or to the only package of that name. Gates follow D2
/// of the P14a plan: an ungated item inherits its container's gate, compatibility is not enforced,
/// and an `@unstable` item whose feature @p gates does not enable is dropped, through `include` too.
/// @param packages The packages, one source each.
/// @param gates The enabled features.
/// @param limits The caps on what the graph may cost.
/// @return The graph, or the first error, positioned in its file.
[[nodiscard]] WitResult<Resolve> resolve(std::span<PackageSource const> packages,
                                         GateConfig const& gates,
                                         WitLimits const& limits);

} // namespace isoline::wit
