// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/generator/Generator.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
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

#include <isoline/wit/Functions.hpp>
#include <isoline/wit/Version.hpp>
#include <isoline/wit/generator/Emitter.hpp>
#include <isoline/wit/generator/Names.hpp>
#include <isoline/wit/generator/TypeMapping.hpp>

namespace isoline::wit::generator
{

namespace
{

    /// The api namespace generated code names its runtime by.
    constexpr auto Api = std::string_view { "::isoline::component::api" };

    /// The standard headers every generated header includes.
    constexpr auto StandardHeaders = std::to_array<std::string_view>({ "array",
                                                                       "cstdint",
                                                                       "expected",
                                                                       "map",
                                                                       "memory",
                                                                       "optional",
                                                                       "string",
                                                                       "string_view",
                                                                       "tuple",
                                                                       "variant",
                                                                       "vector" });

    /// How the host implements an imported function.
    enum class HostBody : uint8_t
    {
        Immediate, ///< A synchronous host function, which returns its result.
        Task,      ///< A core::async::Task: an `async` function's, or a blocking row's (GeneratorOptions).
    };

    /// Whether a named type of @p kind gets a descriptor beside it (`<Type>Fields`, P19 Task 14): the names
    /// of its members, enumerators, flags or cases in WIT order, which reflection checks the generated type
    /// against (meta/reflection/BindingsReflection.hpp).
    [[nodiscard]] constexpr bool hasDescriptor(TypeKind kind) noexcept
    {
        return kind == TypeKind::Record || kind == TypeKind::Variant || kind == TypeKind::Enum
               || kind == TypeKind::Flags;
    }

    /// What the entries of the descriptor of a type of @p kind are, as its comment names them.
    [[nodiscard]] constexpr std::string_view descriptorEntries(TypeKind kind) noexcept
    {
        switch (kind)
        {
            case TypeKind::Record: return "fields";
            case TypeKind::Variant: return "cases";
            case TypeKind::Enum: return "enumerators";
            case TypeKind::Flags: return "flags";
            default: return "entries";
        }
    }

    /// The text of a descriptor (hasDescriptor()): its comment and its definition.
    /// @param name The descriptor's C++ name.
    /// @param typeName The C++ name of the type it describes.
    /// @param type The type, whose WIT name and kind the comment names.
    /// @param names The entries, in WIT order.
    /// @return Two lines, without the final line break.
    [[nodiscard]] std::string descriptorText(std::string_view name,
                                             std::string_view typeName,
                                             Type const& type,
                                             std::span<std::string const> names)
    {
        auto quoted = std::string {};
        for (auto const& entry: names)
            quoted += std::format("{}\"{}\"", quoted.empty() ? "" : ", ", entry);
        return std::format("/// `{}`'s {}, in WIT order: what reflection checks {} against.\n"
                           "inline constexpr auto {} = std::array<std::string_view, {}> {{ {} }};",
                           type.name,
                           descriptorEntries(type.kind),
                           typeName,
                           name,
                           names.size(),
                           quoted);
    }

    /// One interface the world binds.
    struct InterfacePlan
    {
        InterfaceId id = 0;
        std::set<Direction> directions; ///< Imported (an IHost, define()), exported (Exports), or both.
        std::string cppNamespace;       ///< `root::package::interface`.
        std::string witPath;            ///< `ns:package/interface@version`.
        std::string file;               ///< `package/interface`.
        std::string packageWord; ///< The package's namespace word: `cli`, or `cliV029` for an older version.
    };

    [[nodiscard]] std::string versionText(PackageName const& package)
    {
        return package.version ? "@" + toString(*package.version) : std::string {};
    }

    [[nodiscard]] WitError unsupported(std::string_view subject)
    {
        return WitError { .code = WitErrorCode::UnsupportedFeature,
                          .file = {},
                          .position = {},
                          .subject = std::string { subject } };
    }

    /// Generates one world's bindings.
    class Generator
    {
      public:
        Generator(Resolve const& resolve, WorldId world, GeneratorOptions const& options):
            _resolve { resolve },
            _world { world },
            _options { options },
            _printer { resolve, [this](TypeId type) { return nameOf(type); } }
        {
        }

        [[nodiscard]] WitResult<std::vector<GeneratedFile>> run()
        {
            if (auto planned = plan(); !planned)
                return std::unexpected { planned.error() };
            auto files = std::vector<GeneratedFile> {};
            for (auto const& interface: _interfaces)
            {
                _current = interface.id;
                auto header = interfaceHeader(interface);
                if (!header)
                    return std::unexpected { header.error() };
                files.push_back(std::move(*header));
                auto source = interfaceSource(interface);
                if (!source)
                    return std::unexpected { source.error() };
                files.push_back(std::move(*source));
            }
            files.push_back(resourceTypesHeader());
            files.push_back(resourceTypesSource());
            files.push_back(boundFunctionsHeader());
            files.push_back(boundFunctionsSource());
            std::ranges::sort(files, {}, &GeneratedFile::path);
            return files;
        }

      private:
        // ---- planning --------------------------------------------------------------------------------

        /// Names the type @p typeId of @p interface in @p scope, and its descriptor where it has one; a
        /// resource is also recorded with its member and path.
        /// @param scope The interface's type names.
        /// @param interface The interface that declares the type.
        /// @param typeId The type.
        /// @return Nothing; or the collision of its name, or of its descriptor's, with another.
        [[nodiscard]] WitResult<void> nameType(NameScope& scope,
                                               InterfacePlan const& interface,
                                               TypeId typeId)
        {
            auto const& type = _resolve.typeAt(typeId);
            auto name = scope.claim(type.name, NamePosition::Type, type.position);
            if (!name)
                return std::unexpected { name.error() };
            auto const isResource =
                _printer.underlying(typeId) != typeId
                    ? _resolve.typeAt(_printer.underlying(typeId)).kind == TypeKind::Resource
                    : type.kind == TypeKind::Resource;
            _typeNames.emplace(typeId, isResource ? "I" + *name : *name);
            if (hasDescriptor(type.kind))
            {
                auto descriptor = scope.claimDescriptor(*name, type.name, type.position);
                if (!descriptor)
                    return std::unexpected { descriptor.error() };
                _descriptorNames.emplace(typeId, *descriptor);
            }
            if (type.kind == TypeKind::Resource)
            {
                _resources.push_back(typeId);
                auto const& owner = _resolve.interfaceAt(interface.id);
                _resourceMembers.emplace(typeId, resourceMemberOf(interface, owner, type.name));
                _resourcePaths.emplace(typeId, std::format("{}#{}", interface.witPath, type.name));
            }
            return {};
        }

        [[nodiscard]] WitResult<void> plan()
        {
            auto const& world = _resolve.worldAt(_world);
            auto directions = std::map<InterfaceId, std::set<Direction>> {};
            for (auto const& entry: world.entries)
            {
                if (!std::holds_alternative<InterfaceId>(entry.key))
                    return std::unexpected { unsupported("a world's own item "
                                                         + std::get<PlainName>(entry.key).name) };
                directions[entry.item.id].insert(entry.direction);
            }
            // The newest version of each package name keeps the plain namespace (D4, 0.2.9 ruling).
            auto newest = std::map<std::string, std::optional<Version>> {};
            for (auto const& [id, seen]: directions)
            {
                auto const& package = *_resolve.interfaceAt(id).package;
                auto& version = newest[std::format("{}:{}", package.packageNamespace, package.name)];
                if (!version || (package.version && *version < *package.version))
                    version = package.version;
            }
            auto namespaces = std::map<std::string, std::string> {};
            for (auto const& [id, seen]: directions)
            {
                auto const& interface = _resolve.interfaceAt(id);
                auto const& package = *interface.package;
                auto packageName = cppName(package.name, NamePosition::Namespace);
                if (package.version
                    && newest[std::format("{}:{}", package.packageNamespace, package.name)]
                           != package.version)
                    packageName += std::format(
                        "V{}{}{}", package.version->major, package.version->minor, package.version->patch);
                auto const interfaceName = cppName(interface.name, NamePosition::Namespace);
                auto const relative = std::format("{}::{}", packageName, interfaceName);
                auto const witPath = std::format("{}:{}/{}{}",
                                                 package.packageNamespace,
                                                 package.name,
                                                 interface.name,
                                                 versionText(package));
                // A resource an interface the world only exports declares is the guest's: its constructors
                // and methods are the guest's exports, which the bindings do not call; refused rather than
                // bound as a host object.
                if (!seen.contains(Direction::Import))
                    if (auto const resource = std::ranges::find_if(
                            interface.types,
                            [&](TypeId type) { return _resolve.typeAt(type).kind == TypeKind::Resource; });
                        resource != interface.types.end())
                        return std::unexpected { unsupported(
                            std::format("resource {} of {}, which the world only exports: a guest's "
                                        "resources have no binding",
                                        _resolve.typeAt(*resource).name,
                                        witPath)) };
                if (auto const [found, added] = namespaces.emplace(relative, witPath); !added)
                    return std::unexpected { WitError {
                        .code = WitErrorCode::NameCollision,
                        .file = {},
                        .position = {},
                        .subject = std::format("{} and {} as {}", found->second, witPath, relative) } };
                _interfaces.push_back(InterfacePlan {
                    .id = id,
                    .directions = seen,
                    .cppNamespace = std::format("{}::{}", _options.cppNamespace, relative),
                    .witPath = witPath,
                    .file = std::format("{}/{}", packageName, interfaceName),
                    .packageWord = packageName,
                });
                _namespaceOf.emplace(id, _interfaces.back().cppNamespace);
            }
            // Type and resource names, per interface.
            for (auto const& interface: _interfaces)
            {
                auto scope = NameScope {};
                for (auto const typeId: _resolve.interfaceAt(interface.id).types)
                    if (auto named = nameType(scope, interface, typeId); !named)
                        return std::unexpected { named.error() };
            }
            // The linker path of each function an interface plan holds: its blocking rows, and the
            // BoundFunctions path of an interface of a package's older version, which carries the version
            // (functionsOf() spells none, and two versions of one interface would share a path otherwise).
            auto linkerPaths = std::map<std::string, FunctionId> {};
            auto versionedPrefix = std::map<FunctionId, std::string> {};
            for (auto const& interface: _interfaces)
            {
                auto const& declared = _resolve.interfaceAt(interface.id);
                auto const isOlder =
                    interface.packageWord != cppName(declared.package->name, NamePosition::Namespace);
                for (auto const id: functionsOfInterface(declared))
                {
                    linkerPaths.emplace(std::format("{}#{}", interface.witPath, linkerNameOf(id)), id);
                    if (isOlder)
                        versionedPrefix.emplace(id, interface.witPath + "#");
                }
            }
            for (auto const& path: _options.blockingFunctions)
            {
                auto const found = linkerPaths.find(path);
                if (found == linkerPaths.end())
                    return std::unexpected { WitError { .code = WitErrorCode::UnknownName,
                                                        .file = {},
                                                        .position = {},
                                                        .subject = "blocking function " + path } };
                _blocking.insert(found->second);
            }
            for (auto const& [index, function]: core::views::enumerate(functionsOf(_resolve, _world)))
            {
                auto row = function;
                if (auto const prefix = versionedPrefix.find(function.function);
                    prefix != versionedPrefix.end())
                    row.path = prefix->second + row.path.substr(row.path.find('#') + 1);
                _rows.emplace(std::pair { function.function, function.direction },
                              std::pair { static_cast<std::size_t>(index), std::move(row) });
            }
            return {};
        }

        /// The ResourceTypes member of @p owner's resource @p name: `<package><Interface><Resource>`, the
        /// package word of an older version carrying it (`cliV029TerminalInputTerminalInput`).
        [[nodiscard]] static std::string resourceMemberOf(InterfacePlan const& plan,
                                                          Interface const& owner,
                                                          std::string_view name)
        {
            auto plain =
                cppName(std::format("{}-{}-{}", owner.package->name, owner.name, name), NamePosition::Field);
            if (plan.packageWord == cppName(owner.package->name, NamePosition::Namespace))
                return plain;
            auto rest = cppName(std::format("{}-{}", owner.name, name), NamePosition::Field);
            rest.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(rest.front())));
            return plan.packageWord + rest;
        }

        /// Every function of @p interface: its freestanding ones, then its resources' in declaration order.
        [[nodiscard]] std::vector<FunctionId> functionsOfInterface(Interface const& interface) const
        {
            auto functions =
                std::vector<FunctionId> { interface.functions.begin(), interface.functions.end() };
            for (auto const typeId: interface.types)
                if (auto const& type = _resolve.typeAt(typeId); type.kind == TypeKind::Resource)
                    functions.insert(functions.end(), type.functions.begin(), type.functions.end());
            return functions;
        }

        /// The name of @p id in its instance, as the linker spells it: `f`, `[method]r.f`, ….
        [[nodiscard]] std::string linkerNameOf(FunctionId id) const
        {
            auto const& function = _resolve.functionAt(id);
            auto const resourceName =
                function.resource ? _resolve.typeAt(*function.resource).name : std::string {};
            switch (function.kind)
            {
                case ast::FunctionKind::Freestanding: break;
                case ast::FunctionKind::Method:
                    return std::format("[method]{}.{}", resourceName, function.name);
                case ast::FunctionKind::Static:
                    return std::format("[static]{}.{}", resourceName, function.name);
                case ast::FunctionKind::Constructor: return "[constructor]" + resourceName;
            }
            return function.name;
        }

        /// How the host implements @p id: as a task when it is `async`, or a blocking row of the options.
        [[nodiscard]] HostBody bodyOf(FunctionId id) const
        {
            return _resolve.functionAt(id).asyncness == ast::Asyncness::Async || _blocking.contains(id)
                       ? HostBody::Task
                       : HostBody::Immediate;
        }

        // ---- names -----------------------------------------------------------------------------------

        /// The C++ name of a named type as the current interface sees it.
        [[nodiscard]] std::string nameOf(TypeId type) const
        {
            auto const& resolved = _resolve.typeAt(type);
            auto const name = _typeNames.find(type);
            if (name == _typeNames.end())
                return "/* unnamed */";
            if (resolved.owner == _current || !resolved.owner)
                return name->second;
            return std::format("::{}::{}", _namespaceOf.at(*resolved.owner), name->second);
        }

        [[nodiscard]] WitResult<std::string> typeText(TypeId type, TypePosition position) const
        {
            return _printer.print(type, position);
        }

        /// The class of a resource, qualified.
        [[nodiscard]] std::string resourceClass(TypeId resource) const
        {
            auto const& type = _resolve.typeAt(resource);
            return std::format("::{}::{}", _namespaceOf.at(*type.owner), _typeNames.at(resource));
        }

        // ---- types -----------------------------------------------------------------------------------

        /// The interface's named types other than resources in an order where each follows the local types it
        /// holds by value (Kahn, in declaration order).
        [[nodiscard]] std::vector<TypeId> declarationOrder(InterfaceId id) const
        {
            auto const& types = _resolve.interfaceAt(id).types;
            auto local = std::set<TypeId>(types.begin(), types.end());
            auto dependencies = std::map<TypeId, std::set<TypeId>> {};
            for (auto const typeId: types)
            {
                auto& needs = dependencies[typeId];
                auto stack = std::vector<TypeId> {};
                auto const& root = _resolve.typeAt(typeId);
                stack.insert(stack.end(), root.children.begin(), root.children.end());
                for (auto const& payload: root.payloads)
                    if (payload)
                        stack.push_back(*payload);
                auto seen = std::set<TypeId> {};
                while (!stack.empty())
                {
                    auto const next = stack.back();
                    stack.pop_back();
                    if (!seen.insert(next).second)
                        continue;
                    auto const& type = _resolve.typeAt(next);
                    if (type.kind == TypeKind::Own || type.kind == TypeKind::Borrow
                        || type.kind == TypeKind::Resource)
                        continue;
                    if (!type.name.empty())
                    {
                        if (local.contains(next) && next != typeId)
                            needs.insert(next);
                        continue;
                    }
                    stack.insert(stack.end(), type.children.begin(), type.children.end());
                    for (auto const& payload: type.payloads)
                        if (payload)
                            stack.push_back(*payload);
                }
            }
            auto order = std::vector<TypeId> {};
            auto emitted = std::set<TypeId> {};
            while (order.size() < types.size())
            {
                auto const ready = std::ranges::find_if(types, [&](TypeId candidate) {
                    return !emitted.contains(candidate)
                           && std::ranges::all_of(dependencies[candidate],
                                                  [&](TypeId need) { return emitted.contains(need); });
                });
                // The resolver refused containment cycles, so one is always ready.
                Require(ready != types.end());
                order.push_back(*ready);
                emitted.insert(*ready);
            }
            return order;
        }

        [[nodiscard]] WitResult<void> emitType(Emitter& out, TypeId id, std::vector<std::string>& rows) const
        {
            auto const& type = _resolve.typeAt(id);
            auto const& name = _typeNames.at(id);
            auto const qualified = std::format("::{}::{}", _namespaceOf.at(_current), name);
            switch (type.kind)
            {
                case TypeKind::Resource: return {};
                case TypeKind::Alias: {
                    auto const target = _printer.underlying(id);
                    auto text = _resolve.typeAt(target).kind == TypeKind::Resource
                                    ? WitResult<std::string> { resourceClass(target) }
                                    : typeText(type.children.front(), TypePosition::Result);
                    if (!text)
                        return std::unexpected { text.error() };
                    out.line(std::format("/// `{}`", type.name));
                    out.line(std::format("using {} = {};", name, *text));
                    out.line("");
                    return {};
                }
                case TypeKind::Record: {
                    out.line(std::format("/// `{}`", type.name));
                    out.line("struct " + name);
                    out.line("{");
                    auto scope = NameScope {};
                    auto fields = std::string {};
                    auto members = std::vector<std::string> {};
                    for (auto const index: std::views::iota(std::size_t { 0 }, type.children.size()))
                    {
                        auto field = scope.claim(type.labels[index], NamePosition::Field, type.position);
                        if (!field)
                            return std::unexpected { field.error() };
                        members.push_back(*field);
                        auto text = typeText(type.children[index], TypePosition::Result);
                        if (!text)
                            return std::unexpected { text.error() };
                        out.line(std::format("    {} {} {{}}; ///< `{}`", *text, *field, type.labels[index]));
                        fields += std::format("{}field(\"{}\", &{}::{})",
                                              fields.empty() ? "" : ", ",
                                              type.labels[index],
                                              qualified,
                                              *field);
                    }
                    out.line("};");
                    out.line(descriptorText(_descriptorNames.at(id), name, type, members));
                    out.line("");
                    rows.push_back(std::format("template <>\nstruct Record<{}>\n{{\n    static constexpr "
                                               "auto Fields = std::tuple {{ {} }};\n}};",
                                               qualified,
                                               fields));
                    return {};
                }
                case TypeKind::Variant: {
                    auto cases = std::string {};
                    for (auto const index: std::views::iota(std::size_t { 0 }, type.labels.size()))
                    {
                        auto payload = std::string { "typed::Unit" };
                        if (type.payloads[index])
                        {
                            auto text = typeText(*type.payloads[index], TypePosition::Result);
                            if (!text)
                                return std::unexpected { text.error() };
                            payload = *text;
                        }
                        cases += std::format("{}typed::Case<\"{}\", {}>",
                                             cases.empty() ? "" : ", ",
                                             type.labels[index],
                                             payload);
                    }
                    out.line(std::format("/// `{}`", type.name));
                    out.line(std::format("using {} = std::variant<{}>;", name, cases));
                    out.line(descriptorText(_descriptorNames.at(id), name, type, type.labels));
                    out.line("");
                    return {};
                }
                case TypeKind::Enum:
                case TypeKind::Flags: {
                    auto scope = NameScope {};
                    auto labels = std::string {};
                    auto enumerators = std::vector<std::string> {};
                    for (auto const& label: type.labels)
                    {
                        auto enumerator = scope.claim(label, NamePosition::Enumerator, type.position);
                        if (!enumerator)
                            return std::unexpected { enumerator.error() };
                        enumerators.push_back(*enumerator);
                        labels += std::format("{}\"{}\"", labels.empty() ? "" : ", ", label);
                    }
                    out.line(std::format("/// `{}`", type.name));
                    if (type.kind == TypeKind::Enum)
                    {
                        out.line(std::format(
                            "enum class {} : {}", name, type.labels.size() > 256 ? "uint16_t" : "uint8_t"));
                        out.line("{");
                        for (auto const& [index, enumerator]: core::views::enumerate(enumerators))
                            out.line(std::format("    {}, ///< `{}`",
                                                 enumerator,
                                                 type.labels[static_cast<std::size_t>(index)]));
                        out.line("};");
                    }
                    else
                    {
                        out.line("struct " + name);
                        out.line("{");
                        for (auto const& [index, enumerator]: core::views::enumerate(enumerators))
                            out.line(std::format("    static constexpr uint32_t {} = 1U << {}U; ///< `{}`",
                                                 enumerator,
                                                 index,
                                                 type.labels[static_cast<std::size_t>(index)]));
                        out.line("    uint32_t bits = 0; ///< The flags set, bit i for flag i.");
                        out.line("};");
                    }
                    out.line(descriptorText(_descriptorNames.at(id), name, type, enumerators));
                    out.line("");
                    rows.push_back(
                        std::format("template <>\nstruct {}<{}>\n{{\n    static constexpr auto Labels = "
                                    "std::to_array<std::string_view>({{ {} }});\n}};",
                                    type.kind == TypeKind::Enum ? "Enum" : "Flags",
                                    qualified,
                                    labels));
                    return {};
                }
                default: return std::unexpected { unsupported("a named " + type.name) };
            }
        }

        // ---- functions -------------------------------------------------------------------------------

        /// One function's C++ pieces.
        struct FunctionPieces
        {
            std::string cppName;                 ///< Its name in its class.
            std::string result;                  ///< The typed result, `void` for none.
            std::vector<std::string> paramTypes; ///< The typed parameters, without `self`.
            /// How each is declared: its type, or for an export's value only read (valuesOnly()) a const
            /// reference to it, as the guest call copies it into the guest and never takes it.
            std::vector<std::string> paramDeclarations;
            std::vector<std::string> paramNames; ///< Their C++ names.
            std::vector<std::string> arguments;  ///< How each is passed on: moved, unless trivially copyable.
            std::vector<std::string> witNames;   ///< Their WIT names.
            std::string linkerName;              ///< Its name in the instance: `f`, `[method]r.f`, ….
            ast::Asyncness asyncness = ast::Asyncness::Sync; ///< Whether it is `async`: its type's asyncness.
            HostBody body = HostBody::Immediate;             ///< How the host implements it (bodyOf()).
        };

        [[nodiscard]] WitResult<FunctionPieces> piecesOf(FunctionId id,
                                                         NameScope& scope,
                                                         Direction direction) const
        {
            auto const& function = _resolve.functionAt(id);
            auto pieces = FunctionPieces {};
            pieces.asyncness = function.asyncness;
            pieces.body = direction == Direction::Import || function.asyncness == ast::Asyncness::Async
                              ? bodyOf(id)
                              : HostBody::Immediate;
            auto const resourceName =
                function.resource ? _resolve.typeAt(*function.resource).name : std::string {};
            auto witName = function.name;
            pieces.linkerName = linkerNameOf(id);
            if (function.kind == ast::FunctionKind::Static)
                witName = std::format("{}-{}", resourceName, function.name);
            else if (function.kind == ast::FunctionKind::Constructor)
                witName = "make-" + resourceName;
            auto name =
                scope.claim(witName,
                            direction == Direction::Export ? NamePosition::Export : NamePosition::Function,
                            function.position);
            if (!name)
                return std::unexpected { name.error() };
            pieces.cppName = *name;
            // Host-side positions: what the host is passed and gives; an export's are the other way round.
            auto const passed =
                direction == Direction::Import ? TypePosition::Parameter : TypePosition::Result;
            auto const given =
                direction == Direction::Import ? TypePosition::Result : TypePosition::Parameter;
            auto parameters = NameScope {};
            for (auto const& [witParam, type]: function.params)
            {
                auto paramName = parameters.claim(witParam, NamePosition::Parameter, function.position);
                if (!paramName)
                    return std::unexpected { paramName.error() };
                auto text = typeText(type, passed);
                if (!text)
                    return std::unexpected { text.error() };
                auto const byReference =
                    direction == Direction::Export && !isTriviallyCopyable(type, passed) && valuesOnly(type);
                pieces.paramTypes.push_back(*text);
                pieces.paramDeclarations.push_back(byReference ? *text + " const&" : *text);
                pieces.paramNames.push_back(*paramName);
                pieces.arguments.push_back(isTriviallyCopyable(type, passed) || byReference
                                               ? *paramName
                                               : std::format("std::move({})", *paramName));
                pieces.witNames.push_back(witParam);
            }
            pieces.result = "void";
            if (function.kind == ast::FunctionKind::Constructor && !function.result)
                pieces.result = "typed::Own<" + resourceClass(*function.resource) + ">";
            else if (function.result)
            {
                auto text = typeText(*function.result, given);
                if (!text)
                    return std::unexpected { text.error() };
                pieces.result = *text;
            }
            return pieces;
        }

        [[nodiscard]] static std::string joinedParameters(FunctionPieces const& pieces,
                                                          std::string_view prefix)
        {
            auto text = std::string { prefix };
            for (auto const index: std::views::iota(std::size_t { 0 }, pieces.paramDeclarations.size()))
                text += std::format("{}{} {}",
                                    text.empty() ? "" : ", ",
                                    pieces.paramDeclarations[index],
                                    pieces.paramNames[index]);
            return text;
        }

        [[nodiscard]] static std::string movedArguments(FunctionPieces const& pieces, std::string_view prefix)
        {
            auto text = std::string { prefix };
            for (auto const& argument: pieces.arguments)
                text += std::format("{}{}", text.empty() ? "" : ", ", argument);
            return text;
        }

        /// Whether @p root's C++ type is trivially copyable (moving it would be a no-op): its leaves are
        /// scalars, enums, flags and borrows, held by records, tuples, variants, options and results.
        [[nodiscard]] bool isTriviallyCopyable(TypeId root, TypePosition position) const
        {
            auto stack = std::vector<TypeId> { root };
            auto seen = std::set<TypeId> {};
            while (!stack.empty())
            {
                auto const id = _printer.underlying(stack.back());
                stack.pop_back();
                if (!seen.insert(id).second)
                    continue;
                auto const& type = _resolve.typeAt(id);
                switch (type.kind)
                {
                    case TypeKind::String:
                    case TypeKind::List:
                    case TypeKind::Map:
                    case TypeKind::Resource:
                    case TypeKind::Own:
                    case TypeKind::ErrorContext: return false;
                    // A passed end (PassedStream, PassedFuture) is a value; a HostStream or HostFuture moves.
                    case TypeKind::Future:
                    case TypeKind::Stream:
                        if (position != TypePosition::Parameter)
                            return false;
                        continue;
                    case TypeKind::Borrow:
                    case TypeKind::Enum:
                    case TypeKind::Flags: continue;
                    default: break;
                }
                stack.insert(stack.end(), type.children.begin(), type.children.end());
                for (auto const& payload: type.payloads)
                    if (payload)
                        stack.push_back(*payload);
            }
            return true;
        }

        /// Whether @p root's C++ type holds values alone: no resource handle, stream, future or error
        /// context, which passing it on would take.
        [[nodiscard]] bool valuesOnly(TypeId root) const
        {
            auto stack = std::vector<TypeId> { root };
            auto seen = std::set<TypeId> {};
            while (!stack.empty())
            {
                auto const id = _printer.underlying(stack.back());
                stack.pop_back();
                if (!seen.insert(id).second)
                    continue;
                auto const& type = _resolve.typeAt(id);
                switch (type.kind)
                {
                    case TypeKind::Resource:
                    case TypeKind::Own:
                    case TypeKind::Borrow:
                    case TypeKind::Future:
                    case TypeKind::Stream:
                    case TypeKind::ErrorContext: return false;
                    default: break;
                }
                stack.insert(stack.end(), type.children.begin(), type.children.end());
                for (auto const& payload: type.payloads)
                    if (payload)
                        stack.push_back(*payload);
            }
            return true;
        }

        /// The declaration of a host function in IHost or a resource class.
        [[nodiscard]] static std::string virtualOf(FunctionPieces const& pieces, std::string_view hostResult)
        {
            if (pieces.body == HostBody::Task)
                return std::format(
                    "[[nodiscard]] virtual ::core::async::Task<typed::HostResult<{}>> {}({}) = 0;",
                    hostResult,
                    pieces.cppName,
                    joinedParameters(pieces, "typed::HostCall call"));
            return std::format("[[nodiscard]] virtual typed::HostResult<{}> {}({}) noexcept = 0;",
                               hostResult,
                               pieces.cppName,
                               joinedParameters(pieces, "typed::HostCall& call"));
        }

        /// What IHost returns for a constructor: the object, which the glue adopts.
        [[nodiscard]] std::string constructedResult(FunctionId id) const
        {
            auto const& function = _resolve.functionAt(id);
            auto object = std::format("std::unique_ptr<{}>", resourceClass(*function.resource));
            if (!function.result)
                return object;
            auto const& result = _resolve.typeAt(_printer.underlying(*function.result));
            auto const error = result.payloads[1] ? typeText(*result.payloads[1], TypePosition::Result)
                                                  : WitResult<std::string> { "typed::Unit" };
            return std::format("std::expected<{}, {}>", object, error.value_or("typed::Unit"));
        }

        // ---- interface header ------------------------------------------------------------------------

        [[nodiscard]] bool hasAsync(InterfaceId id) const
        {
            auto const& interface = _resolve.interfaceAt(id);
            auto const isAsync = [&](FunctionId function) {
                return bodyOf(function) == HostBody::Task;
            };
            if (std::ranges::any_of(interface.functions, isAsync))
                return true;
            return std::ranges::any_of(interface.types, [&](TypeId type) {
                return _resolve.typeAt(type).kind == TypeKind::Resource
                       && std::ranges::any_of(_resolve.typeAt(type).functions, isAsync);
            });
        }

        [[nodiscard]] WitResult<GeneratedFile> interfaceHeader(InterfacePlan const& plan)
        {
            auto const& interface = _resolve.interfaceAt(plan.id);
            auto out = Emitter {};
            out.line(_options.headerComment);
            out.line("#pragma once");
            out.line("");
            for (auto const header: StandardHeaders)
                out.line(std::format("#include <{}>", header));
            out.line("");
            if (hasAsync(plan.id))
                out.line("#include <core/async/Task.hpp>");
            out.line("#include <isoline/component/api/Bindings.hpp>");
            out.line("#include <isoline/component/api/ComponentStore.hpp>");
            out.line("#include <isoline/component/api/HostObjects.hpp>");
            out.line("#include <isoline/component/api/HostStreams.hpp>");
            out.line("#include <isoline/component/api/Linker.hpp>");
            out.line("#include <isoline/component/api/Typed.hpp>");
            out.line(std::format("#include <{}/ResourceTypes.hpp>", _options.includePrefix));
            for (auto const used: interface.uses)
                out.line(std::format("#include <{}/{}.hpp>", _options.includePrefix, planOf(used).file));
            out.line("");
            out.line(std::format("/// `{}`", plan.witPath));
            out.line("namespace " + plan.cppNamespace);
            out.line("{");
            out.line("");
            auto rows = std::vector<std::string> {};
            for (auto const id: declarationOrder(plan.id))
                if (auto emitted = emitType(out, id, rows); !emitted)
                    return std::unexpected { emitted.error() };
            // The typed rows of the types follow them at once: a stream, a future or a function below
            // instantiates TypeOf of its types, which must see the row's specialization first.
            if (!rows.empty())
            {
                out.line("} // namespace " + plan.cppNamespace);
                out.line("");
                out.line("namespace isoline::component::api::typed");
                out.line("{");
                for (auto const& row: rows)
                {
                    out.line("");
                    out.line(row);
                }
                out.line("");
                out.line("} // namespace isoline::component::api::typed");
                out.line("");
                out.line("namespace " + plan.cppNamespace);
                out.line("{");
                out.line("");
            }
            auto hostScope = NameScope {};
            auto hostLines = std::vector<std::string> {};
            for (auto const typeId: interface.types)
            {
                auto const& type = _resolve.typeAt(typeId);
                if (type.kind != TypeKind::Resource)
                    continue;
                auto const& name = _typeNames.at(typeId);
                out.line(std::format("/// `{}`", type.name));
                out.line(std::format("class {}: public {}::IHostObject", name, Api));
                out.line("{");
                out.line("  public:");
                out.line(std::format("    ~{}() override = default;", name));
                auto methods = NameScope {};
                for (auto const functionId: type.functions)
                {
                    auto const& function = _resolve.functionAt(functionId);
                    if (function.kind != ast::FunctionKind::Method)
                    {
                        if (!plan.directions.contains(Direction::Import))
                            continue;
                        auto pieces = piecesOf(functionId, hostScope, Direction::Import);
                        if (!pieces)
                            return std::unexpected { pieces.error() };
                        auto const result = function.kind == ast::FunctionKind::Constructor
                                                ? constructedResult(functionId)
                                                : pieces->result;
                        hostLines.push_back(std::format("/// `{}`", pieces->linkerName));
                        hostLines.push_back(virtualOf(*pieces, result));
                        continue;
                    }
                    auto pieces = piecesOf(functionId, methods, Direction::Import);
                    if (!pieces)
                        return std::unexpected { pieces.error() };
                    out.line(std::format("    /// `{}`", pieces->linkerName));
                    out.line("    " + virtualOf(*pieces, pieces->result));
                }
                out.line("");
                out.line("  protected:");
                out.line(std::format("    {}() = default;", name));
                out.line(std::format("    {0}({0} const&) = default;", name));
                out.line(std::format("    {0}& operator=({0} const&) = default;", name));
                out.line(std::format("    {0}({0}&&) = default;", name));
                out.line(std::format("    {0}& operator=({0}&&) = default;", name));
                out.line("};");
                out.line("");
            }
            if (plan.directions.contains(Direction::Import))
            {
                for (auto const functionId: interface.functions)
                {
                    auto pieces = piecesOf(functionId, hostScope, Direction::Import);
                    if (!pieces)
                        return std::unexpected { pieces.error() };
                    hostLines.push_back(std::format("/// `{}`", pieces->linkerName));
                    hostLines.push_back(virtualOf(*pieces, pieces->result));
                }
                out.line(std::format("/// The host's implementation of `{}`: its functions, constructors and "
                                     "static functions.",
                                     plan.witPath));
                out.line("class IHost");
                out.line("{");
                out.line("  public:");
                out.line("    virtual ~IHost() = default;");
                for (auto const& line: hostLines)
                    out.line("    " + line);
                out.line("");
                out.line("  protected:");
                out.line("    IHost() = default;");
                out.line("    IHost(IHost const&) = default;");
                out.line("    IHost& operator=(IHost const&) = default;");
                out.line("    IHost(IHost&&) = default;");
                out.line("    IHost& operator=(IHost&&) = default;");
                out.line("};");
                out.line("");
                out.line(std::format(
                    "/// Defines `{}` on @p linker: its resources and functions, each calling @p host,",
                    plan.witPath));
                out.line("/// @p observer (when not null) seeing each call first. @p types outlives the "
                         "linker's definitions.");
                out.line(std::format(
                    "[[nodiscard]] std::expected<void, {}::LinkerError> define({}::Linker& linker,",
                    Api,
                    Api));
                out.line(std::format("                                                       "
                                     "::{}::ResourceTypes const& types,",
                                     _options.cppNamespace));
                out.line("                                                       std::shared_ptr<IHost> "
                         "const& host,");
                out.line("                                                       typed::ICallObserver* "
                         "observer);");
                out.line("");
            }
            if (plan.directions.contains(Direction::Export))
                if (auto exports = exportsDeclaration(out, plan); !exports)
                    return std::unexpected { exports.error() };
            out.line("} // namespace " + plan.cppNamespace);
            return GeneratedFile { .path = plan.file + ".hpp", .contents = out.take() };
        }

        [[nodiscard]] WitResult<void> exportsDeclaration(Emitter& out, InterfacePlan const& plan) const
        {
            auto const& interface = _resolve.interfaceAt(plan.id);
            auto scope = NameScope {};
            auto members = std::vector<std::pair<std::string, std::string>> {};
            out.line(std::format("/// The guest's exports of `{}`, called by the host.", plan.witPath));
            out.line("class Exports");
            out.line("{");
            out.line("  public:");
            out.line(
                "    /// Binds the exports of @p instance; none when one is missing or of another type.");
            out.line(std::format(
                "    [[nodiscard]] static std::optional<Exports> bind({}::ComponentInstance& instance,",
                Api));
            out.line(std::format(
                "                                                     ::{}::ResourceTypes const& types,",
                _options.cppNamespace));
            out.line("                                                     typed::ICallObserver* observer);");
            for (auto const functionId: interface.functions)
            {
                auto pieces = piecesOf(functionId, scope, Direction::Export);
                if (!pieces)
                    return std::unexpected { pieces.error() };
                out.line(std::format("    /// `{}`", pieces->linkerName));
                out.line(std::format("    [[nodiscard]] std::expected<{}, {}::ComponentCallError> {}({});",
                                     pieces->result,
                                     Api,
                                     pieces->cppName,
                                     joinedParameters(*pieces, "")));
                members.emplace_back("_" + pieces->cppName, signatureOf(*pieces, ""));
            }
            out.line("");
            out.line("  private:");
            auto constructorParameters = std::string {};
            for (auto const& [member, signature]: members)
                constructorParameters +=
                    std::format("typed::TypedFunction<{}> {}, ", signature, member.substr(1));
            // An interface of no functions has nothing to observe: its Exports holds nothing.
            if (members.empty())
            {
                out.line("    Exports() = default;");
                out.line("};");
                out.line("");
                return {};
            }
            out.line(std::format("    Exports({}typed::ICallObserver* observer);", constructorParameters));
            out.line("");
            for (auto const& [member, signature]: members)
                out.line(std::format("    typed::TypedFunction<{}> {};", signature, member));
            out.line("    typed::ICallObserver* _observer;");
            out.line("};");
            out.line("");
            return {};
        }

        [[nodiscard]] static std::string signatureOf(FunctionPieces const& pieces, std::string_view first)
        {
            auto text = std::string { first };
            for (auto const& type: pieces.paramTypes)
                text += std::format("{}{}", text.empty() ? "" : ", ", type);
            return std::format("{}({})", pieces.result, text);
        }

        // ---- interface source ------------------------------------------------------------------------

        [[nodiscard]] std::string observe(FunctionId id, Direction direction, std::string_view observer) const
        {
            return std::format("if ({0} != nullptr) {0}->reached(::{1}::boundFunctions()[{2}]);",
                               observer,
                               _options.cppNamespace,
                               _rows.at(std::pair { id, direction }).first);
        }

        [[nodiscard]] static std::string namesArray(FunctionPieces const& pieces, ast::FunctionKind kind)
        {
            auto const withSelf = kind == ast::FunctionKind::Method;
            auto names = std::string {};
            if (withSelf)
                names = "\"self\"";
            for (auto const& name: pieces.witNames)
                names += std::format("{}\"{}\"", names.empty() ? "" : ", ", name);
            auto const count = pieces.witNames.size() + (withSelf ? 1 : 0);
            return std::format("std::array<std::string_view, {}> {{ {} }}", count, names);
        }

        /// Emits `defineFunction<index>()`, which defines one function on the linker: one function each, so
        /// that define() is a table of them rather than one function of every lambda.
        void defineFunction(Emitter& out,
                            InterfacePlan const& plan,
                            FunctionId id,
                            FunctionPieces const& pieces,
                            std::size_t index) const
        {
            auto const& function = _resolve.functionAt(id);
            auto const isMethod = function.kind == ast::FunctionKind::Method;
            auto const isConstructor = function.kind == ast::FunctionKind::Constructor;
            auto const resource = function.resource ? resourceClass(*function.resource) : std::string {};
            auto const member = function.resource ? _resourceMembers.at(*function.resource) : std::string {};
            auto const signature = isMethod ? signatureOf(pieces, std::format("typed::Borrow<{}>", resource))
                                            : signatureOf(pieces, "");
            out.line(std::format("/// Defines `{}#{}`.", plan.witPath, pieces.linkerName));
            out.line(std::format(
                "[[nodiscard]] std::expected<void, {}::LinkerError> defineFunction{}({}::Linker& linker,",
                Api,
                index,
                Api));
            out.line(std::format("    ::{}::ResourceTypes const& types,", _options.cppNamespace));
            out.line(std::format("    std::shared_ptr<IHost> const& {},", isMethod ? "/* host */" : "host"));
            out.line("    typed::ICallObserver* observer)");
            out.open("");
            out.line(std::format("auto const names = {};", namesArray(pieces, function.kind)));
            out.line(std::format("auto const spec = typed::{}<{}>(linker, types.bound, names);",
                                 (pieces.asyncness == ast::Asyncness::Async) ? "asyncFunctionType"
                                                                             : "functionType",
                                 signature));
            out.line("if (!spec)");
            out.line("    return std::unexpected { spec.error() };");
            // A method reaches its object, not the host.
            auto const captures = std::format("[{}observer{}]",
                                              isMethod ? "" : "host, ",
                                              member.empty() ? "" : std::format(", type = types.{}", member));
            auto const parameters = joinedParameters(
                pieces,
                isMethod
                    ? std::format("{}::HostComponentContext& context, typed::Borrow<{}> self", Api, resource)
                    : std::format("{}::HostComponentContext& context", Api));
            auto const returned = std::format("typed::HostResult<{}>", pieces.result);
            // A blocking row is a task over a synchronous type: the guest's lower of it waits on its thread.
            auto const isTask = pieces.body == HostBody::Task;
            out.line(
                std::format("auto defined = linker.{}(", isTask ? "defineAsyncFunction" : "defineFunction"));
            out.line(std::format("    \"{}#{}\",", plan.witPath, pieces.linkerName));
            out.line("    *spec,");
            out.line(std::format(
                "    typed::{}<{}>(", isTask ? "makeTaskHostFunction" : "makeTypedHostFunction", signature));
            out.line(std::format("        {}({}){} -> {}",
                                 captures,
                                 parameters,
                                 isTask ? "" : " noexcept",
                                 isTask ? std::format("::core::async::Task<{}>", returned) : returned));
            out.line("        {");
            out.line("            " + observe(id, Direction::Import, "observer"));
            out.line("            auto call = typed::HostCall { context };");
            if (isMethod)
            {
                out.line(
                    std::format("            auto* const object = call.object<{}>(type, self);", resource));
                out.line("            if (object == nullptr)");
                out.line(isTask ? std::format("                return "
                                              "typed::failedTask<{}>(typed::bindingFailure(typed::"
                                              "BindingFailureCode::NoObject));",
                                              pieces.result)
                                : "                return std::unexpected { "
                                  "typed::bindingFailure(typed::BindingFailureCode::NoObject) };");
                out.line(std::format(
                    "            return object->{}({});", pieces.cppName, movedArguments(pieces, "call")));
            }
            else if (isConstructor && !function.result)
            {
                out.line(std::format(
                    "            auto made = host->{}({});", pieces.cppName, movedArguments(pieces, "call")));
                out.line("            if (!made)");
                out.line("                return std::unexpected { made.error() };");
                out.line("            return call.adopt(type, std::move(*made));");
            }
            else if (isConstructor)
            {
                out.line(std::format(
                    "            auto made = host->{}({});", pieces.cppName, movedArguments(pieces, "call")));
                out.line("            if (!made)");
                out.line("                return std::unexpected { made.error() };");
                out.line("            if (!*made)");
                out.line(
                    std::format("                return {} {{ std::unexpect, std::move(made->error()) }};",
                                pieces.result));
                out.line("            auto adopted = call.adopt(type, std::move(**made));");
                out.line("            if (!adopted)");
                out.line("                return std::unexpected { adopted.error() };");
                out.line(std::format("            return {} {{ std::move(*adopted) }};", pieces.result));
            }
            else
                out.line(std::format(
                    "            return host->{}({});", pieces.cppName, movedArguments(pieces, "call")));
            out.line("        }));");
            out.line("return defined;");
            out.close();
            out.line("");
        }

        /// The definitions of an imported interface: a definer per function, then define().
        [[nodiscard]] WitResult<void> importDefinitions(Emitter& out, InterfacePlan const& plan) const
        {
            auto const& interface = _resolve.interfaceAt(plan.id);
            // A parameter nothing below uses is unnamed: an interface of types alone defines nothing,
            // one of resources without functions calls no definer.
            auto const& types = interface.types;
            auto const isResource = [&](TypeId type) {
                return _resolve.typeAt(type).kind == TypeKind::Resource;
            };
            auto const hasResources = std::ranges::any_of(types, isResource);
            auto const hasFunctions =
                !interface.functions.empty() || std::ranges::any_of(types, [&](TypeId type) {
                    return isResource(type) && !_resolve.typeAt(type).functions.empty();
                });
            auto const named = [](bool used, std::string_view name) {
                return used ? std::string { name } : std::format("/* {} */", name);
            };
            auto hostScope = NameScope {};
            auto functions = std::vector<FunctionId> {};
            for (auto const typeId: interface.types)
                if (_resolve.typeAt(typeId).kind == TypeKind::Resource)
                    functions.insert(functions.end(),
                                     _resolve.typeAt(typeId).functions.begin(),
                                     _resolve.typeAt(typeId).functions.end());
            functions.insert(functions.end(), interface.functions.begin(), interface.functions.end());
            if (!functions.empty())
            {
                out.line("namespace");
                out.line("{");
                out.line("");
                auto methodScopes = std::map<TypeId, NameScope> {};
                for (auto const& [index, functionId]: core::views::enumerate(functions))
                {
                    auto const& function = _resolve.functionAt(functionId);
                    auto& scope = function.kind == ast::FunctionKind::Method
                                      ? methodScopes[*function.resource]
                                      : hostScope;
                    auto pieces = piecesOf(functionId, scope, Direction::Import);
                    if (!pieces)
                        return std::unexpected { pieces.error() };
                    defineFunction(out, plan, functionId, *pieces, static_cast<std::size_t>(index));
                }
                out.line("} // namespace");
                out.line("");
            }
            out.line(std::format("std::expected<void, {}::LinkerError> define({}::Linker& {},",
                                 Api,
                                 Api,
                                 named(hasResources || hasFunctions, "linker")));
            out.line(std::format("                                       ::{}::ResourceTypes const& {},",
                                 _options.cppNamespace,
                                 named(hasResources || hasFunctions, "types")));
            out.line(std::format("                                       std::shared_ptr<IHost> const& {},",
                                 named(hasFunctions, "host")));
            out.line(std::format("                                       typed::ICallObserver* {})",
                                 named(hasFunctions, "observer")));
            out.open("");
            for (auto const typeId: interface.types)
            {
                if (_resolve.typeAt(typeId).kind != TypeKind::Resource)
                    continue;
                out.line(std::format("if (auto defined = linker.defineResource(\"{}\", types.{}); !defined)",
                                     _resourcePaths.at(typeId),
                                     _resourceMembers.at(typeId)));
                out.line("    return defined;");
            }
            if (!functions.empty())
            {
                out.line(std::format("using Definer = std::expected<void, {}::LinkerError> (*)({}::Linker&, "
                                     "::{}::ResourceTypes const&, std::shared_ptr<IHost> const&, "
                                     "typed::ICallObserver*);",
                                     Api,
                                     Api,
                                     _options.cppNamespace));
                out.line(std::format("static constexpr auto Definers = std::array<Definer, {}> {{",
                                     functions.size()));
                for (auto const index: std::views::iota(std::size_t { 0 }, functions.size()))
                    out.line(std::format("    &defineFunction{},", index));
                out.line("};");
                out.line("for (auto const definer: Definers)");
                out.line("    if (auto defined = definer(linker, types, host, observer); !defined)");
                out.line("        return defined;");
            }
            out.line("return {};");
            out.close();
            out.line("");
            return {};
        }

        [[nodiscard]] WitResult<GeneratedFile> interfaceSource(InterfacePlan const& plan)
        {
            auto const& interface = _resolve.interfaceAt(plan.id);
            auto out = Emitter {};
            out.line(_options.headerComment);
            out.line(std::format("#include <{}/{}.hpp>", _options.includePrefix, plan.file));
            out.line("");
            out.line("#include <array>");
            out.line("#include <string_view>");
            out.line("#include <utility>");
            out.line("");
            if (hasAsync(plan.id))
                out.line("#include <isoline/component/api/typed/AsyncTask.hpp>");
            out.line(std::format("#include <{}/BoundFunctions.hpp>", _options.includePrefix));
            out.line("");
            out.line("namespace " + plan.cppNamespace);
            out.line("{");
            out.line("");
            if (plan.directions.contains(Direction::Import))
                if (auto defined = importDefinitions(out, plan); !defined)
                    return std::unexpected { defined.error() };
            if (plan.directions.contains(Direction::Export))
            {
                auto scope = NameScope {};
                auto all = std::vector<FunctionPieces> {};
                for (auto const functionId: interface.functions)
                {
                    auto pieces = piecesOf(functionId, scope, Direction::Export);
                    if (!pieces)
                        return std::unexpected { pieces.error() };
                    all.push_back(*pieces);
                }
                // The constructor.
                auto parameters = std::string {};
                auto initializers = std::string {};
                for (auto const& pieces: all)
                {
                    parameters +=
                        std::format("typed::TypedFunction<{}> {}, ", signatureOf(pieces, ""), pieces.cppName);
                    initializers += std::format("_{0} {{ std::move({0}) }}, ", pieces.cppName);
                }
                if (!all.empty())
                {
                    out.line(std::format("Exports::Exports({}typed::ICallObserver* observer):", parameters));
                    out.line(std::format("    {}_observer {{ observer }}", initializers));
                    out.open("");
                    out.close();
                    out.line("");
                }
                out.line(std::format("std::optional<Exports> Exports::bind({}::ComponentInstance& instance,",
                                     Api));
                out.line(std::format("                                     ::{}::ResourceTypes const& types,",
                                     _options.cppNamespace));
                out.line("                                     typed::ICallObserver* observer)");
                out.open("");
                auto arguments = std::string {};
                for (auto const& pieces: all)
                {
                    out.line(std::format(
                        "auto {} = typed::TypedFunction<{}>::bind(instance, \"{}#{}\", types.bound);",
                        pieces.cppName,
                        signatureOf(pieces, ""),
                        plan.witPath,
                        pieces.linkerName));
                    out.line(std::format("if (!{})", pieces.cppName));
                    out.line("    return std::nullopt;");
                    arguments += std::format("std::move(*{}), ", pieces.cppName);
                }
                if (all.empty())
                {
                    out.line("static_cast<void>(instance), static_cast<void>(types), "
                             "static_cast<void>(observer);");
                    out.line("return Exports {};");
                }
                else
                    out.line(std::format("return Exports {{ {}observer }};", arguments));
                out.close();
                for (auto const [index, functionId]: core::views::enumerate(interface.functions))
                {
                    auto const& pieces = all[static_cast<std::size_t>(index)];
                    out.line("");
                    out.line(std::format("std::expected<{}, {}::ComponentCallError> Exports::{}({})",
                                         pieces.result,
                                         Api,
                                         pieces.cppName,
                                         joinedParameters(pieces, "")));
                    out.open("");
                    out.line(observe(functionId, Direction::Export, "_observer"));
                    out.line(std::format("return _{}({});", pieces.cppName, movedArguments(pieces, "")));
                    out.close();
                }
                out.line("");
            }
            out.line("} // namespace " + plan.cppNamespace);
            return GeneratedFile { .path = plan.file + ".cpp", .contents = out.take() };
        }

        // ---- world files -----------------------------------------------------------------------------

        [[nodiscard]] InterfacePlan const& planOf(InterfaceId id) const
        {
            return *std::ranges::find(_interfaces, id, &InterfacePlan::id);
        }

        [[nodiscard]] GeneratedFile resourceTypesHeader() const
        {
            auto out = Emitter {};
            out.line(_options.headerComment);
            out.line("#pragma once");
            out.line("");
            out.line("#include <isoline/component/api/ComponentStore.hpp>");
            out.line("#include <isoline/component/api/Typed.hpp>");
            out.line("");
            out.line("namespace " + _options.cppNamespace);
            out.line("{");
            out.line("namespace typed = ::isoline::component::api::typed;");
            out.line("} // namespace " + _options.cppNamespace);
            out.line("");
            for (auto const resource: _resources)
            {
                auto const owner = *_resolve.typeAt(resource).owner;
                out.line(std::format("namespace {}", _namespaceOf.at(owner)));
                out.line("{");
                out.line(std::format("class {};", _typeNames.at(resource)));
                out.line(std::format("}} // namespace {}", _namespaceOf.at(owner)));
                out.line("");
            }
            out.line("namespace " + _options.cppNamespace);
            out.line("{");
            out.line("");
            out.line("/// The world's host resource types (D4): one identity per resource, shared by every "
                     "interface that");
            out.line("/// names it. Made once (create()) and passed to every define() and Exports::bind().");
            out.line("struct ResourceTypes");
            out.line("{");
            auto classes = std::string {};
            for (auto const resource: _resources)
            {
                out.line(std::format("    {}::HostResourceType {}; ///< `{}`",
                                     Api,
                                     _resourceMembers.at(resource),
                                     _resourcePaths.at(resource)));
                classes += std::format("{}{}", classes.empty() ? "" : ", ", resourceClass(resource));
            }
            out.line(
                std::format("    typed::ResourceTypes<{}> bound; ///< The same, by C++ class.", classes));
            out.line("");
            out.line("    /// Every resource type, object-backed.");
            out.line("    [[nodiscard]] static ResourceTypes create();");
            out.line("};");
            out.line("");
            out.line("} // namespace " + _options.cppNamespace);
            return GeneratedFile { .path = "ResourceTypes.hpp", .contents = out.take() };
        }

        [[nodiscard]] GeneratedFile resourceTypesSource() const
        {
            auto out = Emitter {};
            out.line(_options.headerComment);
            out.line(std::format("#include <{}/ResourceTypes.hpp>", _options.includePrefix));
            out.line("");
            out.line("namespace " + _options.cppNamespace);
            out.line("{");
            out.line("");
            out.line("ResourceTypes ResourceTypes::create()");
            out.open("");
            auto members = std::string {};
            auto bound = std::string {};
            for (auto const resource: _resources)
            {
                auto const& member = _resourceMembers.at(resource);
                out.line(std::format("auto {} = {}::HostResourceType::objectBacked(\"{}\");",
                                     member,
                                     Api,
                                     _resourcePaths.at(resource)));
                members += std::format(".{0} = {0}, ", member);
                bound += std::format("{}{}", bound.empty() ? "" : ", ", member);
            }
            out.line(
                std::format("return ResourceTypes {{ {}.bound = decltype(ResourceTypes::bound) {{ {} }} }};",
                            members,
                            bound));
            out.close();
            out.line("");
            out.line("} // namespace " + _options.cppNamespace);
            return GeneratedFile { .path = "ResourceTypes.cpp", .contents = out.take() };
        }

        [[nodiscard]] GeneratedFile boundFunctionsHeader() const
        {
            auto out = Emitter {};
            out.line(_options.headerComment);
            out.line("#pragma once");
            out.line("");
            out.line("#include <span>");
            out.line("");
            out.line("#include <isoline/component/api/Bindings.hpp>");
            out.line("");
            out.line("namespace " + _options.cppNamespace);
            out.line("{");
            out.line("");
            out.line("/// Every function the world binds, one row per (path, direction) (D11).");
            out.line("[[nodiscard]] std::span<::isoline::component::api::typed::BoundFunction const> "
                     "boundFunctions() noexcept;");
            out.line("");
            out.line("} // namespace " + _options.cppNamespace);
            return GeneratedFile { .path = "BoundFunctions.hpp", .contents = out.take() };
        }

        [[nodiscard]] GeneratedFile boundFunctionsSource() const
        {
            auto ordered = std::vector<QualifiedFunction> {};
            for (auto const& [key, row]: _rows)
                ordered.push_back(row.second);
            std::ranges::sort(ordered, {}, [&](QualifiedFunction const& function) {
                return _rows.at(std::pair { function.function, function.direction }).first;
            });
            auto out = Emitter {};
            out.line(_options.headerComment);
            out.line(std::format("#include <{}/BoundFunctions.hpp>", _options.includePrefix));
            out.line("");
            out.line("#include <array>");
            out.line("");
            out.line("namespace " + _options.cppNamespace);
            out.line("{");
            out.line("");
            out.line(
                "std::span<::isoline::component::api::typed::BoundFunction const> boundFunctions() noexcept");
            out.open("");
            out.line("using ::isoline::component::api::typed::BindingAsyncness;");
            out.line("using ::isoline::component::api::typed::BindingDirection;");
            out.line("using ::isoline::component::api::typed::BoundFunction;");
            out.line(std::format("static constexpr auto Rows = std::array<BoundFunction, {}> {{ {{",
                                 ordered.size()));
            for (auto const& function: ordered)
                out.line(
                    std::format("    BoundFunction {{ \"{}\", BindingDirection::{}, BindingAsyncness::{} }},",
                                function.path,
                                function.direction == Direction::Import ? "Import" : "Export",
                                function.asyncness == ast::Asyncness::Async ? "Async" : "Sync"));
            out.line("} };");
            out.line("return Rows;");
            out.close();
            out.line("");
            out.line("} // namespace " + _options.cppNamespace);
            return GeneratedFile { .path = "BoundFunctions.cpp", .contents = out.take() };
        }

        Resolve const& _resolve;
        WorldId _world;
        GeneratorOptions const& _options;
        TypePrinter _printer;
        InterfaceId _current = 0;
        std::vector<InterfacePlan> _interfaces {};
        std::map<InterfaceId, std::string> _namespaceOf {};
        std::map<TypeId, std::string> _typeNames {};
        std::map<TypeId, std::string>
            _descriptorNames {}; ///< `<Type>Fields`, of each type hasDescriptor() names.
        std::vector<TypeId> _resources {};
        std::map<TypeId, std::string> _resourceMembers {};
        std::map<TypeId, std::string> _resourcePaths {};
        std::map<std::pair<FunctionId, Direction>, std::pair<std::size_t, QualifiedFunction>> _rows {};
        std::set<FunctionId> _blocking {}; ///< The imports implemented as tasks over a synchronous type.
    };

} // namespace

WitResult<std::vector<GeneratedFile>> generate(Resolve const& resolve,
                                               WorldId world,
                                               GeneratorOptions const& options)
{
    return Generator { resolve, world, options }.run();
}

} // namespace isoline::wit::generator
