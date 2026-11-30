// SPDX-License-Identifier: Apache-2.0
#include <isoline/text/FunctionTypes.hpp>

#include <cstdint>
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
    auto const index = append(std::move(type));
    _firstIndices.insert(index);
    return index;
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
