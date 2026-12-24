// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/StoppedException.hpp>

#include <core/Overloaded.hpp>

#include <bit>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <variant>

#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/dap/detail/EngineHandlers.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// A value an exception carries, as a person reads it.
    std::string textOf(debug::DebugValue const& value)
    {
        auto const* const plain = std::get_if<api::Value>(&value);
        if (plain == nullptr)
            return "an exception";
        return std::visit(
            core::Overloaded {
                [](runtime::I32 const& each) { return std::format("{}", std::bit_cast<int32_t>(each.bits)); },
                [](runtime::I64 const& each) { return std::format("{}", std::bit_cast<int64_t>(each.bits)); },
                [](runtime::F32 const& each) { return std::format("{}", std::bit_cast<float>(each.bits)); },
                [](runtime::F64 const& each) { return std::format("{}", std::bit_cast<double>(each.bits)); },
                [](runtime::V128 const& /*each*/) { return std::string { "a vector" }; },
                [](runtime::Ref const& each) {
                    return std::string { each.kind == runtime::RefKind::Null ? "null" : "a reference" };
                },
            },
            *plain);
    }

    /// What a tag is called in the module of the frame that throws: by an export's name, or `tag[2]`.
    std::string nameOfTag(debug::PausedGuest& guest, runtime::TagAddr address)
    {
        auto const& frame = guest.frames().front();
        auto const map = debug::CodeMap::of(*guest.moduleOf(frame));
        if (!map.has_value())
            return "tag"; // uncovered(own-tag)
        auto const& module = map->module();
        auto const count = module.importedCount(binary::ExternKind::Tag) + module.tags.size();
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(count)))
        {
            auto const tag = guest.tag(frame.instance, index);
            if (!tag.has_value() || tag->address() != address)
                continue;
            for (auto const& each: module.exports)
                if (each.kind == binary::ExternKind::Tag && each.index == index)
                    return each.name;
            return std::format("tag[{}]", index);
        }
        return "tag"; // uncovered(own-tag)
    }
} // namespace

std::optional<StoppedException> describeException(debug::PausedGuest& guest,
                                                  IDebuggee const& program,
                                                  std::size_t nameBytes)
{
    if (auto const trap = guest.trap(); trap.has_value())
    {
        // A component's trap is a host function's to the core code; the component says which it is.
        auto const text = program.trapText();
        return StoppedException { .id = "trap",
                                  .description =
                                      text.empty() ? std::string { runtime::specMessage(*trap) } : text };
    }
    auto const thrown = guest.thrown();
    if (!thrown.has_value())
        return std::nullopt;
    auto exception = StoppedException { .id = shownName(nameOfTag(guest, thrown->tag), nameBytes) };
    exception.description = std::format("an exception is thrown: {}", exception.id);
    // What is read of its objects is let go at once.
    auto const roots = api::RootScope { guest.store() };
    if (auto const payload = guest.thrownPayload(); payload.has_value() && !payload->empty())
    {
        auto values = std::string {};
        for (auto const& value: *payload)
            values += (values.empty() ? "" : ", ") + textOf(value);
        exception.description += std::format(" ({})", values);
    }
    return exception;
}

} // namespace isoline::dap::detail
