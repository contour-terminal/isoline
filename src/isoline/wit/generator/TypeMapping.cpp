// SPDX-License-Identifier: Apache-2.0
#include <isoline/wit/generator/TypeMapping.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace isoline::wit::generator
{

namespace
{

    /// A slot of a type that prints as typed::Unit: an absent payload.
    constexpr auto UnitText = std::string_view { "typed::Unit" };

    /// @p cppTemplate with its placeholders replaced by @p children.
    [[nodiscard]] std::string fill(std::string_view cppTemplate, std::vector<std::string> const& children)
    {
        auto text = std::string {};
        auto rest = cppTemplate;
        while (!rest.empty())
        {
            auto const open = rest.find('{');
            if (open == std::string_view::npos)
            {
                text += rest;
                break;
            }
            text += rest.substr(0, open);
            auto const close = rest.find('}', open);
            auto const placeholder = rest.substr(open + 1, close - open - 1);
            if (placeholder == "*")
            {
                auto first = true;
                for (auto const& child: children)
                {
                    text += first ? "" : ", ";
                    text += child;
                    first = false;
                }
            }
            else
                text += children.at(static_cast<std::size_t>(placeholder.front() - '0'));
            rest.remove_prefix(close + 1);
        }
        return text;
    }

} // namespace

TypeId TypePrinter::underlying(TypeId type) const
{
    auto steps = std::size_t { 0 };
    while (_resolve->typeAt(type).kind == TypeKind::Alias && !_resolve->typeAt(type).children.empty()
           && steps++ < _resolve->typeCount())
        type = _resolve->typeAt(type).children.front();
    return type;
}

WitResult<std::string> TypePrinter::print(TypeId root, TypePosition position) const
{
    struct Frame
    {
        std::vector<std::optional<TypeId>> slots; ///< What it prints of: its children, an absent one as Unit.
        std::size_t next = 0;                     ///< The slots printed.
        std::vector<std::string> printed;         ///< Their text.
        TypeKind kind = TypeKind::Bool;           ///< Its kind.
    };
    // A leaf prints alone: a named type, a handle, a primitive, an absent payload.
    auto const leaf = [&](std::optional<TypeId> slot) -> std::optional<std::string> {
        if (!slot)
            return std::string { UnitText };
        auto const& type = _resolve->typeAt(*slot);
        if (!type.name.empty())
        {
            auto const target = underlying(*slot);
            if (_resolve->typeAt(target).kind == TypeKind::Resource)
                return fill(TypeMappingRows[static_cast<std::size_t>(TypeKind::Own)].cppTemplate,
                            { _nameOf(target) });
            return _nameOf(*slot);
        }
        if (type.kind == TypeKind::Own || type.kind == TypeKind::Borrow)
            return fill(TypeMappingRows[static_cast<std::size_t>(type.kind)].cppTemplate,
                        { _nameOf(underlying(type.children.front())) });
        if (type.children.empty() && type.payloads.empty() && type.kind != TypeKind::Tuple
            && type.kind != TypeKind::ErrorContext)
            return std::string { TypeMappingRows[static_cast<std::size_t>(type.kind)].cppTemplate };
        return std::nullopt;
    };
    auto const frameOf = [&](TypeId id) {
        auto const& type = _resolve->typeAt(id);
        auto frame = Frame { .slots = {}, .next = 0, .printed = {}, .kind = type.kind };
        for (auto const child: type.children)
            frame.slots.emplace_back(child);
        for (auto const& payload: type.payloads)
            frame.slots.push_back(payload);
        return frame;
    };
    if (auto const alone = leaf(root))
        return *alone;
    auto stack = std::vector<Frame> { frameOf(root) };
    auto text = std::string {};
    while (!stack.empty())
    {
        auto& frame = stack.back();
        if (frame.kind == TypeKind::ErrorContext)
            return std::unexpected { WitError { .code = WitErrorCode::UnsupportedFeature,
                                                .file = {},
                                                .position = {},
                                                .subject = "error-context" } };
        if (frame.next < frame.slots.size())
        {
            auto const slot = frame.slots[frame.next++];
            if (auto const alone = leaf(slot))
                frame.printed.push_back(*alone);
            else
                stack.push_back(frameOf(*slot));
            continue;
        }
        auto cppTemplate = TypeMappingRows[static_cast<std::size_t>(frame.kind)].cppTemplate;
        if (position == TypePosition::Parameter && frame.kind == TypeKind::Stream)
            cppTemplate = "::isoline::component::api::typed::PassedStream<{0}>";
        if (position == TypePosition::Parameter && frame.kind == TypeKind::Future)
            cppTemplate = "::isoline::component::api::typed::PassedFuture<{0}>";
        text = fill(cppTemplate, frame.printed);
        stack.pop_back();
        if (!stack.empty())
            stack.back().printed.push_back(text);
    }
    return text;
}

} // namespace isoline::wit::generator
