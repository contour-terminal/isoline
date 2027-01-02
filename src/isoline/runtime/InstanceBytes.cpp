// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/InstanceBytes.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::runtime
{

static_assert(sizeof(ModuleInstance) <= ModuleInstanceBytes / 2);
static_assert(sizeof(Ref) <= ElementItemBytes);
static_assert(sizeof(std::optional<std::vector<Ref>>) <= ElementSegmentBytes / 2);
static_assert(sizeof(std::optional<std::span<std::byte const>>) <= DataSegmentBytes);
static_assert(sizeof(std::pair<std::string, ExternValue>) <= ExportBytes / 2);
static_assert(sizeof(FuncAddr) + sizeof(void*) <= IndexEntryBytes);

uint64_t instanceBytesOf(binary::Module const& module) noexcept
{
    auto const entries = module.types.size() + module.imports.size() + module.functions.size()
                         + module.tables.size() + module.memories.size() + module.globals.size()
                         + module.tags.size();
    auto bytes = ModuleInstanceBytes + (uint64_t { entries } * IndexEntryBytes)
                 + (uint64_t { module.data.size() } * DataSegmentBytes);
    for (auto const& segment: module.elements)
    {
        auto const items =
            std::visit([](auto const& list) { return uint64_t { list.size() }; }, segment.items);
        bytes += ElementSegmentBytes + (items * ElementItemBytes);
    }
    for (auto const& entry: module.exports)
        bytes += ExportBytes + entry.name.size();
    return bytes;
}

} // namespace isoline::runtime
