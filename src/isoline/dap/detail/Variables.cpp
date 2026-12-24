// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Variables.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/dap/detail/ShownName.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// When a client opens a scope.
    enum class Opened : uint8_t
    {
        AtOnce,
        WhenAsked, ///< There may be much in it: `expensive`.
    };

    /// How a kind of scope is shown.
    struct ScopeRow
    {
        symbols::ScopeKind kind;    ///< The kind.
        std::string_view hint;      ///< The scope's `presentationHint`; empty for none.
        Opened opened;              ///< When it is opened.
        std::string_view attribute; ///< What each variable of it is, among a variable's `attributes`.
    };

    constexpr auto ScopeRows = std::to_array<ScopeRow>({
        { .kind = symbols::ScopeKind::Arguments,
          .hint = "arguments",
          .opened = Opened::AtOnce,
          .attribute = "" },
        { .kind = symbols::ScopeKind::Locals, .hint = "locals", .opened = Opened::AtOnce, .attribute = "" },
        { .kind = symbols::ScopeKind::Statics,
          .hint = "",
          .opened = Opened::WhenAsked,
          .attribute = "static" },
        { .kind = symbols::ScopeKind::Other, .hint = "", .opened = Opened::AtOnce, .attribute = "" },
    });

    [[nodiscard]] ScopeRow const& rowOf(symbols::ScopeKind kind)
    {
        return *std::ranges::find(ScopeRows, kind, &ScopeRow::kind);
    }

    // The names of what the server adds to the children of a value.
    constexpr auto RawName = std::string_view { "[raw]" };
    constexpr auto MoreName = std::string_view { "[more]" };
    constexpr auto EndName = std::string_view { "[end]" };
    constexpr auto AddedNames = std::to_array({ RawName, MoreName, EndName });

    [[nodiscard]] RequestError badValue(std::string detail)
    {
        return { .code = RequestErrorCode::BadValue, .detail = std::move(detail) };
    }

    [[nodiscard]] RequestError errorOf(ReferenceError error, int64_t reference)
    {
        switch (error)
        {
            case ReferenceError::Unknown: return badValue(std::format("there is no reference {}", reference));
            case ReferenceError::Stale: return { .code = RequestErrorCode::StaleReference };
            case ReferenceError::StopIsFull:
                return badValue("too many variables were opened at this stop; go on or step to open others");
            case ReferenceError::SessionIsFull: break;
        }
        return badValue("too many variables were opened in this session");
    }

    /// A text without the blanks around it.
    [[nodiscard]] std::string_view trimmed(std::string_view text)
    {
        constexpr auto Blanks = std::string_view { " \t\r\n" };
        auto const begin = text.find_first_not_of(Blanks);
        return begin == std::string_view::npos
                   ? std::string_view {}
                   : text.substr(begin, text.find_last_not_of(Blanks) + 1 - begin);
    }

    /// The bytes of the texts in what a variable is shown as.
    [[nodiscard]] std::size_t textBytesOf(json::Object const& shown)
    {
        auto bytes = std::size_t { 0 };
        for (auto const& member: shown)
            bytes += member.name.size() + member.value.asString().value_or("").size();
        return bytes;
    }

    /// Something the server adds to the children of a value.
    [[nodiscard]] json::Object added(json::Object shown)
    {
        shown.set("presentationHint",
                  json::Object { { "kind", "virtual" }, { "attributes", json::Array { "readOnly" } } });
        return shown;
    }
} // namespace

Variables::Variables(IStoppedFrames& frames, Limits const& limits, ClientFeatures const& client):
    _frames { &frames }, _limits { limits }, _client { client }, _references { limits }
{
}

Answer Variables::scopes(std::size_t place)
{
    return answered([&]() -> Expected<json::Object> {
        auto shown = json::Array {};
        auto const frame = _frames->frame(place);
        // A frame without a source has none. The machine's own, locals and operands and globals, which every
        // frame of a module has, are to come behind the source's (symbols::WasmSymbols).
        auto const scopes =
            frame.has_value() ? frame->source->scopes(*frame->frame) : std::vector<symbols::Scope> {};
        for (auto const& [index, scope]: core::views::enumerate(scopes))
        {
            auto const reference = referenceFor({ .kind = Origin::Kind::Scope,
                                                  .parent = static_cast<int64_t>(place),
                                                  .index = static_cast<uint64_t>(index) },
                                                std::nullopt);
            if (!reference.has_value())
                return std::unexpected { reference.error() };
            auto const& row = rowOf(scope.kind);
            auto each = json::Object { { "name", shownName(scope.name, _limits.nameBytes) } };
            if (!row.hint.empty())
                each.set("presentationHint", row.hint);
            each.set("variablesReference", *reference);
            each.set("expensive", row.opened == Opened::WhenAsked);
            shown.emplace_back(std::move(each));
        }
        return json::Object { { "scopes", std::move(shown) } };
    }());
}

Variables::Expected<Variables::Page> Variables::pageOf(Request const& request) const
{
    auto page = Page {};
    auto const filter = request.arguments["filter"].asString();
    if (filter == "indexed")
        page.filter = Page::Filter::Indexed;
    else if (filter == "named")
        page.filter = Page::Filter::Named;
    else if (filter.has_value())
        return std::unexpected { badValue(std::format("there is no filter `{}`", *filter)) };
    page.start =
        static_cast<uint64_t>(std::max(request.arguments["start"].asInteger().value_or(0), int64_t { 0 }));
    // No count, and 0, are all children.
    if (auto const count = request.arguments["count"].asInteger().value_or(0); count > 0)
        page.count = static_cast<uint64_t>(count);
    return page;
}

Answer Variables::variables(Request const& request)
{
    return answered([&]() -> Expected<json::Object> {
        auto const page = pageOf(request);
        if (!page.has_value())
            return std::unexpected { page.error() };
        auto const container = containerOf(*request.arguments["variablesReference"].asInteger());
        if (!container.has_value())
            return std::unexpected { container.error() };
        auto const* const value = std::get_if<symbols::Value>(&container->view);
        auto const count = value != nullptr ? value->childCount() : std::nullopt;

        auto shown = json::Array {};
        // A client that does not page was told of no indexed children: whatever it asks for is all there is.
        auto const isOfAdded = page->filter == Page::Filter::Named && isPagedByClient(count);
        if (!isOfAdded)
        {
            auto const first = container->first + page->start;
            auto const wanted =
                std::min<uint64_t>(page->count.value_or(_limits.variablesOfPage), _limits.variablesOfAnswer);
            auto children = childrenOf(*container, first, static_cast<uint32_t>(wanted));
            auto bytes = std::size_t { 0 };
            for (auto const& [index, child]: core::views::enumerate(children.values))
            {
                auto each = this->shown(*container, first + static_cast<uint64_t>(index), child);
                if (!each.has_value())
                    return std::unexpected { each.error() };
                bytes += textBytesOf(*each);
                shown.emplace_back(*std::move(each));
                if (bytes >= _limits.variableBytesOfAnswer && shown.size() < children.values.size())
                {
                    children.end = symbols::WalkEnd::PageFull;
                    break;
                }
            }
            auto const next = first + shown.size();
            auto const& end =
                symbols::WalkEndTable[static_cast<std::size_t>(std::to_underlying(children.end))];
            // A client that got as many as it asked for knows that there may be others.
            if (children.end == symbols::WalkEnd::PageFull && shown.size() != page->count)
            {
                auto const reference = referenceFor(
                    { .kind = Origin::Kind::More, .parent = container->reference, .index = next },
                    std::nullopt);
                if (!reference.has_value())
                    return std::unexpected { reference.error() };
                shown.emplace_back(
                    added({ { "name", MoreName },
                            { "value",
                              count.has_value() ? std::format("{} more", *count - std::min(*count, next))
                                                : std::string { "there are more" } },
                            { "variablesReference", *reference } }));
            }
            else if (!end.message.empty())
                shown.emplace_back(
                    added({ { "name", EndName }, { "value", end.message }, { "variablesReference", 0 } }));
        }
        auto const isFromStart = container->first == 0 && page->start == 0;
        if (value != nullptr && page->filter != Page::Filter::Indexed && isFromStart)
            if (auto const raw = value->raw(); !raw.isSameAs(*value))
            {
                auto each = described({ { "name", RawName } },
                                      { .kind = Origin::Kind::Raw, .parent = container->reference },
                                      raw);
                if (!each.has_value())
                    return std::unexpected { each.error() };
                shown.emplace_back(added(*std::move(each)));
            }
        return json::Object { { "variables", std::move(shown) } };
    }());
}

Variables::Expected<SentChild> Variables::childNamed(Container const& container, std::string_view shown) const
{
    if (std::ranges::contains(AddedNames, shown))
        return std::unexpected { badValue(
            std::format("`{}` is no variable of the program, and cannot be changed", shown)) };
    auto child = _references.childNamed(container.reference, shown);
    if (!child.has_value())
        return std::unexpected { badValue(std::format("no variable `{}` was shown there", shown)) };
    return *std::move(child);
}

Variables::Expected<symbols::Value> Variables::childAgain(Container const& container,
                                                          SentChild const& sent) const
{
    auto const page = childrenOf(container, sent.index, 1);
    // The program did not run since, but a write may have changed what a container has.
    if (page.values.empty() || !sent.isNamed(page.values.front().name()))
        return std::unexpected { badValue(std::format("`{}` is no longer there", sent.own)) };
    return page.values.front();
}

Answer Variables::setVariable(Request const& request)
{
    auto const reference = *request.arguments["variablesReference"].asInteger();
    auto const written = [&]() -> Expected<SentChild> {
        auto const container = containerOf(reference);
        if (!container.has_value())
            return std::unexpected { container.error() };
        auto sent = childNamed(*container, *request.arguments["name"].asString());
        if (!sent.has_value())
            return sent;
        auto const value = childAgain(*container, *sent);
        if (!value.has_value())
            return std::unexpected { value.error() };
        if (auto const done = value->write(trimmed(*request.arguments["value"].asString()));
            !done.has_value())
            return std::unexpected { badValue(symbols::describe(done.error())) };
        return sent;
    }();
    if (!written.has_value())
        return answered(std::unexpected { written.error() });

    // From here on nothing that was read counts, the container of the variable included.
    for (auto& event: changed())
        _notes.push_back(std::move(event));
    return answered([&]() -> Expected<json::Object> {
        auto const container = containerOf(reference);
        if (!container.has_value())
            return std::unexpected { container.error() };
        auto const value = childAgain(*container, *written);
        if (!value.has_value())
            return std::unexpected { value.error() };
        return described(
            {},
            { .kind = Origin::Kind::Child, .parent = container->reference, .index = written->index },
            *value);
    }());
}

std::vector<json::Object> Variables::changed()
{
    _references.dropValues();
    auto events = std::vector<json::Object> {};
    if (_client[static_cast<std::size_t>(ClientFeature::InvalidatedEvent)] == Support::Yes)
        events.push_back(event("invalidated", json::Object { { "areas", json::Array { "variables" } } }));
    return events;
}

symbols::Children Variables::childrenOf(Container const& container, uint64_t first, uint32_t count)
{
    auto result = symbols::Children { .values = {}, .end = symbols::WalkEnd::PageFull };
    while (result.values.size() < count)
    {
        auto const from = first + result.values.size();
        auto const wanted = count - static_cast<uint32_t>(result.values.size());
        auto page = std::visit(core::Overloaded {
                                   [&](ScopeView const& view) {
                                       return view.frame.source->variables(
                                           *view.frame.frame, view.scope, *view.frame.guest, from, wanted);
                                   },
                                   [&](symbols::Value const& value) { return value.children(from, wanted); },
                               },
                               container.view);
        result.end = page.end;
        auto const isEmpty = page.values.empty();
        std::ranges::move(page.values, std::back_inserter(result.values));
        // A source gives fewer than it is asked for where it likes.
        if (isEmpty || page.end != symbols::WalkEnd::PageFull)
            break;
    }
    return result;
}

Variables::Expected<Variables::Container> Variables::containerOf(int64_t reference)
{
    auto const origin = _references.find(reference);
    if (!origin.has_value())
        return std::unexpected { errorOf(origin.error(), reference) };
    if (origin->kind == Origin::Kind::More)
        return containerOf(origin->parent).transform([&](Container container) {
            container.first = origin->index;
            return container;
        });
    if (origin->kind == Origin::Kind::Scope)
        return scopeOf(*origin).transform(
            [&](ScopeView view) { return Container { .view = std::move(view), .reference = reference }; });
    return valueOf(reference).transform(
        [&](symbols::Value value) { return Container { .view = std::move(value), .reference = reference }; });
}

Variables::Expected<Variables::ScopeView> Variables::scopeOf(Origin const& origin)
{
    // Of a stop that lives, both are there: the reference is of it.
    auto const frame = _frames->frame(static_cast<std::size_t>(origin.parent));
    ISOLINE_PRECONDITION(frame.has_value());
    auto scopes = frame->source->scopes(*frame->frame);
    ISOLINE_PRECONDITION(origin.index < scopes.size());
    return ScopeView { .frame = *frame, .scope = std::move(scopes[static_cast<std::size_t>(origin.index)]) };
}

Variables::Expected<symbols::Value> Variables::valueOf(int64_t reference)
{
    // Up to a value that was not dropped, or to a scope, and down again. Not by recursion: a client may have
    // opened a list as deep as it is long.
    auto way = std::vector<int64_t> { reference };
    auto value = _references.valueOf(reference);
    while (!value.has_value())
    {
        auto const parent = _references.find(way.back())->parent;
        if (_references.find(parent)->kind == Origin::Kind::Scope)
            break;
        way.push_back(parent);
        value = _references.valueOf(parent);
    }
    if (value.has_value())
        way.pop_back();
    for (auto const each: way | std::views::reverse)
    {
        auto next = read(*_references.find(each), value.has_value() ? &*value : nullptr);
        if (!next.has_value())
            return next;
        _references.keep(each, *next);
        value = *std::move(next);
    }
    return *std::move(value);
}

Variables::Expected<symbols::Value> Variables::read(Origin const& origin, symbols::Value const* parent)
{
    if (origin.kind == Origin::Kind::Raw)
        return parent->raw();
    auto page = symbols::Children {};
    if (parent != nullptr)
        page = parent->children(origin.index, 1);
    else
    {
        auto const scope = scopeOf(*_references.find(origin.parent));
        if (!scope.has_value())
            return std::unexpected { scope.error() };
        page = childrenOf({ .view = *scope }, origin.index, 1);
    }
    if (page.values.empty())
        return std::unexpected { badValue("the value is no longer there") };
    return page.values.front();
}

Variables::Expected<json::Object> Variables::shown(Container const& container,
                                                   uint64_t index,
                                                   symbols::Value const& value)
{
    auto const own = value.name();
    // A map may have an enumerator `more` for a key. The name is taken then, by a child there never is.
    auto const added = std::ranges::find(AddedNames, own);
    if (added != AddedNames.end())
    {
        auto const nobody = UINT64_MAX - static_cast<uint64_t>(added - AddedNames.begin());
        if (auto const taken = _references.nameOf(container.reference, nobody, own); !taken.has_value())
            return std::unexpected { errorOf(taken.error(), 0) };
    }
    auto name = _references.nameOf(container.reference, index, own);
    if (!name.has_value())
        return std::unexpected { errorOf(name.error(), 0) };
    auto each = described({ { "name", *std::move(name) } },
                          { .kind = Origin::Kind::Child, .parent = container.reference, .index = index },
                          value);
    auto const* const scope = std::get_if<ScopeView>(&container.view);
    if (scope == nullptr || !each.has_value())
        return each;
    if (auto const attribute = rowOf(scope->scope.kind).attribute; !attribute.empty())
        each->set("presentationHint", json::Object { { "attributes", json::Array { attribute } } });
    return each;
}

Variables::Expected<json::Object> Variables::described(json::Object shown,
                                                       Origin const& origin,
                                                       symbols::Value const& value)
{
    auto const count = value.childCount();
    auto const hasRaw = !value.raw().isSameAs(value);
    auto reference = Expected<int64_t> { 0 };
    if (count != uint64_t { 0 } || hasRaw)
        reference = referenceFor(origin, value);
    if (!reference.has_value())
        return std::unexpected { reference.error() };
    auto text = value.text();
    shown.set("value", text.empty() ? std::string { "not available" } : std::move(text));
    if (_client[static_cast<std::size_t>(ClientFeature::VariableType)] == Support::Yes)
        shown.set("type", shownName(value.typeName(), _limits.nameBytes));
    shown.set("variablesReference", *reference);
    if (*reference != 0 && isPagedByClient(count))
    {
        shown.set("indexedVariables", static_cast<int64_t>(std::min(*count, uint64_t { INT32_MAX })));
        shown.set("namedVariables", hasRaw ? 1 : 0);
    }
    return shown;
}

bool Variables::isPagedByClient(symbols::ChildCount count) const noexcept
{
    return _client[static_cast<std::size_t>(ClientFeature::VariablePaging)] == Support::Yes
           && count.has_value() && *count > _limits.variablesOfPage;
}

Variables::Expected<int64_t> Variables::referenceFor(Origin const& origin,
                                                     std::optional<symbols::Value> value)
{
    auto const reference = _references.add(origin, std::move(value));
    if (reference.has_value())
        return *reference;
    if (reference.error() != ReferenceError::SessionIsFull)
        return std::unexpected { errorOf(reference.error(), 0) };
    if (std::exchange(_isFullTold, Told::Yes) == Told::No)
        _notes.push_back(outputEvent(OutputCategory::Console,
                                     "So many variables were opened that no more can be: from now on they "
                                     "are shown without what is in them. A new session can open them.\n"));
    return 0;
}

Answer Variables::answered(Expected<json::Object> body)
{
    return { .body =
                 std::move(body).transform([](json::Object each) { return json::Value { std::move(each) }; }),
             .events = std::exchange(_notes, {}) };
}

} // namespace isoline::dap::detail
