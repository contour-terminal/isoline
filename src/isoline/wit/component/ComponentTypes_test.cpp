// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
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

#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/Subtyping.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitLimits.hpp>
#include <isoline/wit/component/ComponentTypes.hpp>
#include <isoline/wit/testing/WitSources.hpp>

namespace types = isoline::component::types;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentLimits;
using isoline::wit::Resolve;
using isoline::wit::TypeKind;
using isoline::wit::component::ComponentTypeBuilder;
using isoline::wit::component::LinkerResourceBinding;
using isoline::wit::testing::HostWorld;
using isoline::wit::testing::vendoredWasi;

namespace
{

/// The vendored packages the oracle encodes, one tests/wit/oracle/<package>.wit.wasm each.
constexpr auto OraclePackages =
    std::to_array<std::string_view>({ "cli", "clocks", "filesystem", "http", "random", "sockets" });

Resolve resolveVendored()
{
    auto resolved = isoline::wit::resolve(
        vendoredWasi(ISOLINE_SOURCE_DIR, HostWorld::Excluded), {}, isoline::wit::WitLimits {});
    if (!resolved)
        FAIL(isoline::wit::describe(resolved.error()));
    return std::move(*resolved);
}

std::shared_ptr<isoline::component::validate::ValidatedComponent const> loadOracle(std::string_view package)
{
    auto const text =
        isoline::wit::testing::readSourceFile(std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "wit"
                                              / "oracle" / (std::string { package } + ".wit.wasm"));
    REQUIRE_FALSE(text.empty());
    auto const bytes = std::as_bytes(std::span { text.data(), text.size() });
    auto const features = ComponentFeatureSet::wasi03();
    auto pool = isoline::component::binary::decodeComponent(bytes, features, ComponentLimits {});
    REQUIRE(pool.has_value());
    auto coreModules = isoline::component::validate::testing::CoreModuleValidator {};
    auto validated = isoline::component::validate::validateComponent(
        std::move(*pool), features, ComponentLimits {}, coreModules);
    REQUIRE(validated.has_value());
    return *validated;
}

/// A function export's name, as the component model spells it, split into its resource and name.
struct ExportName
{
    std::string resource; ///< The resource; empty for a freestanding function.
    std::string function; ///< The function; `constructor` for a constructor.
};

ExportName splitExport(std::string const& name)
{
    auto const bracket = name.find(']');
    if (name.starts_with("[constructor]"))
        return ExportName { .resource = name.substr(bracket + 1), .function = "constructor" };
    if (name.starts_with("[method]") || name.starts_with("[static]"))
    {
        auto const rest = name.substr(bracket + 1);
        auto const dot = rest.find('.');
        return ExportName { .resource = rest.substr(0, dot), .function = rest.substr(dot + 1) };
    }
    return ExportName { .resource = {}, .function = name };
}

/// The function of an interface an export names.
std::optional<isoline::wit::FunctionId> findFunction(Resolve const& graph,
                                                     isoline::wit::Interface const& interface,
                                                     ExportName const& name)
{
    if (name.resource.empty())
    {
        for (auto const id: interface.functions)
            if (graph.functionAt(id).name == name.function)
                return id;
        return std::nullopt;
    }
    for (auto const typeId: interface.types)
    {
        auto const& type = graph.typeAt(typeId);
        if (type.kind != TypeKind::Resource || type.name != name.resource)
            continue;
        for (auto const id: type.functions)
            if (graph.functionAt(id).name == name.function)
                return id;
    }
    return std::nullopt;
}

/// Compares every function of every interface of the oracles with the builder's, both ways, under one
/// mapping of the oracle's resources to the builder's per interface.
/// @return The functions compared, by their export paths.
std::set<std::string> compareWithOracle(Resolve const& graph)
{
    auto compared = std::set<std::string> {};
    for (auto const package: OraclePackages)
    {
        INFO(package);
        auto const oracle = loadOracle(package);
        auto const& oracleTypes = oracle->types;
        for (auto const& rootExport: oracle->type.exports)
        {
            auto const* wrapper = std::get_if<types::TypeExtern>(&rootExport.type);
            if (!wrapper || !std::holds_alternative<types::ComponentTypeId>(wrapper->type))
                continue;
            auto const& wrapped = oracleTypes[std::get<types::ComponentTypeId>(wrapper->type)];
            REQUIRE(wrapped.exports.size() == 1);
            auto const* instance = std::get_if<types::InstanceTypeId>(&wrapped.exports.front().type);
            if (!instance)
                continue; // A world.
            auto const qualified = wrapped.exports.front().name.str();
            INFO(qualified);
            auto const interfaceId = graph.findInterface(qualified);
            REQUIRE(interfaceId.has_value());
            auto const& interface = graph.interfaceAt(*interfaceId);

            auto ours = types::TypeArena { ComponentLimits {} };
            auto builder = ComponentTypeBuilder { graph, ours };
            auto toOurs = isoline::component::validate::ResourceMapping {};
            auto toOracle = isoline::component::validate::ResourceMapping {};
            for (auto const& entry: oracleTypes[*instance].exports)
            {
                auto const* type = std::get_if<types::TypeExtern>(&entry.type);
                if (!type || !std::holds_alternative<types::ResourceTypeId>(type->type))
                    continue;
                auto const named = std::ranges::find_if(
                    interface.types, [&](auto id) { return graph.typeAt(id).name == entry.name.str(); });
                REQUIRE(named != interface.types.end());
                auto const resource = builder.resource(*named);
                REQUIRE(resource.has_value());
                toOurs.bind(std::get<types::ResourceTypeId>(type->type), *resource);
                toOracle.bind(*resource, std::get<types::ResourceTypeId>(type->type));
            }
            for (auto const& entry: oracleTypes[*instance].exports)
            {
                auto const* function = std::get_if<types::FunctionTypeId>(&entry.type);
                if (!function)
                    continue;
                INFO(entry.name.str());
                auto const id = findFunction(graph, interface, splitExport(entry.name.str()));
                REQUIRE(id.has_value());
                auto spec = builder.function(*id);
                REQUIRE(spec.has_value());
                auto info = types::FunctionTypeInfo {};
                info.asyncness = spec->asyncness;
                for (auto const& [label, param]: spec->params)
                    info.params.emplace_back(label, param);
                info.result = spec->result;
                auto const added = ours.add(std::move(info));
                REQUIRE(added.has_value());
                auto forwards = isoline::component::validate::TypeRelation {
                    ours, oracleTypes, toOurs, ComponentLimits {}
                };
                CHECK(forwards.isSubtype(types::ExternType { *added }, types::ExternType { *function })
                          .has_value());
                auto backwards = isoline::component::validate::TypeRelation {
                    oracleTypes, ours, toOracle, ComponentLimits {}
                };
                CHECK(backwards.isSubtype(types::ExternType { *function }, types::ExternType { *added })
                          .has_value());
                compared.insert(qualified + "#" + entry.name.str());
            }
        }
    }
    return compared;
}

} // namespace

TEST_CASE("ComponentTypes.matchWasmToolsEncoding")
{
    auto const graph = resolveVendored();
    auto const compared = compareWithOracle(graph);
    // Every function of the pin but timezone's three, which the oracle leaves out as this build does.
    CHECK(compared.size() == 127);
}

TEST_CASE("ComponentTypes.resourceIdentityPerInterface")
{
    auto const graph = resolveVendored();
    auto arena = types::TypeArena { ComponentLimits {} };
    auto builder = ComponentTypeBuilder { graph, arena };
    auto const& filesystemTypes = graph.interfaceAt(*graph.findInterface("wasi:filesystem/types@0.3.2"));
    auto const& preopens = graph.interfaceAt(*graph.findInterface("wasi:filesystem/preopens@0.3.2"));
    auto const named = [&](isoline::wit::Interface const& interface) {
        return *std::ranges::find_if(interface.types,
                                     [&](auto id) { return graph.typeAt(id).name == "descriptor"; });
    };
    auto const defined = builder.resource(named(filesystemTypes));
    auto const used = builder.resource(named(preopens));
    REQUIRE(defined.has_value());
    REQUIRE(used.has_value());
    CHECK(*defined == *used);
    auto const definedType = builder.type(named(filesystemTypes));
    auto const usedType = builder.type(named(preopens));
    REQUIRE(definedType.has_value());
    REQUIRE(usedType.has_value());
    CHECK(*definedType == *usedType);
    auto const notResource = builder.resource(filesystemTypes.types.front());
    CHECK_FALSE(notResource.has_value());
}

TEST_CASE("ComponentTypes.asyncFunctionsAreAsync")
{
    auto const graph = resolveVendored();
    auto arena = types::TypeArena { ComponentLimits {} };
    auto builder = ComponentTypeBuilder { graph, arena };
    auto const& filesystemTypes = graph.interfaceAt(*graph.findInterface("wasi:filesystem/types@0.3.2"));
    auto const descriptor = std::ranges::find_if(
        filesystemTypes.types, [&](auto id) { return graph.typeAt(id).name == "descriptor"; });
    auto const functionNamed = [&](std::string_view name) {
        for (auto const id: graph.typeAt(*descriptor).functions)
            if (graph.functionAt(id).name == name)
                return id;
        FAIL(name);
        return isoline::wit::FunctionId { 0 };
    };
    auto const getFlags = builder.function(functionNamed("get-flags"));
    REQUIRE(getFlags.has_value());
    CHECK(getFlags->asyncness == isoline::component::binary::Asyncness::Async);
    REQUIRE_FALSE(getFlags->params.empty());
    CHECK(getFlags->params.front().first == "self");
    CHECK(arena[getFlags->params.front().second].kind == types::ValueKind::Borrow);
    auto const readViaStream = builder.function(functionNamed("read-via-stream"));
    REQUIRE(readViaStream.has_value());
    CHECK(readViaStream->asyncness == isoline::component::binary::Asyncness::Sync);
}

namespace
{

/// One function of `x:y/i` (ComponentTypesSource) built under limits too small for it.
struct CappedFunctionRow
{
    std::string_view function; ///< Its name in the P13 map's spelling, without the interface.
    ComponentLimits limits;    ///< The arena's limits.
};

constexpr auto ComponentTypesSource = std::string_view { "package x:y;\n"
                                                         "interface i {\n"
                                                         "  resource r { constructor(); m: func(); }\n"
                                                         "  deep: func(x: list<list<list<u32>>>);\n"
                                                         "  deep-result: func() -> list<list<list<u32>>>;\n"
                                                         "  bare: func() -> future;\n"
                                                         "}\n" };

/// Limits with no resource type at all.
[[nodiscard]] ComponentLimits noResources()
{
    auto limits = ComponentLimits {};
    limits.maxResourceTypes = 0;
    return limits;
}

/// Limits under which a list of a list is too deep.
[[nodiscard]] ComponentLimits shallow()
{
    auto limits = ComponentLimits {};
    limits.maxTypeDepth = 2;
    return limits;
}

/// The function of `x:y/i` named @p name: a freestanding one, or a resource's as `r.name`.
[[nodiscard]] isoline::wit::FunctionId functionOf(Resolve const& graph, std::string_view name)
{
    auto const& interface = graph.interfaceAt(*graph.findInterface("x:y/i"));
    for (auto const id: interface.functions)
        if (graph.functionAt(id).name == name)
            return id;
    for (auto const type: interface.types)
        for (auto const id: graph.typeAt(type).functions)
            if (std::string { "r." } + graph.functionAt(id).name == name)
                return id;
    FAIL(name);
    return isoline::wit::FunctionId { 0 };
}

} // namespace

TEST_CASE("ComponentTypes.capsRefuseWhatExceedsThem")
{
    auto const packages = std::vector { isoline::wit::testing::packageOf("a.wit", ComponentTypesSource) };
    auto const graph = isoline::wit::resolve(packages, {}, isoline::wit::WitLimits {});
    REQUIRE(graph.has_value());
    auto const rows = std::to_array<CappedFunctionRow>({
        { .function = "deep", .limits = shallow() },
        { .function = "deep-result", .limits = shallow() },
        { .function = "r.constructor", .limits = noResources() },
        { .function = "r.m", .limits = noResources() },
    });
    for (auto const& row: rows)
    {
        INFO(row.function);
        auto arena = types::TypeArena { row.limits };
        auto builder = ComponentTypeBuilder { *graph, arena };
        auto const built = builder.function(functionOf(*graph, row.function));
        REQUIRE_FALSE(built.has_value());
        CHECK(built.error().code == isoline::wit::WitErrorCode::UnsupportedFeature);
        CHECK(built.error().subject.starts_with("a type past the component limit"));
    }
}

TEST_CASE("ComponentTypes.futureWithoutPayloadHasNoChild")
{
    auto const packages = std::vector { isoline::wit::testing::packageOf("a.wit", ComponentTypesSource) };
    auto const graph = isoline::wit::resolve(packages, {}, isoline::wit::WitLimits {});
    REQUIRE(graph.has_value());
    auto arena = types::TypeArena { ComponentLimits {} };
    auto builder = ComponentTypeBuilder { *graph, arena };
    auto const bare = builder.function(functionOf(*graph, "bare"));
    REQUIRE(bare.has_value());
    REQUIRE(bare->result.has_value());
    CHECK(arena[*bare->result].kind == types::ValueKind::Future);
    CHECK(arena[*bare->result].children.empty());
}

namespace
{

/// A host's package: a resource the host binds, one it does not, and functions over both.
constexpr auto HostPackage = std::string_view { R"(package local:host;

interface api {
    resource counter {
        constructor();
        get: func() -> u32;
    }
    resource loose;
    make: func() -> counter;
    peek: func(c: borrow<counter>) -> u32;
    spare: func() -> loose;
}
)" };

/// HostPackage, resolved.
Resolve resolveHost()
{
    auto const sources = std::to_array<isoline::wit::PackageSource>(
        { isoline::wit::PackageSource { .files = { isoline::wit::SourceFile {
                                            .path = "host.wit", .text = std::string { HostPackage } } } } });
    auto resolved = isoline::wit::resolve(sources, {}, isoline::wit::WitLimits {});
    if (!resolved)
        FAIL(isoline::wit::describe(resolved.error()));
    return std::move(*resolved);
}

/// The named type @p name of @p interface.
isoline::wit::TypeId typeNamed(Resolve const& graph,
                               isoline::wit::Interface const& interface,
                               std::string_view name)
{
    auto const found =
        std::ranges::find_if(interface.types, [&](auto id) { return graph.typeAt(id).name == name; });
    REQUIRE(found != interface.types.end());
    return *found;
}

/// The freestanding function @p name of @p interface, or the method @p name of @p resource.
isoline::wit::FunctionId functionNamed(Resolve const& graph,
                                       std::span<isoline::wit::FunctionId const> functions,
                                       std::string_view name)
{
    auto const found =
        std::ranges::find_if(functions, [&](auto id) { return graph.functionAt(id).name == name; });
    REQUIRE(found != functions.end());
    return *found;
}

} // namespace

TEST_CASE("ComponentTypes.boundResourceIsTheLinkersHostType")
{
    auto const graph = resolveHost();
    auto const& api = graph.interfaceAt(*graph.findInterface("local:host/api"));
    auto const counterId = typeNamed(graph, api, "counter");
    auto linker = isoline::component::api::Linker { isoline::component::api::ComponentConfig {} };
    auto const counter = isoline::component::api::HostResourceType { "counter", nullptr };
    auto binding = LinkerResourceBinding { linker, { { counterId, counter } } };
    auto builder = ComponentTypeBuilder { graph, linker.types(), &binding };
    auto const own = linker.ownType(counter);
    auto const borrow = linker.borrowType(counter);
    REQUIRE(own.has_value());
    REQUIRE(borrow.has_value());

    // The resource named as a value, and `own` of it, are the linker's own type of the host's resource.
    auto const made = builder.function(functionNamed(graph, api.functions, "make"));
    REQUIRE(made.has_value());
    CHECK(made->result == *own);
    // `borrow` of it is the linker's borrow type.
    auto const peeked = builder.function(functionNamed(graph, api.functions, "peek"));
    REQUIRE(peeked.has_value());
    REQUIRE(peeked->params.size() == 1);
    CHECK(peeked->params.front().second == *borrow);
    // A method's `self` borrows it, and a constructor returns an own of it.
    auto const& methods = graph.typeAt(counterId).functions;
    auto const got = builder.function(functionNamed(graph, methods, "get"));
    REQUIRE(got.has_value());
    REQUIRE_FALSE(got->params.empty());
    CHECK(got->params.front().second == *borrow);
    auto const constructed = builder.function(functionNamed(graph, methods, "constructor"));
    REQUIRE(constructed.has_value());
    CHECK(constructed->result == *own);
    // The resource type is the linker's too.
    auto const resource = builder.resource(counterId);
    REQUIRE(resource.has_value());
    CHECK(linker.types()[*own].resource == *resource);
}

TEST_CASE("ComponentTypes.unboundResourceIsMinted")
{
    auto const graph = resolveHost();
    auto const& api = graph.interfaceAt(*graph.findInterface("local:host/api"));
    auto linker = isoline::component::api::Linker { isoline::component::api::ComponentConfig {} };
    auto const counter = isoline::component::api::HostResourceType { "counter", nullptr };
    auto binding = LinkerResourceBinding { linker, { { typeNamed(graph, api, "counter"), counter } } };
    auto builder = ComponentTypeBuilder { graph, linker.types(), &binding };
    auto const spare = builder.function(functionNamed(graph, api.functions, "spare"));
    REQUIRE(spare.has_value());
    REQUIRE(spare->result.has_value());
    auto const own = linker.ownType(counter);
    REQUIRE(own.has_value());
    CHECK(*spare->result != *own);
    CHECK(linker.types()[*spare->result].kind == types::ValueKind::Own);
}
