// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/Functions.hpp>

#include <string>
#include <variant>
#include <vector>

#include <isoline/wit/Resolve.hpp>

namespace isoline::wit
{

namespace
{

    /// An interface's path as the P13 map spells it: `namespace:package/interface`, without a version;
    /// a world's inline interface by its import or export name.
    [[nodiscard]] std::string pathOf(Interface const& interface)
    {
        if (!interface.package)
            return interface.name;
        return interface.package->packageNamespace + ":" + interface.package->name + "/" + interface.name;
    }

} // namespace

std::vector<QualifiedFunction> functionsOf(Resolve const& resolve, WorldId world)
{
    auto functions = std::vector<QualifiedFunction> {};
    auto const add = [&](std::string path, Direction direction, FunctionId id) {
        functions.push_back(QualifiedFunction { .path = std::move(path),
                                                .direction = direction,
                                                .asyncness = resolve.functionAt(id).asyncness,
                                                .function = id });
    };
    for (auto const& entry: resolve.worldAt(world).entries)
    {
        if (entry.item.kind == EntryKind::Function)
        {
            add(resolve.functionAt(entry.item.id).name, entry.direction, entry.item.id);
            continue;
        }
        if (entry.item.kind != EntryKind::Interface)
            continue;
        auto const& interface = resolve.interfaceAt(entry.item.id);
        auto const prefix = pathOf(interface) + "#";
        for (auto const id: interface.functions)
            add(prefix + resolve.functionAt(id).name, entry.direction, id);
        for (auto const typeId: interface.types)
        {
            auto const& type = resolve.typeAt(typeId);
            if (type.kind != TypeKind::Resource)
                continue;
            for (auto const id: type.functions)
                add(prefix + type.name + "." + resolve.functionAt(id).name, entry.direction, id);
        }
    }
    return functions;
}

} // namespace isoline::wit
