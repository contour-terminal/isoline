// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/wit/Ast.hpp>
#include <isoline/wit/Parser.hpp>
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/TypeTable.hpp>
#include <isoline/wit/Version.hpp>
#include <isoline/wit/WitError.hpp>
#include <isoline/wit/WitLimits.hpp>

namespace isoline::wit
{

namespace
{

    /// A primitive type's keyword and its kind.
    struct PrimitiveRow
    {
        std::string_view keyword; ///< The keyword.
        TypeKind kind;            ///< The kind it names.
    };

    constexpr auto PrimitiveRows = std::to_array<PrimitiveRow>({
        { .keyword = "bool", .kind = TypeKind::Bool },
        { .keyword = "s8", .kind = TypeKind::S8 },
        { .keyword = "u8", .kind = TypeKind::U8 },
        { .keyword = "s16", .kind = TypeKind::S16 },
        { .keyword = "u16", .kind = TypeKind::U16 },
        { .keyword = "s32", .kind = TypeKind::S32 },
        { .keyword = "u32", .kind = TypeKind::U32 },
        { .keyword = "s64", .kind = TypeKind::S64 },
        { .keyword = "u64", .kind = TypeKind::U64 },
        { .keyword = "f32", .kind = TypeKind::F32 },
        { .keyword = "f64", .kind = TypeKind::F64 },
        { .keyword = "char", .kind = TypeKind::Char },
        { .keyword = "string", .kind = TypeKind::String },
    });

    /// The kind a definition's syntax defines.
    struct DefinitionRow
    {
        ast::TypeDefinitionKind definition; ///< The syntax.
        TypeKind kind;                      ///< The resolved kind.
    };

    constexpr auto DefinitionRows = std::to_array<DefinitionRow>({
        { .definition = ast::TypeDefinitionKind::Alias, .kind = TypeKind::Alias },
        { .definition = ast::TypeDefinitionKind::Record, .kind = TypeKind::Record },
        { .definition = ast::TypeDefinitionKind::Variant, .kind = TypeKind::Variant },
        { .definition = ast::TypeDefinitionKind::Enum, .kind = TypeKind::Enum },
        { .definition = ast::TypeDefinitionKind::Flags, .kind = TypeKind::Flags },
        { .definition = ast::TypeDefinitionKind::Resource, .kind = TypeKind::Resource },
    });

    /// The structural kind of a type expression's syntax, for those that are not names.
    struct ExpressionRow
    {
        ast::TypeExpressionKind expression; ///< The syntax.
        TypeKind kind;                      ///< The resolved kind.
    };

    constexpr auto ExpressionRows = std::to_array<ExpressionRow>({
        { .expression = ast::TypeExpressionKind::List, .kind = TypeKind::List },
        { .expression = ast::TypeExpressionKind::Option, .kind = TypeKind::Option },
        { .expression = ast::TypeExpressionKind::Result, .kind = TypeKind::Result },
        { .expression = ast::TypeExpressionKind::Tuple, .kind = TypeKind::Tuple },
        { .expression = ast::TypeExpressionKind::Future, .kind = TypeKind::Future },
        { .expression = ast::TypeExpressionKind::Stream, .kind = TypeKind::Stream },
        { .expression = ast::TypeExpressionKind::Own, .kind = TypeKind::Own },
        { .expression = ast::TypeExpressionKind::Borrow, .kind = TypeKind::Borrow },
        { .expression = ast::TypeExpressionKind::Map, .kind = TypeKind::Map },
        { .expression = ast::TypeExpressionKind::ErrorContext, .kind = TypeKind::ErrorContext },
    });

    /// What a top-level item of a package is.
    enum class ItemKind : uint8_t
    {
        Interface,
        World,
    };

    /// Whether an item survives its gate.
    enum class Presence : uint8_t
    {
        Dropped, ///< An `@unstable` item whose feature is not enabled.
        Present,
    };

    /// The text of a package name, as errors and lookups spell it.
    [[nodiscard]] std::string toString(PackageName const& name)
    {
        auto text = name.packageNamespace + ":" + name.name;
        if (name.version)
            text += "@" + wit::toString(*name.version);
        return text;
    }

    /// The key strong uniqueness compares a name under (the component model's "strongly-unique", as P11's
    /// validate/Names.hpp): hyphens dropped, ASCII letters lowered (WIT identifiers are ASCII).
    [[nodiscard]] std::string folded(std::string_view name)
    {
        auto text = std::string {};
        for (auto const c: name)
            if (c != '-')
                text.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
        return text;
    }

    /// Names that must be strongly unique (folded()): fields, cases, parameters, a resource's functions.
    class LabelSet
    {
      public:
        /// Adds @p name.
        /// @return Whether no name of the set equals it ignoring case.
        [[nodiscard]] bool insert(std::string_view name) { return _names.insert(folded(name)).second; }

      private:
        std::set<std::string> _names;
    };

    /// The kinds a map's key may be (the component model's `map<K, V>`): the integers, `bool`, `char` and
    /// `string`.
    constexpr auto MapKeyKinds = std::to_array<TypeKind>({ TypeKind::Bool,
                                                           TypeKind::S8,
                                                           TypeKind::U8,
                                                           TypeKind::S16,
                                                           TypeKind::U16,
                                                           TypeKind::S32,
                                                           TypeKind::U32,
                                                           TypeKind::S64,
                                                           TypeKind::U64,
                                                           TypeKind::Char,
                                                           TypeKind::String });

    /// What a type expression requires of the type it names.
    enum class TypeRequirement : uint8_t
    {
        Resource, ///< `own<T>` and `borrow<T>`: T is a resource.
        MapKey,   ///< `map<K, V>`: K is of MapKeyKinds.
    };

    /// The most flags a `flags` type may have at the component model's pin.
    constexpr auto MaxFlags = std::size_t { 32 };

    /// A gate as an item inherits it: its own when it has one, else its container's.
    [[nodiscard]] Gate effectiveGate(Gate const& own, Gate const& container)
    {
        return own.kind == GateKind::None && !own.deprecated ? container : own;
    }

} // namespace

/// Resolves a package graph into a Resolve: one instance per call of resolve().
class Resolver
{
  public:
    Resolver(GateConfig const& gates, WitLimits const& limits): _gates { gates }, _limits { limits } {}

    [[nodiscard]] WitResult<Resolve> run(std::span<PackageSource const> packages)
    {
        if (auto read = readPackages(packages); !read)
            return std::unexpected { std::move(read.error()) };
        if (auto edges = collectEdges(); !edges)
            return std::unexpected { std::move(edges.error()) };
        auto order = topologicalOrder();
        if (!order)
            return std::unexpected { std::move(order.error()) };
        for (auto const index: *order)
        {
            auto& item = _items[index];
            if (item.kind == ItemKind::Interface)
            {
                auto const& piece = _pieces[item.piece];
                auto interface = resolveInterface(*item.interface,
                                                  item.gate,
                                                  piece.document,
                                                  _packages[piece.package].name,
                                                  std::nullopt,
                                                  item.piece);
                if (!interface)
                    return std::unexpected { std::move(interface.error()) };
                item.resolved = *interface;
            }
            else
            {
                auto world = resolveWorld(item);
                if (!world)
                    return std::unexpected { std::move(world.error()) };
                item.resolved = *world;
            }
        }
        if (auto deep = refuseDeepTypes(); !deep)
            return std::unexpected { std::move(deep.error()) };
        if (auto checked = checkFunctionResults(); !checked)
            return std::unexpected { std::move(checked.error()) };
        return std::move(_resolve);
    }

  private:
    /// One package: its name and its top-level items by name.
    struct Package
    {
        PackageName name;                              ///< Its name.
        std::map<std::string, std::size_t> interfaces; ///< Its interfaces' items.
        std::map<std::string, std::size_t> worlds;     ///< Its worlds' items.
    };

    /// A part of a package written in one place: a file's own items, or a nested package's.
    struct Piece
    {
        std::size_t package = 0;                    ///< The package.
        std::size_t document = 0;                   ///< The file.
        ast::PackageItems const* items = nullptr;   ///< Its items.
        std::map<std::string, std::size_t> aliases; ///< The interfaces its top-level `use` items name.
    };

    /// A top-level interface or world, to be ordered and resolved.
    struct Item
    {
        ItemKind kind = ItemKind::Interface;       ///< What it is.
        std::size_t piece = 0;                     ///< Where it is written.
        ast::Interface const* interface = nullptr; ///< The interface's syntax.
        ast::World const* world = nullptr;         ///< The world's syntax.
        Gate gate;                                 ///< Its effective gate.
        Presence presence = Presence::Present;     ///< Whether its gate keeps it.
        std::vector<std::size_t> dependencies;     ///< The items it names, which resolve first.
        uint32_t resolved = 0;                     ///< Its InterfaceId or WorldId, once resolved.
    };

    /// The names a type expression may name: an interface's or a world's.
    using Scope = std::map<std::string, TypeId>;

    // ---- errors --------------------------------------------------------------------------------------

    [[nodiscard]] WitError error(WitErrorCode code,
                                 std::size_t document,
                                 text::SourcePosition position,
                                 std::string subject) const
    {
        return WitError { .code = code,
                          .file = _documents.at(document).file,
                          .position = position,
                          .subject = std::move(subject) };
    }

    [[nodiscard]] Presence presenceOf(Gate const& gate) const
    {
        if (gate.kind != GateKind::Unstable)
            return Presence::Present;
        return std::ranges::contains(_gates.enabledFeatures, gate.feature) ? Presence::Present
                                                                           : Presence::Dropped;
    }

    // ---- reading -------------------------------------------------------------------------------------

    /// What the files parsed so far hold together, against the graph's caps.
    struct GraphUse
    {
        std::size_t sourceBytes = 0; ///< Their bytes (WitLimits::maxGraphSourceBytes).
        uint32_t items = 0;          ///< Their syntax nodes (WitLimits::maxGraphItems).
    };

    /// Parses @p file into _documents, counting it in @p graph: refused past the graph's caps.
    [[nodiscard]] WitResult<void> parseFile(SourceFile const& file, GraphUse& graph)
    {
        graph.sourceBytes += file.text.size();
        if (graph.sourceBytes > _limits.maxGraphSourceBytes)
            return std::unexpected { WitError { .code = WitErrorCode::SourceTooLarge,
                                                .file = file.path,
                                                .position = {},
                                                .subject = "the package graph: more than "
                                                           + std::to_string(_limits.maxGraphSourceBytes)
                                                           + " bytes" } };
        // A file may hold no more nodes than the graph has left: it is refused while it is parsed.
        auto fileLimits = _limits;
        fileLimits.maxItems = std::min(_limits.maxItems, _limits.maxGraphItems - graph.items);
        auto document = parseDocument(file.path, file.text, fileLimits);
        if (!document)
            return std::unexpected { std::move(document.error()) };
        graph.items += document->itemCount;
        _documents.push_back(std::move(*document));
        return {};
    }

    /// Parses every file and names every package and every top-level item.
    [[nodiscard]] WitResult<void> readPackages(std::span<PackageSource const> packages)
    {
        // Every source names at least one package, its own or the nested ones of files that declare none
        // (else it is refused below), so a graph of more sources than packages allowed cannot resolve:
        // refused before any file is parsed, rather than after parsing them all.
        if (packages.size() > _limits.maxPackages)
            return std::unexpected { WitError { .code = WitErrorCode::TooManyPackages,
                                                .file = {},
                                                .position = {},
                                                .subject = std::to_string(packages.size()) + " packages" } };
        auto files = std::size_t { 0 };
        auto graph = GraphUse {};
        for (auto const& source: packages)
        {
            files += source.files.size();
            if (files > _limits.maxFiles)
                return std::unexpected { WitError { .code = WitErrorCode::TooManyFiles,
                                                    .file = {},
                                                    .position = {},
                                                    .subject = std::to_string(files) + " files" } };
            auto const firstDocument = _documents.size();
            for (auto const& file: source.files)
                if (auto parsed = parseFile(file, graph); !parsed)
                    return parsed;
            // The directory's package: every file that declares one declares the same.
            auto name = std::optional<PackageName> {};
            for (auto const index: std::views::iota(firstDocument, _documents.size()))
            {
                auto const& declared = _documents[index].package;
                if (!declared)
                    continue;
                if (name && toString(*name) != toString(*declared))
                    return std::unexpected { error(WitErrorCode::DuplicateName,
                                                   index,
                                                   {},
                                                   toString(*declared) + " and " + toString(*name)
                                                       + " declared in one package") };
                name = *declared;
            }
            auto const hasItems = std::ranges::any_of(
                std::views::iota(firstDocument, _documents.size()), [this](std::size_t index) {
                    auto const& items = _documents[index].items;
                    return !items.interfaces.empty() || !items.worlds.empty() || !items.topLevelUses.empty();
                });
            auto const hasNested = std::ranges::any_of(
                std::views::iota(firstDocument, _documents.size()),
                [this](std::size_t index) { return !_documents[index].nestedPackages.empty(); });
            if (!name && (hasItems || !hasNested))
                return std::unexpected { error(
                    WitErrorCode::UnknownName, firstDocument, {}, "no package declaration") };
            auto package = std::optional<std::size_t> {};
            if (name)
            {
                auto added = addPackage(*name, firstDocument);
                if (!added)
                    return std::unexpected { std::move(added.error()) };
                package = *added;
            }
            for (auto const index: std::views::iota(firstDocument, _documents.size()))
            {
                if (package)
                    if (auto piece = addPiece(*package, index, _documents[index].items); !piece)
                        return std::unexpected { std::move(piece.error()) };
                for (auto const& nested: _documents[index].nestedPackages)
                {
                    auto nestedPackage = addPackage(nested.name, index);
                    if (!nestedPackage)
                        return std::unexpected { std::move(nestedPackage.error()) };
                    if (auto piece = addPiece(*nestedPackage, index, nested.items); !piece)
                        return std::unexpected { std::move(piece.error()) };
                }
            }
        }
        return {};
    }

    [[nodiscard]] WitResult<std::size_t> addPackage(PackageName const& name, std::size_t document)
    {
        auto const text = toString(name);
        if (std::ranges::any_of(_packages,
                                [&text](Package const& package) { return toString(package.name) == text; }))
            return std::unexpected { error(WitErrorCode::DuplicateName, document, {}, "package " + text) };
        if (_packages.size() >= _limits.maxPackages)
            return std::unexpected { error(WitErrorCode::TooManyPackages, document, {}, text) };
        _packages.push_back(Package { .name = name, .interfaces = {}, .worlds = {} });
        return _packages.size() - 1;
    }

    [[nodiscard]] WitResult<void> addPiece(std::size_t package,
                                           std::size_t document,
                                           ast::PackageItems const& items)
    {
        auto const pieceIndex = _pieces.size();
        _pieces.push_back(Piece { .package = package, .document = document, .items = &items, .aliases = {} });
        for (auto const& interface: items.interfaces)
        {
            if (auto added = addItem(
                    ItemKind::Interface, pieceIndex, interface.name, interface.gate, interface.position);
                !added)
                return std::unexpected { std::move(added.error()) };
            _items.back().interface = &interface;
        }
        for (auto const& world: items.worlds)
        {
            if (auto added = addItem(ItemKind::World, pieceIndex, world.name, world.gate, world.position);
                !added)
                return std::unexpected { std::move(added.error()) };
            _items.back().world = &world;
        }
        return {};
    }

    [[nodiscard]] WitResult<void> addItem(ItemKind kind,
                                          std::size_t piece,
                                          std::string const& name,
                                          Gate const& gate,
                                          text::SourcePosition position)
    {
        auto& package = _packages[_pieces[piece].package];
        auto& names = kind == ItemKind::Interface ? package.interfaces : package.worlds;
        if (package.interfaces.contains(name) || package.worlds.contains(name))
            return std::unexpected { error(
                WitErrorCode::DuplicateName, _pieces[piece].document, position, name) };
        names.emplace(name, _items.size());
        _items.push_back(Item { .kind = kind,
                                .piece = piece,
                                .interface = nullptr,
                                .world = nullptr,
                                .gate = gate,
                                .presence = presenceOf(gate),
                                .dependencies = {},
                                .resolved = 0 });
        return {};
    }

    // ---- names and edges -----------------------------------------------------------------------------

    /// The item a path names, seen from a piece.
    [[nodiscard]] WitResult<std::size_t> findItem(ast::UsePath const& path, std::size_t piece, ItemKind kind)
    {
        auto const& from = _pieces[piece];
        auto const unknown = [&] {
            auto subject = path.package ? toString(*path.package) + "/" + path.name : path.name;
            return std::unexpected { error(
                WitErrorCode::UnknownName, from.document, path.position, std::move(subject)) };
        };
        auto const* package = &_packages[from.package];
        if (path.package)
        {
            auto const exact = std::ranges::find_if(_packages, [&path](Package const& candidate) {
                return candidate.name.packageNamespace == path.package->packageNamespace
                       && candidate.name.name == path.package->name
                       && candidate.name.version == path.package->version;
            });
            // A path without a version names the unversioned package only, as wit-parser 0.264 has it
            // (its unversioned-dep test): never a versioned one, even the only one of that name.
            if (exact == _packages.end())
                return unknown();
            package = &*exact;
        }
        else if (kind == ItemKind::Interface)
        {
            if (auto const alias = from.aliases.find(path.name); alias != from.aliases.end())
                return alias->second;
        }
        auto const& names = kind == ItemKind::Interface ? package->interfaces : package->worlds;
        auto const found = names.find(path.name);
        if (found == names.end() || _items[found->second].presence == Presence::Dropped)
            return unknown();
        return found->second;
    }

    /// Resolves the pieces' top-level `use` aliases.
    [[nodiscard]] WitResult<void> collectAliases()
    {
        for (auto const pieceIndex: std::views::iota(std::size_t { 0 }, _pieces.size()))
            for (auto const& use: _pieces[pieceIndex].items->topLevelUses)
            {
                if (presenceOf(use.gate) == Presence::Dropped)
                    continue;
                auto target = findItem(use.path, pieceIndex, ItemKind::Interface);
                if (!target)
                    return std::unexpected { std::move(target.error()) };
                auto const local = use.as.value_or(use.path.name);
                auto const& items = *_pieces[pieceIndex].items;
                auto const shadows = std::ranges::contains(items.interfaces, local, &ast::Interface::name)
                                     || std::ranges::contains(items.worlds, local, &ast::World::name);
                if (shadows || !_pieces[pieceIndex].aliases.emplace(local, *target).second)
                    return std::unexpected { error(
                        WitErrorCode::DuplicateName, _pieces[pieceIndex].document, use.position, local) };
            }
        return {};
    }

    /// Adds the interfaces an interface's `use` items name to an item's dependencies.
    [[nodiscard]] WitResult<void> addInterfaceUses(Item& item,
                                                   ast::Interface const& interface,
                                                   Gate const& container)
    {
        for (auto const& use: interface.uses)
        {
            if (presenceOf(effectiveGate(use.gate, container)) == Presence::Dropped)
                continue;
            auto target = findItem(use.path, item.piece, ItemKind::Interface);
            if (!target)
                return std::unexpected { std::move(target.error()) };
            item.dependencies.push_back(*target);
        }
        return {};
    }

    /// The path a world item names, if any: an import's, an export's, an include's or a use's.
    [[nodiscard]] static ast::UsePath const* pathOf(ast::WorldItem const& worldItem) noexcept
    {
        if (worldItem.path)
            return &*worldItem.path;
        if (worldItem.use)
            return &worldItem.use->path;
        return nullptr;
    }

    /// Adds the interfaces and worlds a world's items name to its dependencies.
    [[nodiscard]] WitResult<void> addWorldDependencies(Item& item)
    {
        for (auto const& worldItem: item.world->items)
        {
            auto const gate = effectiveGate(worldItem.gate, item.gate);
            if (presenceOf(gate) == Presence::Dropped)
                continue;
            if (worldItem.inlineInterface)
            {
                if (auto added = addInterfaceUses(item, *worldItem.inlineInterface, gate); !added)
                    return added;
                continue;
            }
            auto const* path = pathOf(worldItem);
            if (!path)
                continue;
            auto const kind =
                worldItem.kind == ast::WorldItemKind::Include ? ItemKind::World : ItemKind::Interface;
            auto target = findItem(*path, item.piece, kind);
            if (!target)
                return std::unexpected { std::move(target.error()) };
            item.dependencies.push_back(*target);
        }
        return {};
    }

    /// Resolves the pieces' top-level `use` aliases, then every item's dependencies.
    [[nodiscard]] WitResult<void> collectEdges()
    {
        if (auto aliases = collectAliases(); !aliases)
            return aliases;
        for (auto& item: _items)
        {
            if (item.presence == Presence::Dropped)
                continue;
            auto added = item.kind == ItemKind::Interface ? addInterfaceUses(item, *item.interface, item.gate)
                                                          : addWorldDependencies(item);
            if (!added)
                return added;
        }
        return {};
    }

    /// The items in an order where each comes after the items it names (Kahn's algorithm).
    [[nodiscard]] WitResult<std::vector<std::size_t>> topologicalOrder()
    {
        auto dependents = std::vector<std::vector<std::size_t>>(_items.size());
        auto waiting = std::vector<std::size_t>(_items.size(), 0);
        for (auto const index: std::views::iota(std::size_t { 0 }, _items.size()))
            for (auto const dependency: _items[index].dependencies)
            {
                dependents[dependency].push_back(index);
                ++waiting[index];
            }
        auto ready = std::deque<std::size_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, _items.size()))
            if (waiting[index] == 0 && _items[index].presence == Presence::Present)
                ready.push_back(index);
        auto order = std::vector<std::size_t> {};
        while (!ready.empty())
        {
            auto const index = ready.front();
            ready.pop_front();
            order.push_back(index);
            for (auto const dependent: dependents[index])
                if (--waiting[dependent] == 0)
                    ready.push_back(dependent);
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, _items.size()))
        {
            if (waiting[index] == 0 || _items[index].presence == Presence::Dropped)
                continue;
            auto const& item = _items[index];
            auto const blocking =
                std::ranges::find_if(item.dependencies, [&](std::size_t d) { return waiting[d] != 0; });
            auto const nameOf = [](Item const& of) {
                return of.kind == ItemKind::Interface ? of.interface->name : of.world->name;
            };
            auto const position =
                item.kind == ItemKind::Interface ? item.interface->position : item.world->position;
            auto subject = nameOf(item) + " -> "
                           + (blocking != item.dependencies.end() ? nameOf(_items[*blocking]) : nameOf(item));
            return std::unexpected { error(
                WitErrorCode::Cycle, _pieces[item.piece].document, position, std::move(subject)) };
        }
        return order;
    }

    // ---- types ---------------------------------------------------------------------------------------

    /// A requirement of a type expression on the type it names, kept until that type is known.
    struct TypeCheck
    {
        TypeRequirement requirement = TypeRequirement::Resource; ///< What is required.
        TypeId subject {};                                       ///< The type it is required of.
        std::size_t document = 0;                                ///< The expression's file.
        text::SourcePosition position {};                        ///< The expression's position.
        std::string name;                                        ///< The name the expression wrote.
    };

    /// Checks @p check now.
    /// @return Nothing; or the requirement's refusal.
    [[nodiscard]] WitResult<void> check(TypeCheck const& check) const
    {
        auto const kind = _resolve._types.at(underlying(check.subject)).kind;
        switch (check.requirement)
        {
            case TypeRequirement::Resource:
                if (kind != TypeKind::Resource)
                    return std::unexpected { error(WitErrorCode::TypeMismatch,
                                                   check.document,
                                                   check.position,
                                                   check.name + " is not a resource") };
                break;
            case TypeRequirement::MapKey:
                if (!std::ranges::contains(MapKeyKinds, kind))
                    return std::unexpected { error(WitErrorCode::InvalidType,
                                                   check.document,
                                                   check.position,
                                                   "a map key of that type") };
                break;
        }
        return {};
    }

    /// Checks @p check now, or, when its subject is an alias declared later in the scope being filled (not
    /// filled yet), once every type of the scope is (fillTypeSlots()): WIT's types may be written in any
    /// order.
    /// @return Nothing; or the requirement's refusal.
    [[nodiscard]] WitResult<void> checkOrDefer(TypeCheck check)
    {
        auto const& subject = _resolve._types.at(underlying(check.subject));
        if (subject.kind == TypeKind::Alias && subject.children.empty())
        {
            _deferredChecks.push_back(std::move(check));
            return {};
        }
        return this->check(check);
    }

    /// Follows aliases to the type they name.
    [[nodiscard]] TypeId underlying(TypeId id) const
    {
        auto steps = std::size_t { 0 };
        // An alias not filled yet has no child: it is taken for what it is, not followed.
        while (_resolve._types.at(id).kind == TypeKind::Alias && !_resolve._types.at(id).children.empty()
               && steps++ < _resolve._types.size())
            id = _resolve._types.at(id).children.front();
        return id;
    }

    /// Resolves one type expression of a document against a scope, with an explicit post-order stack.
    [[nodiscard]] WitResult<TypeId> resolveExpression(ast::TypeExpressionId root,
                                                      std::size_t document,
                                                      Scope const& scope)
    {
        auto const& expressions = _documents[document].typeExpressions;
        struct Frame
        {
            ast::TypeExpressionId expression; ///< The expression.
            std::size_t nextChild;            ///< How many of its children are resolved.
        };
        auto stack = std::vector<Frame> { Frame { .expression = root, .nextChild = 0 } };
        auto resolved = std::vector<TypeId> {};
        // The root is resolved last (post-order): kept apart, so as not to read it back from `resolved`,
        // which GCC 14's release build takes for a null dereference (-Werror=null-dereference).
        auto last = TypeId {};
        while (!stack.empty())
        {
            auto& frame = stack.back();
            auto const& expression = expressions.at(frame.expression);
            if (frame.nextChild < expression.children.size())
            {
                auto const child = expression.children[frame.nextChild++];
                stack.push_back(Frame { .expression = child, .nextChild = 0 });
                continue;
            }
            auto const childCount = expression.children.size();
            auto children =
                std::vector<TypeId>(resolved.end() - static_cast<std::ptrdiff_t>(childCount), resolved.end());
            resolved.resize(resolved.size() - childCount);
            auto type = resolveNode(expression, std::move(children), document, scope);
            if (!type)
                return type;
            last = *type;
            resolved.push_back(last);
            stack.pop_back();
        }
        return last;
    }

    /// Resolves one type expression whose children are resolved.
    [[nodiscard]] WitResult<TypeId> resolveNode(ast::TypeExpression const& expression,
                                                std::vector<TypeId> children,
                                                std::size_t document,
                                                Scope const& scope)
    {
        auto const named = [&]() -> WitResult<TypeId> {
            auto const found = scope.find(expression.name);
            if (found == scope.end())
                return std::unexpected { error(
                    WitErrorCode::UnknownName, document, expression.position, expression.name) };
            return found->second;
        };
        auto type = Type {};
        type.position = expression.position;
        switch (expression.kind)
        {
            case ast::TypeExpressionKind::Primitive:
                type.kind = std::ranges::find(PrimitiveRows, expression.name, &PrimitiveRow::keyword)->kind;
                return _resolve._types.intern(std::move(type));
            case ast::TypeExpressionKind::Named: return named();
            case ast::TypeExpressionKind::Own:
            case ast::TypeExpressionKind::Borrow: {
                auto resource = named();
                if (!resource)
                    return resource;
                if (auto checked = checkOrDefer(TypeCheck { .requirement = TypeRequirement::Resource,
                                                            .subject = *resource,
                                                            .document = document,
                                                            .position = expression.position,
                                                            .name = expression.name });
                    !checked)
                    return std::unexpected { std::move(checked.error()) };
                type.children = { *resource };
                break;
            }
            case ast::TypeExpressionKind::List:
                if (expression.fixedLength)
                    return std::unexpected { error(WitErrorCode::UnsupportedFeature,
                                                   document,
                                                   expression.position,
                                                   "fixed-length lists") };
                type.children = std::move(children);
                break;
            case ast::TypeExpressionKind::Result: {
                auto const shape = expression.resultShape;
                auto const hasOk = shape == ast::ResultShape::OkOnly || shape == ast::ResultShape::OkAndError;
                auto const hasError =
                    shape == ast::ResultShape::ErrorOnly || shape == ast::ResultShape::OkAndError;
                auto next = children.begin();
                type.payloads = { hasOk ? std::optional { *next++ } : std::nullopt,
                                  hasError ? std::optional { *next } : std::nullopt };
                break;
            }
            case ast::TypeExpressionKind::Future:
            case ast::TypeExpressionKind::Stream:
                type.payloads = { children.empty() ? std::nullopt : std::optional { children.front() } };
                break;
            case ast::TypeExpressionKind::Map:
                if (auto checked = checkOrDefer(TypeCheck { .requirement = TypeRequirement::MapKey,
                                                            .subject = children.front(),
                                                            .document = document,
                                                            .position = expression.position,
                                                            .name = {} });
                    !checked)
                    return std::unexpected { std::move(checked.error()) };
                type.children = std::move(children);
                break;
            case ast::TypeExpressionKind::Option:
            case ast::TypeExpressionKind::Tuple:
            case ast::TypeExpressionKind::ErrorContext: type.children = std::move(children); break;
        }
        type.kind = std::ranges::find(ExpressionRows, expression.kind, &ExpressionRow::expression)->kind;
        auto const id = _resolve._types.intern(std::move(type));
        _depthChecks.push_back(DepthCheck { .type = id, .document = document });
        return id;
    }

    /// Brings the names of a `use` into a scope, as aliases owned by the interface or world using them.
    [[nodiscard]] WitResult<void> resolveUse(ast::Use const& use,
                                             std::size_t document,
                                             InterfaceId target,
                                             Scope& scope,
                                             std::optional<InterfaceId> owner,
                                             std::optional<WorldId> world,
                                             std::vector<TypeId>& types)
    {
        auto const& targetScope = _scopes.at(target);
        for (auto const& name: use.names)
        {
            auto const found = targetScope.find(name.name);
            if (found == targetScope.end())
                return std::unexpected { error(
                    WitErrorCode::UnknownName, document, name.position, name.name) };
            auto const local = name.as.value_or(name.name);
            if (scope.contains(local))
                return std::unexpected { error(WitErrorCode::DuplicateName, document, name.position, local) };
            auto alias = Type {};
            alias.kind = TypeKind::Alias;
            alias.name = local;
            alias.owner = owner;
            alias.world = world;
            alias.children = { found->second };
            alias.position = name.position;
            auto const id = _resolve._types.add(std::move(alias));
            _depthChecks.push_back(DepthCheck { .type = id, .document = document });
            scope.emplace(local, id);
            types.push_back(id);
        }
        return {};
    }

    /// Adds a slot for each type definition, so that definitions may name each other in any order.
    [[nodiscard]] WitResult<std::vector<std::pair<ast::TypeDefinition const*, TypeId>>> addTypeSlots(
        std::span<ast::TypeDefinition const* const> definitions,
        Gate const& container,
        std::size_t document,
        Scope& scope,
        std::optional<InterfaceId> owner,
        std::optional<WorldId> world,
        std::vector<TypeId>& types)
    {
        auto slots = std::vector<std::pair<ast::TypeDefinition const*, TypeId>> {};
        for (auto const* definition: definitions)
        {
            auto const gate = effectiveGate(definition->gate, container);
            if (presenceOf(gate) == Presence::Dropped)
                continue;
            if (scope.contains(definition->name))
                return std::unexpected { error(
                    WitErrorCode::DuplicateName, document, definition->position, definition->name) };
            auto type = Type {};
            type.kind = std::ranges::find(DefinitionRows, definition->kind, &DefinitionRow::definition)->kind;
            type.name = definition->name;
            type.owner = owner;
            type.world = world;
            type.gate = gate;
            type.docs = definition->docs;
            type.position = definition->position;
            auto const id = _resolve._types.add(std::move(type));
            _depthChecks.push_back(DepthCheck { .type = id, .document = document });
            scope.emplace(definition->name, id);
            types.push_back(id);
            slots.emplace_back(definition, id);
        }
        return slots;
    }

    /// A type to hold to WitLimits::maxTypeNesting once every type is filled, and the file that writes it.
    struct DepthCheck
    {
        TypeId type {};           ///< The type.
        std::size_t document = 0; ///< The file that writes it.
    };

    /// How a type adds to the depth of the deepest type it names directly (wit-parser's check_type_depth).
    enum class DepthStep : uint8_t
    {
        None, ///< A primitive, which wit-parser holds as no type definition: none deep.
        Same, ///< An alias of an anonymous type: one definition with it in wit-parser, as deep as it.
        One,  ///< Any other type: one deeper.
    };

    [[nodiscard]] DepthStep depthStepOf(Type const& type) const
    {
        if (type.kind == TypeKind::ErrorContext
            || std::ranges::contains(PrimitiveRows, type.kind, &PrimitiveRow::kind))
            return DepthStep::None;
        if (type.kind == TypeKind::Alias && !type.children.empty())
        {
            auto const& target = _resolve._types.at(type.children.front());
            if (target.name.empty() && depthStepOf(target) == DepthStep::One)
                return DepthStep::Same;
        }
        return DepthStep::One;
    }

    /// The types a type names directly, for its depth: its children and present payloads; a resource's
    /// functions are not part of it.
    [[nodiscard]] static std::vector<TypeId> depthPartsOf(Type const& type)
    {
        auto parts = type.children;
        for (auto const& payload: type.payloads)
            if (payload)
                parts.push_back(*payload);
        return parts;
    }

    /// How deep a type is, through named types and aliases: one deeper than the deepest type it names
    /// directly (DepthStep), with an explicit stack.
    /// @param root The type.
    /// @param depths The depths known so far, by TypeId; unknown ones are the maximum value.
    /// @return Its depth; or none when it is WitLimits::maxTypeNesting deep or deeper.
    [[nodiscard]] std::optional<uint32_t> depthOf(TypeId root, std::vector<uint32_t>& depths) const
    {
        constexpr auto Unknown = std::numeric_limits<uint32_t>::max();
        struct Frame
        {
            TypeId type;               ///< The type.
            DepthStep step;            ///< What it adds.
            std::vector<TypeId> parts; ///< The types it names directly.
            std::size_t next;          ///< How many of them are measured.
            uint32_t deepest;          ///< The deepest of them so far.
            uint32_t onPath; ///< The types adding one from the root to it: no more than root's depth.
        };
        auto const frameOf = [this](TypeId type, uint32_t above) {
            auto const& of = _resolve._types.at(type);
            auto const step = depthStepOf(of);
            return Frame { .type = type,
                           .step = step,
                           .parts = depthPartsOf(of),
                           .next = 0,
                           .deepest = 0,
                           .onPath = above + (step == DepthStep::One ? 1U : 0U) };
        };
        if (depths.at(root) != Unknown)
            return depths[root] < _limits.maxTypeNesting ? std::optional { depths[root] } : std::nullopt;
        auto stack = std::vector<Frame> { frameOf(root, 0) };
        while (!stack.empty())
        {
            auto& frame = stack.back();
            if (frame.onPath >= _limits.maxTypeNesting)
                return std::nullopt;
            if (frame.next < frame.parts.size())
            {
                auto const part = frame.parts[frame.next++];
                if (depths.at(part) != Unknown)
                    frame.deepest = std::max(frame.deepest, depths[part]);
                else
                    stack.push_back(frameOf(part, frame.onPath));
                continue;
            }
            auto depth = uint32_t { 0 };
            switch (frame.step)
            {
                case DepthStep::None: break;
                case DepthStep::Same: depth = frame.deepest; break;
                case DepthStep::One: depth = frame.deepest + 1; break;
            }
            depths[frame.type] = depth;
            if (depth >= _limits.maxTypeNesting)
                return std::nullopt;
            stack.pop_back();
            if (!stack.empty())
                stack.back().deepest = std::max(stack.back().deepest, depth);
        }
        return depths[root];
    }

    /// Refuses a type WitLimits::maxTypeNesting deep or deeper, counting named types and aliases
    /// (wit-parser's MAX_TYPE_DEPTH), the first in the order the types were written.
    [[nodiscard]] WitResult<void> refuseDeepTypes() const
    {
        auto depths = std::vector<uint32_t>(_resolve._types.size(), std::numeric_limits<uint32_t>::max());
        for (auto const& [type, document]: _depthChecks)
            if (!depthOf(type, depths))
            {
                auto const& deep = _resolve._types.at(type);
                return std::unexpected { error(
                    WitErrorCode::NestingTooDeep, document, deep.position, deep.name) };
            }
        return {};
    }

    /// Fills a record's slot with its fields.
    [[nodiscard]] WitResult<void> fillRecord(ast::TypeDefinition const& definition,
                                             TypeId id,
                                             std::size_t document,
                                             Scope const& scope)
    {
        auto names = LabelSet {};
        for (auto const& field: definition.fields)
        {
            if (!names.insert(field.name))
                return std::unexpected { error(
                    WitErrorCode::DuplicateName, document, field.position, field.name) };
            auto fieldType = resolveExpression(field.type, document, scope);
            if (!fieldType)
                return std::unexpected { std::move(fieldType.error()) };
            auto& record = _resolve._types.at(id);
            record.children.push_back(*fieldType);
            record.labels.push_back(field.name);
        }
        return {};
    }

    /// Fills a variant's, an enum's or a flags type's slot with its cases.
    [[nodiscard]] WitResult<void> fillCases(ast::TypeDefinition const& definition,
                                            TypeId id,
                                            std::size_t document,
                                            Scope const& scope)
    {
        auto names = LabelSet {};
        for (auto const& item: definition.cases)
        {
            if (!names.insert(item.name))
                return std::unexpected { error(
                    WitErrorCode::DuplicateName, document, item.position, item.name) };
            auto payload = std::optional<TypeId> {};
            if (item.type)
            {
                auto resolvedPayload = resolveExpression(*item.type, document, scope);
                if (!resolvedPayload)
                    return std::unexpected { std::move(resolvedPayload.error()) };
                payload = *resolvedPayload;
            }
            auto& cases = _resolve._types.at(id);
            cases.labels.push_back(item.name);
            if (definition.kind == ast::TypeDefinitionKind::Variant)
                cases.payloads.push_back(payload);
        }
        if (definition.kind != ast::TypeDefinitionKind::Flags && definition.cases.empty())
            return std::unexpected { error(
                WitErrorCode::InvalidType, document, definition.position, "no cases in " + definition.name) };
        if (definition.kind == ast::TypeDefinitionKind::Flags && definition.cases.size() > MaxFlags)
            return std::unexpected { error(WitErrorCode::InvalidType,
                                           document,
                                           definition.position,
                                           "more than 32 flags in " + definition.name) };
        return {};
    }

    /// Fills a resource's slot with its functions, each gated by its own gate or the resource's.
    [[nodiscard]] WitResult<void> fillResource(ast::TypeDefinition const& definition,
                                               TypeId id,
                                               std::size_t document,
                                               Scope const& scope)
    {
        auto const resourceGate = _resolve._types.at(id).gate;
        auto names = LabelSet {};
        for (auto const& function: definition.functions)
        {
            auto const gate = effectiveGate(function.gate, resourceGate);
            if (presenceOf(gate) == Presence::Dropped)
                continue;
            auto const namedAfterResource = function.kind != ast::FunctionKind::Constructor
                                            && folded(function.name) == folded(definition.name);
            if (namedAfterResource || !names.insert(function.name))
                return std::unexpected { error(
                    WitErrorCode::DuplicateName, document, function.position, function.name) };
            auto resolvedFunction = resolveFunction(function, gate, document, scope, id);
            if (!resolvedFunction)
                return std::unexpected { std::move(resolvedFunction.error()) };
            _resolve._types.at(id).functions.push_back(*resolvedFunction);
        }
        return {};
    }

    /// Fills the type definitions' slots, then refuses a cycle among them (a type containing itself).
    [[nodiscard]] WitResult<void> fillTypeSlots(
        std::span<std::pair<ast::TypeDefinition const*, TypeId> const> slots,
        std::size_t document,
        Scope const& scope)
    {
        for (auto const& [definition, id]: slots)
        {
            auto filled = WitResult<void> {};
            switch (definition->kind)
            {
                case ast::TypeDefinitionKind::Alias: {
                    auto target = resolveExpression(*definition->target, document, scope);
                    if (!target)
                        return std::unexpected { std::move(target.error()) };
                    _resolve._types.at(id).children = { *target };
                    break;
                }
                case ast::TypeDefinitionKind::Record:
                    filled = fillRecord(*definition, id, document, scope);
                    break;
                case ast::TypeDefinitionKind::Variant:
                case ast::TypeDefinitionKind::Enum:
                case ast::TypeDefinitionKind::Flags:
                    filled = fillCases(*definition, id, document, scope);
                    break;
                case ast::TypeDefinitionKind::Resource:
                    filled = fillResource(*definition, id, document, scope);
                    break;
            }
            if (!filled)
                return filled;
        }
        if (auto refused = refuseContainmentCycles(slots, document); !refused)
            return refused;
        // Every type of the scope is filled now: the requirements on those declared after their user hold or
        // not.
        for (auto const& deferred: std::exchange(_deferredChecks, {}))
            if (auto checked = check(deferred); !checked)
                return checked;
        return {};
    }

    /// Refuses type definitions that contain themselves by value, directly or through each other
    /// (Kahn's algorithm over the containment edges among @p slots; handles do not contain).
    [[nodiscard]] WitResult<void> refuseContainmentCycles(
        std::span<std::pair<ast::TypeDefinition const*, TypeId> const> slots, std::size_t document)
    {
        auto indexOf = std::map<TypeId, std::size_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size()))
            indexOf.emplace(slots[index].second, index);
        auto contains = std::vector<std::set<std::size_t>>(slots.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size()))
        {
            auto const& start = _resolve._types.at(slots[index].second);
            if (start.kind == TypeKind::Resource)
                continue;
            auto pending = std::vector<TypeId> {};
            auto const pushParts = [&pending](Type const& type) {
                if (type.kind == TypeKind::Own || type.kind == TypeKind::Borrow
                    || type.kind == TypeKind::Resource)
                    return;
                pending.insert(pending.end(), type.children.begin(), type.children.end());
                for (auto const& payload: type.payloads)
                    if (payload)
                        pending.push_back(*payload);
            };
            pushParts(start);
            auto seen = std::set<TypeId> {};
            while (!pending.empty())
            {
                auto const id = pending.back();
                pending.pop_back();
                if (!seen.insert(id).second)
                    continue;
                if (auto const slot = indexOf.find(id); slot != indexOf.end())
                {
                    contains[index].insert(slot->second);
                    continue;
                }
                auto const& type = _resolve._types.at(id);
                if (type.name.empty())
                    pushParts(type);
            }
        }
        // Kahn: a definition is settled once every definition it contains is.
        auto waiting = std::vector<std::size_t>(slots.size());
        auto containedBy = std::vector<std::vector<std::size_t>>(slots.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size()))
        {
            waiting[index] = contains[index].size();
            for (auto const part: contains[index])
                containedBy[part].push_back(index);
        }
        auto ready = std::vector<std::size_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size()))
            if (waiting[index] == 0)
                ready.push_back(index);
        while (!ready.empty())
        {
            auto const index = ready.back();
            ready.pop_back();
            for (auto const container: containedBy[index])
                if (--waiting[container] == 0)
                    ready.push_back(container);
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size()))
            if (waiting[index] != 0)
            {
                auto const& definition = *slots[index].first;
                auto const blocking = std::ranges::find_if(
                    contains[index], [&](std::size_t part) { return waiting[part] != 0; });
                return std::unexpected { error(WitErrorCode::Cycle,
                                               document,
                                               definition.position,
                                               definition.name + " -> " + slots[*blocking].first->name) };
            }
        return {};
    }

    /// Resolves a function's parameters and result.
    [[nodiscard]] WitResult<FunctionId> resolveFunction(ast::Function const& syntax,
                                                        Gate const& gate,
                                                        std::size_t document,
                                                        Scope const& scope,
                                                        std::optional<TypeId> resource)
    {
        auto function = Function {};
        function.name = syntax.name;
        function.kind = syntax.kind;
        function.asyncness = syntax.asyncness;
        function.resource = resource;
        function.gate = gate;
        function.docs = syntax.docs;
        function.position = syntax.position;
        auto names = LabelSet {};
        for (auto const& param: syntax.params)
        {
            if (!names.insert(param.name))
                return std::unexpected { error(
                    WitErrorCode::DuplicateName, document, param.position, param.name) };
            auto type = resolveExpression(param.type, document, scope);
            if (!type)
                return std::unexpected { std::move(type.error()) };
            function.params.emplace_back(param.name, *type);
        }
        if (syntax.result)
        {
            auto result = resolveExpression(*syntax.result, document, scope);
            if (!result)
                return std::unexpected { std::move(result.error()) };
            function.result = *result;
        }
        _resolve._functions.push_back(std::move(function));
        _functionDocuments.push_back(document);
        return static_cast<FunctionId>(_resolve._functions.size() - 1);
    }

    /// Whether @p root holds a `borrow` at any depth, following aliases and every element (iteratively; a
    /// type seen twice is walked once, so a containment cycle refused later cannot loop).
    /// @param seen The types walked before, by earlier calls that found no borrow, so none of them holds one:
    ///        shared across calls, so that checking every function walks each type once.
    [[nodiscard]] bool holdsBorrow(TypeId root, std::set<TypeId>& seen) const
    {
        auto stack = std::vector<TypeId> { root };
        while (!stack.empty())
        {
            auto const id = stack.back();
            stack.pop_back();
            if (!seen.insert(id).second)
                continue;
            auto const& type = _resolve._types.at(id);
            if (type.kind == TypeKind::Borrow)
                return true;
            if (type.kind == TypeKind::Resource || type.kind == TypeKind::Own)
                continue;
            stack.insert(stack.end(), type.children.begin(), type.children.end());
            for (auto const& payload: type.payloads)
                if (payload)
                    stack.push_back(*payload);
        }
        return false;
    }

    /// Refuses, once every type is filled, a function result that holds a `borrow` (the component model lends
    /// borrows to calls only), and a constructor's result that is not `result<R, E>` of its own resource R.
    [[nodiscard]] WitResult<void> checkFunctionResults()
    {
        auto borrowFree = std::set<TypeId> {};
        for (auto const id: std::views::iota(std::size_t { 0 }, _resolve._functions.size()))
        {
            auto const& function = _resolve._functions[id];
            if (!function.result)
                continue;
            auto const refuse = [&](std::string subject) {
                return std::unexpected { error(WitErrorCode::InvalidType,
                                               _functionDocuments[id],
                                               function.position,
                                               std::move(subject)) };
            };
            if (holdsBorrow(*function.result, borrowFree))
                return refuse("a borrow in the result of " + function.name);
            if (function.kind != ast::FunctionKind::Constructor)
                continue;
            auto const& result = _resolve._types.at(underlying(*function.result));
            auto const ok = result.kind == TypeKind::Result && result.payloads.front().has_value()
                                ? std::optional { underlying(*result.payloads.front()) }
                                : std::nullopt;
            auto const isOwnResource = [&](TypeId type) {
                auto const& candidate = _resolve._types.at(type);
                return type == *function.resource
                       || (candidate.kind == TypeKind::Own
                           && underlying(candidate.children.front()) == *function.resource);
            };
            if (!ok || !isOwnResource(*ok))
                return refuse("a constructor result other than result<"
                              + _resolve._types.at(*function.resource).name + ", E>");
        }
        return {};
    }

    // ---- interfaces ----------------------------------------------------------------------------------

    /// Resolves an interface: a package's, or (with @p world) a world's inline one.
    [[nodiscard]] WitResult<InterfaceId> resolveInterface(ast::Interface const& syntax,
                                                          Gate const& gate,
                                                          std::size_t document,
                                                          std::optional<PackageName> package,
                                                          std::optional<WorldId> world,
                                                          std::size_t piece)
    {
        auto const id = static_cast<InterfaceId>(_resolve._interfaces.size());
        _resolve._interfaces.push_back(Interface { .name = syntax.name,
                                                   .package = world ? std::nullopt : std::move(package),
                                                   .world = world,
                                                   .types = {},
                                                   .functions = {},
                                                   .uses = {},
                                                   .gate = gate,
                                                   .docs = syntax.docs });
        _scopes.emplace_back();
        auto scope = Scope {};
        auto types = std::vector<TypeId> {};
        auto uses = std::vector<InterfaceId> {};
        for (auto const& use: syntax.uses)
        {
            if (presenceOf(effectiveGate(use.gate, gate)) == Presence::Dropped)
                continue;
            auto target = findItem(use.path, piece, ItemKind::Interface);
            if (!target)
                return std::unexpected { std::move(target.error()) };
            auto const targetId = static_cast<InterfaceId>(_items[*target].resolved);
            if (auto used = resolveUse(use, document, targetId, scope, id, std::nullopt, types); !used)
                return std::unexpected { std::move(used.error()) };
            if (!std::ranges::contains(uses, targetId))
                uses.push_back(targetId);
        }
        auto definitions = std::vector<ast::TypeDefinition const*> {};
        for (auto const& definition: syntax.types)
            definitions.push_back(&definition);
        auto slots = addTypeSlots(definitions, gate, document, scope, id, std::nullopt, types);
        if (!slots)
            return std::unexpected { std::move(slots.error()) };
        if (auto filled = fillTypeSlots(*slots, document, scope); !filled)
            return std::unexpected { std::move(filled.error()) };
        auto functions = std::vector<FunctionId> {};
        auto functionNames = std::set<std::string_view> {};
        for (auto const& function: syntax.functions)
        {
            auto const functionGate = effectiveGate(function.gate, gate);
            if (presenceOf(functionGate) == Presence::Dropped)
                continue;
            if (scope.contains(function.name) || !functionNames.insert(function.name).second)
                return std::unexpected { error(
                    WitErrorCode::DuplicateName, document, function.position, function.name) };
            auto resolved = resolveFunction(function, functionGate, document, scope, std::nullopt);
            if (!resolved)
                return std::unexpected { std::move(resolved.error()) };
            functions.push_back(*resolved);
        }
        auto& interface = _resolve._interfaces[id];
        interface.types = std::move(types);
        interface.functions = std::move(functions);
        interface.uses = std::move(uses);
        _scopes[id] = std::move(scope);
        return id;
    }

    // ---- worlds --------------------------------------------------------------------------------------

    /// One world entry and the interfaces it needs imported before it.
    struct PendingEntry
    {
        WorldEntry entry;               ///< The entry.
        std::vector<InterfaceId> needs; ///< The interfaces it needs.
    };

    /// What tells two world entries apart: their direction, and a plain name folded, or an interface.
    using EntryKey = std::pair<Direction, std::variant<std::string, InterfaceId>>;

    /// What resolving one world builds up, item by item: its entries, and the names written so far.
    struct WorldScratch
    {
        std::vector<PendingEntry> entries;          ///< The entries, in the order they were added.
        std::map<EntryKey, std::size_t> entryIndex; ///< Each entry's index in entries, by its key.
        /// The interfaces the world imports or exports by path, as written: each once per direction.
        std::set<std::pair<Direction, InterfaceId>> writtenPaths;
        /// The plain names the world writes, by direction, folded: each once per direction.
        std::set<std::pair<Direction, std::string>> writtenNames;
    };

    /// The name an entry's key spells: a plain name, or its interface's name.
    [[nodiscard]] std::string keyName(WorldKey const& key) const
    {
        if (auto const* plain = std::get_if<PlainName>(&key))
            return plain->name;
        return _resolve._interfaces.at(std::get<InterfaceId>(key)).name;
    }

    /// The key of @p entry.
    [[nodiscard]] static EntryKey keyOf(WorldEntry const& entry)
    {
        if (auto const* const plain = std::get_if<PlainName>(&entry.key))
            return EntryKey { entry.direction, folded(plain->name) };
        return EntryKey { entry.direction, std::get<InterfaceId>(entry.key) };
    }

    /// Refuses a world of @p pending entries that would take every world's past WitLimits::maxWorldEntries,
    /// beside those of every world resolved before.
    [[nodiscard]] WitResult<void> countWorldEntries(std::size_t pending,
                                                    std::size_t document,
                                                    text::SourcePosition position) const
    {
        if (_worldEntries + pending > _limits.maxWorldEntries)
            return std::unexpected { error(WitErrorCode::TooManyWorldEntries,
                                           document,
                                           position,
                                           "more than " + std::to_string(_limits.maxWorldEntries)) };
        return {};
    }

    /// Adds an entry unless the world has it: an interface key de-duplicates, a plain name conflicts.
    [[nodiscard]] WitResult<void> addEntry(WorldScratch& scratch,
                                           PendingEntry entry,
                                           std::size_t document,
                                           text::SourcePosition position)
    {
        auto key = keyOf(entry.entry);
        if (auto const found = scratch.entryIndex.find(key); found != scratch.entryIndex.end())
        {
            if (std::holds_alternative<InterfaceId>(entry.entry.key)
                || scratch.entries[found->second].entry.item == entry.entry.item)
                return {};
            return std::unexpected { error(
                WitErrorCode::DuplicateName, document, position, keyName(entry.entry.key)) };
        }
        if (auto counted = countWorldEntries(scratch.entries.size() + 1, document, position); !counted)
            return counted;
        scratch.entryIndex.emplace(std::move(key), scratch.entries.size());
        scratch.entries.push_back(std::move(entry));
        return {};
    }

    [[nodiscard]] WitResult<WorldId> resolveWorld(Item const& item)
    {
        auto const& syntax = *item.world;
        auto const& piece = _pieces[item.piece];
        auto const document = piece.document;
        auto const id = static_cast<WorldId>(_resolve._worlds.size());
        _resolve._worlds.push_back(World { .name = syntax.name,
                                           .package = _packages[piece.package].name,
                                           .entries = {},
                                           .gate = item.gate,
                                           .docs = syntax.docs });
        auto scope = Scope {};
        auto scratch = WorldScratch {};
        auto worldTypes = std::vector<TypeId> {};

        // The world's own types first, so that its functions may name them in any order: the names its
        // `use` items bring in, then its definitions.
        auto usedTypes = std::map<ast::WorldItem const*, std::pair<InterfaceId, std::vector<TypeId>>> {};
        auto definitions = std::vector<ast::TypeDefinition const*> {};
        for (auto const& worldItem: syntax.items)
        {
            auto const gate = effectiveGate(worldItem.gate, item.gate);
            if (presenceOf(gate) == Presence::Dropped)
                continue;
            if (worldItem.use)
            {
                auto target = findItem(worldItem.use->path, item.piece, ItemKind::Interface);
                if (!target)
                    return std::unexpected { std::move(target.error()) };
                auto const targetId = static_cast<InterfaceId>(_items[*target].resolved);
                auto types = std::vector<TypeId> {};
                if (auto used =
                        resolveUse(*worldItem.use, document, targetId, scope, std::nullopt, id, types);
                    !used)
                    return std::unexpected { std::move(used.error()) };
                usedTypes.emplace(&worldItem, std::pair { targetId, std::move(types) });
            }
            else if (worldItem.type)
                definitions.push_back(&*worldItem.type);
        }
        auto slots = addTypeSlots(definitions, item.gate, document, scope, std::nullopt, id, worldTypes);
        if (!slots)
            return std::unexpected { std::move(slots.error()) };
        if (auto filled = fillTypeSlots(*slots, document, scope); !filled)
            return std::unexpected { std::move(filled.error()) };

        for (auto const& worldItem: syntax.items)
        {
            auto const gate = effectiveGate(worldItem.gate, item.gate);
            if (presenceOf(gate) == Presence::Dropped)
                continue;
            auto added = resolveWorldItem(worldItem, gate, item, id, scope, usedTypes, scratch);
            if (!added)
                return std::unexpected { std::move(added.error()) };
        }
        auto entries = elaborate(scratch.entries);
        // Elaboration adds the imports the entries need: they count too.
        if (auto counted = countWorldEntries(entries.size(), document, syntax.position); !counted)
            return std::unexpected { std::move(counted.error()) };
        _worldEntries += entries.size();
        _resolve._worlds[id].entries = std::move(entries);
        return id;
    }

    [[nodiscard]] WitResult<void> resolveWorldItem(
        ast::WorldItem const& worldItem,
        Gate const& gate,
        Item const& item,
        WorldId world,
        Scope const& scope,
        std::map<ast::WorldItem const*, std::pair<InterfaceId, std::vector<TypeId>>> const& usedTypes,
        WorldScratch& scratch)
    {
        auto const document = _pieces[item.piece].document;
        auto const position = worldItem.position;
        auto const interfaceOf = [&](ast::UsePath const& path) -> WitResult<InterfaceId> {
            auto target = findItem(path, item.piece, ItemKind::Interface);
            if (!target)
                return std::unexpected { std::move(target.error()) };
            return static_cast<InterfaceId>(_items[*target].resolved);
        };
        auto const add = [&](Direction direction,
                             WorldKey key,
                             WorldEntryItem value,
                             std::vector<InterfaceId> needs) -> WitResult<void> {
            // A name written twice in one world is refused, though an include may bring one item twice.
            if (auto const* const plain = std::get_if<PlainName>(&key);
                plain != nullptr && worldItem.kind != ast::WorldItemKind::Use
                && worldItem.kind != ast::WorldItemKind::Type
                && !scratch.writtenNames.emplace(direction, folded(plain->name)).second)
                return std::unexpected { error(
                    WitErrorCode::DuplicateName, document, position, plain->name) };
            return addEntry(
                scratch,
                PendingEntry {
                    .entry = WorldEntry { .direction = direction, .key = std::move(key), .item = value },
                    .needs = std::move(needs) },
                document,
                position);
        };
        using Kind = ast::WorldItemKind;
        switch (worldItem.kind)
        {
            case Kind::ImportPath:
            case Kind::ExportPath: {
                auto const interface = interfaceOf(*worldItem.path);
                if (!interface)
                    return std::unexpected { interface.error() };
                auto const direction =
                    worldItem.kind == Kind::ImportPath ? Direction::Import : Direction::Export;
                if (!scratch.writtenPaths.emplace(direction, *interface).second)
                    return std::unexpected { error(WitErrorCode::DuplicateName,
                                                   document,
                                                   position,
                                                   _resolve._interfaces[*interface].name) };
                return add(direction,
                           WorldKey { *interface },
                           WorldEntryItem { .kind = EntryKind::Interface, .id = *interface },
                           _resolve._interfaces[*interface].uses);
            }
            case Kind::ImportNamedPath:
            case Kind::ExportNamedPath: {
                auto const interface = interfaceOf(*worldItem.path);
                if (!interface)
                    return std::unexpected { interface.error() };
                auto const direction =
                    worldItem.kind == Kind::ImportNamedPath ? Direction::Import : Direction::Export;
                return add(direction,
                           WorldKey { PlainName { worldItem.name } },
                           WorldEntryItem { .kind = EntryKind::Interface, .id = *interface },
                           _resolve._interfaces[*interface].uses);
            }
            case Kind::ImportNamedInterface:
            case Kind::ExportNamedInterface: {
                auto inlineSyntax = *worldItem.inlineInterface;
                inlineSyntax.name = worldItem.name;
                auto const interface =
                    resolveInterface(inlineSyntax, gate, document, std::nullopt, world, item.piece);
                if (!interface)
                    return std::unexpected { interface.error() };
                auto const direction =
                    worldItem.kind == Kind::ImportNamedInterface ? Direction::Import : Direction::Export;
                return add(direction,
                           WorldKey { PlainName { worldItem.name } },
                           WorldEntryItem { .kind = EntryKind::Interface, .id = *interface },
                           _resolve._interfaces[*interface].uses);
            }
            case Kind::ImportNamedFunction:
            case Kind::ExportNamedFunction: {
                auto const function =
                    resolveFunction(*worldItem.function, gate, document, scope, std::nullopt);
                if (!function)
                    return std::unexpected { function.error() };
                auto const direction =
                    worldItem.kind == Kind::ImportNamedFunction ? Direction::Import : Direction::Export;
                return add(direction,
                           WorldKey { PlainName { worldItem.name } },
                           WorldEntryItem { .kind = EntryKind::Function, .id = *function },
                           {});
            }
            case Kind::Use: {
                auto const& [interface, types] = usedTypes.at(&worldItem);
                for (auto const type: types)
                    if (auto added = add(Direction::Import,
                                         WorldKey { PlainName { _resolve._types.at(type).name } },
                                         WorldEntryItem { .kind = EntryKind::Type, .id = type },
                                         std::vector<InterfaceId> { interface });
                        !added)
                        return added;
                return {};
            }
            case Kind::Type: {
                auto const found = scope.find(worldItem.type->name);
                if (found == scope.end())
                    return {};
                return add(Direction::Import,
                           WorldKey { PlainName { worldItem.type->name } },
                           WorldEntryItem { .kind = EntryKind::Type, .id = found->second },
                           {});
            }
            case Kind::Include: return include(worldItem, item, scratch);
        }
        return {};
    }

    /// Copies an included world's entries, renaming plain names as `with` says.
    [[nodiscard]] WitResult<void> include(ast::WorldItem const& worldItem,
                                          Item const& item,
                                          WorldScratch& scratch)
    {
        auto const document = _pieces[item.piece].document;
        auto target = findItem(*worldItem.path, item.piece, ItemKind::World);
        if (!target)
            return std::unexpected { std::move(target.error()) };
        auto const& included = _resolve._worlds.at(_items[*target].resolved);
        auto renames = std::map<std::string, std::string> {};
        for (auto const& rename: worldItem.includeRenames)
        {
            auto const matches = [&](WorldEntry const& entry) {
                return keyName(entry.key) == rename.from;
            };
            auto const entry = std::ranges::find_if(included.entries, matches);
            if (entry == included.entries.end())
                return std::unexpected { error(
                    WitErrorCode::UnknownName, document, rename.position, rename.from) };
            if (std::holds_alternative<InterfaceId>(entry->key))
                return std::unexpected { error(
                    WitErrorCode::InvalidRename, document, rename.position, rename.from) };
            renames.emplace(rename.from, rename.to);
        }
        for (auto const& entry: included.entries)
        {
            auto copy = entry;
            if (auto const* plain = std::get_if<PlainName>(&copy.key))
                if (auto const renamed = renames.find(plain->name); renamed != renames.end())
                    copy.key = PlainName { renamed->second };
            if (auto added = addEntry(scratch,
                                      PendingEntry { .entry = std::move(copy), .needs = {} },
                                      document,
                                      worldItem.position);
                !added)
                return added;
        }
        return {};
    }

    /// The entries in elaboration order: before each entry, the interfaces it needs (transitively, its
    /// interfaces' `use` items) that the world neither has yet nor exports, as imports.
    [[nodiscard]] std::vector<WorldEntry> elaborate(std::vector<PendingEntry> const& pending) const
    {
        auto present = std::set<std::pair<Direction, InterfaceId>> {};
        auto exported = std::set<InterfaceId> {};
        for (auto const& [entry, needs]: pending)
            if (auto const* interface = std::get_if<InterfaceId>(&entry.key);
                interface && entry.direction == Direction::Export)
                exported.insert(*interface);
        auto entries = std::vector<WorldEntry> {};
        // Every interface an earlier entry's closure walked: imported then, or exported, so a later entry's
        // walk stops there rather than re-walking its closure.
        auto visited = std::set<InterfaceId> {};
        for (auto const& [entry, needs]: pending)
        {
            // The needed interfaces' closure, dependencies first, by an explicit post-order walk.
            auto needed = std::vector<InterfaceId> {};
            auto stack = std::vector<std::pair<InterfaceId, std::size_t>> {};
            for (auto const root: needs)
            {
                if (!visited.insert(root).second)
                    continue;
                stack.emplace_back(root, 0);
                while (!stack.empty())
                {
                    auto& [interface, next] = stack.back();
                    auto const& uses = _resolve._interfaces.at(interface).uses;
                    if (next < uses.size())
                    {
                        auto const dependency = uses[next++];
                        if (visited.insert(dependency).second)
                            stack.emplace_back(dependency, 0);
                        continue;
                    }
                    needed.push_back(interface);
                    stack.pop_back();
                }
            }
            for (auto const interface: needed)
            {
                if (exported.contains(interface) || present.contains({ Direction::Import, interface }))
                    continue;
                present.insert({ Direction::Import, interface });
                entries.push_back(
                    WorldEntry { .direction = Direction::Import,
                                 .key = interface,
                                 .item = WorldEntryItem { .kind = EntryKind::Interface, .id = interface } });
            }
            if (auto const* interface = std::get_if<InterfaceId>(&entry.key))
            {
                if (!present.insert({ entry.direction, *interface }).second)
                    continue;
            }
            entries.push_back(entry);
        }
        return entries;
    }

    GateConfig const& _gates; ///< The enabled features.
    WitLimits const& _limits; ///< The caps.
    std::deque<ast::Document>
        _documents;                 ///< Every parsed file; a deque, so that pointers into it stay valid.
    std::vector<Package> _packages; ///< Every package.
    std::vector<Piece> _pieces;     ///< Every package piece.
    std::vector<Item> _items;       ///< Every top-level interface and world.
    std::vector<Scope> _scopes;     ///< Each interface's type names, by InterfaceId.
    Resolve _resolve;               ///< The result.
    std::vector<std::size_t> _functionDocuments; ///< The file of each function, by FunctionId.
    std::size_t _worldEntries =
        0; ///< The entries of every world resolved so far (WitLimits::maxWorldEntries).
    /// The requirements on types not filled yet, of the scope fillTypeSlots() fills: checked at its end.
    std::vector<TypeCheck> _deferredChecks;
    /// Every type written, in the order written: held to WitLimits::maxTypeNesting once all are filled.
    std::vector<DepthCheck> _depthChecks;
};

WitResult<Resolve> resolve(std::span<PackageSource const> packages,
                           GateConfig const& gates,
                           WitLimits const& limits)
{
    return Resolver { gates, limits }.run(packages);
}

namespace
{

    /// Splits `namespace:package/name@version` into its package and its name.
    [[nodiscard]] std::optional<std::pair<PackageName, std::string>> splitQualified(
        std::string_view qualified)
    {
        auto const colon = qualified.find(':');
        auto const slash = qualified.find('/');
        if (colon == std::string_view::npos || slash == std::string_view::npos || slash < colon)
            return std::nullopt;
        auto name = qualified.substr(slash + 1);
        auto version = std::optional<Version> {};
        if (auto const at = name.find('@'); at != std::string_view::npos)
        {
            auto parsed = parseVersion(name.substr(at + 1));
            if (!parsed)
                return std::nullopt;
            version = std::move(*parsed);
            name = name.substr(0, at);
        }
        return std::pair { PackageName { .packageNamespace = std::string { qualified.substr(0, colon) },
                                         .name =
                                             std::string { qualified.substr(colon + 1, slash - colon - 1) },
                                         .version = std::move(version) },
                           std::string { name } };
    }

    [[nodiscard]] bool samePackage(PackageName const& left, PackageName const& right)
    {
        return left.packageNamespace == right.packageNamespace && left.name == right.name
               && left.version == right.version;
    }

} // namespace

std::optional<WorldId> Resolve::findWorld(std::string_view qualified) const
{
    auto const split = splitQualified(qualified);
    if (!split)
        return std::nullopt;
    for (auto const id: std::views::iota(std::size_t { 0 }, _worlds.size()))
        if (_worlds[id].name == split->second && samePackage(_worlds[id].package, split->first))
            return static_cast<WorldId>(id);
    return std::nullopt;
}

std::optional<InterfaceId> Resolve::findInterface(std::string_view qualified) const
{
    auto const split = splitQualified(qualified);
    if (!split)
        return std::nullopt;
    for (auto const id: std::views::iota(std::size_t { 0 }, _interfaces.size()))
        if (_interfaces[id].package && _interfaces[id].name == split->second
            && samePackage(*_interfaces[id].package, split->first))
            return static_cast<InterfaceId>(id);
    return std::nullopt;
}

} // namespace isoline::wit
