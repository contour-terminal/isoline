// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/BreakpointRequests.hpp>

#include <core/Utils.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/dap/Address.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// A member of a breakpoint of any kind that is a text.
    struct TextRow
    {
        std::string_view name;                 ///< The member's name.
        std::string AskedBreakpoint::* member; ///< Where it goes.
    };

    constexpr auto Texts = std::to_array<TextRow>({
        { .name = "condition", .member = &AskedBreakpoint::condition },
        { .name = "hitCondition", .member = &AskedBreakpoint::hitCondition },
        { .name = "logMessage", .member = &AskedBreakpoint::logMessage },
    });

    std::unexpected<RequestError> refused(std::string detail)
    {
        return std::unexpected { RequestError { .code = RequestErrorCode::BadValue,
                                                .detail = std::move(detail) } };
    }

    /// The address @p offset bytes behind @p reference.
    std::optional<CodeAddress> addressAt(std::string_view reference, int64_t offset)
    {
        auto const base = codeAddressOf(reference);
        constexpr auto Most = int64_t { std::numeric_limits<uint32_t>::max() };
        if (!base.has_value() || offset < -Most || offset > Most)
            return std::nullopt;
        auto const sum = int64_t { base->offset } + offset;
        if (sum < 0 || sum > Most)
            return std::nullopt;
        return CodeAddress { .module = base->module, .offset = static_cast<uint32_t>(sum) };
    }

    /// Reads what only one kind of breakpoint has.
    /// @return The name of a member that is missing or wrong; empty where none is.
    std::string_view readPlace(BreakpointKind kind,
                               json::Value const& each,
                               ClientPositions const& positions,
                               AskedBreakpoint& asked)
    {
        switch (kind)
        {
            case BreakpointKind::Line: {
                auto const line = each["line"].asInteger();
                if (!line.has_value())
                    return "line";
                asked.line = positions.lineFrom(*line);
                asked.column = each["column"].asInteger().value_or(0);
                return {};
            }
            case BreakpointKind::Function: {
                auto const name = each["name"].asString();
                asked.name = std::string { name.value_or("") };
                return name.has_value() ? "" : "name";
            }
            case BreakpointKind::Instruction: {
                auto const reference = each["instructionReference"].asString();
                asked.address = addressAt(reference.value_or(""), each["offset"].asInteger().value_or(0));
                return reference.has_value() ? "" : "instructionReference";
            }
        }
        return {};
    }

    std::expected<AskedBreakpoint, RequestError> readBreakpoint(BreakpointKind kind,
                                                                json::Value const& each,
                                                                ClientPositions const& positions)
    {
        auto asked = AskedBreakpoint {};
        if (auto const wrong = readPlace(kind, each, positions, asked); !wrong.empty())
            return refused(std::format("a breakpoint has no `{}`", wrong));
        for (auto const& row: Texts)
        {
            auto const& value = each[row.name];
            auto const text = value.asString();
            if (!text.has_value() && !value.isNull())
                return refused(std::format("the `{}` of a breakpoint is no text", row.name));
            asked.*row.member = std::string { text.value_or("") };
        }
        return asked;
    }

    json::Object stateOf(BreakpointState const& state, ClientPositions const& positions)
    {
        auto const isSet = state.set == BreakpointState::Set::Yes;
        auto shown = json::Object { { "verified", isSet } };
        if (state.id.has_value())
            shown.set("id", *state.id);
        if (!state.message.empty())
            shown.set("message", state.message);
        if (!isSet)
            shown.set("reason", "failed");
        if (!state.position.path.empty())
            shown.set("source", ClientPositions::sourceOf(state.position.path));
        if (state.position.line != 0)
            shown.set("line", positions.lineTo(state.position.line));
        if (state.address.has_value())
            if (auto reference = referenceTo(*state.address))
                shown.set("instructionReference", *std::move(reference));
        return shown;
    }
} // namespace

std::expected<BreakpointRequest, RequestError> readBreakpointRequest(BreakpointKind kind,
                                                                     json::Value const& arguments,
                                                                     ClientPositions const& positions)
{
    auto request = BreakpointRequest { .group = { .kind = kind } };
    if (kind == BreakpointKind::Line)
    {
        auto const path = arguments["source"]["path"].asString();
        if (!path.has_value())
            return refused("the source has no `path`, and files are known by that alone");
        request.group.file = std::string { *path };
    }
    auto const* const asked = arguments["breakpoints"].asArray();
    if (asked != nullptr)
    {
        for (auto const& each: *asked)
        {
            auto read = readBreakpoint(kind, each, positions);
            if (!read.has_value())
                return std::unexpected { std::move(read).error() };
            request.asked.push_back(*std::move(read));
        }
        return request;
    }
    // Clients of old send lines alone.
    if (auto const* const lines = arguments["lines"].asArray(); lines != nullptr)
        for (auto const& each: *lines)
        {
            auto const line = each.asInteger();
            if (!line.has_value())
                return refused("one of the `lines` is no number");
            request.asked.push_back({ .line = positions.lineFrom(*line) });
        }
    return request;
}

json::Object breakpointAnswer(std::span<BreakpointState const> states, ClientPositions const& positions)
{
    auto list = json::Array {};
    list.reserve(states.size());
    for (auto const& state: states)
        list.emplace_back(stateOf(state, positions));
    return { { "breakpoints", std::move(list) } };
}

} // namespace isoline::dap::detail
