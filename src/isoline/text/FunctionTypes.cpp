// SPDX-License-Identifier: Apache-2.0
#include <isoline/text/FunctionTypes.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>

namespace isoline::text
{

FunctionTypes::FunctionTypes(binary::Module& module):
    _module { &module }, _firstIndices { Less { .types = &module.types, .comparisons = &_comparisons } }
{
}

uint32_t FunctionTypes::define(binary::FuncType type)
{
    return defineGroup(std::vector { binary::SubType { .composite = std::move(type) } });
}

uint32_t FunctionTypes::defineGroup(std::vector<binary::SubType> group)
{
    auto const first = static_cast<uint32_t>(_module->types.size());
    auto const count = static_cast<uint32_t>(group.size());
    std::ranges::move(group, std::back_inserter(_module->types));
    _module->recursionGroups.push_back(binary::RecursionGroup { .first = first, .count = count });
    // What an implicit type may be (spec §6.6.3): a final function type without a supertype, alone in
    // its group; the first such type of each signature. The set compares whole sub types against the
    // final, supertype-less function type a use asks for, so only the group's size needs a test here.
    if (count == 1)
        _firstIndices.insert(first);
    return first;
}

uint32_t FunctionTypes::use(binary::FuncType type)
{
    auto const candidate = append(std::move(type));
    auto const [found, isNew] = _firstIndices.insert(candidate);
    if (!isNew)
    {
        _module->types.pop_back();
        _module->recursionGroups.pop_back();
    }
    return *found;
}

uint32_t FunctionTypes::append(binary::FuncType type)
{
    auto const index = static_cast<uint32_t>(_module->types.size());
    _module->types.push_back(binary::SubType { .composite = std::move(type) });
    _module->recursionGroups.push_back(binary::RecursionGroup { .first = index, .count = 1 });
    return index;
}

} // namespace isoline::text
