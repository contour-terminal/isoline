// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/TypeTable.hpp>

#include <utility>

namespace isoline::wit
{

TypeId TypeTable::add(Type type)
{
    _types.push_back(std::move(type));
    return static_cast<TypeId>(_types.size() - 1);
}

TypeId TypeTable::intern(Type type)
{
    auto structure = Structure { type.kind, type.children, type.payloads, type.fixedLength };
    if (auto const found = _anonymous.find(structure); found != _anonymous.end())
        return found->second;
    auto const id = add(std::move(type));
    _anonymous.emplace(std::move(structure), id);
    return id;
}

} // namespace isoline::wit
