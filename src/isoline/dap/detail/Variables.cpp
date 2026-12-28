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

#include <isoline/dap/detail/Console.hpp>
#include <isoline/dap/detail/ShownName.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/symbols/Expression.hpp>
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

    /// How a client is told that an expression has no result.
    enum class Failure : uint8_t
    {
        IsRefused, ///< The request fails.
        IsShown,   ///< The reason is the result.
    };

    /// Whether a text may be a command of the debug console.
    enum class Commands : uint8_t
    {
        No,
        Yes,
    };

    /// Where a client evaluates an expression.
    struct ContextRow
    {
        std::string_view name; ///< Its name.
        Failure failure;       ///< How it fails there.
        Commands commands;     ///< Whether a person writes to the server itself there.
    };

    // The first is for a client that does not say where, or says anything else.
    constexpr auto Contexts = std::to_array<ContextRow>({
        { .name = "variables", .failure = Failure::IsRefused, .commands = Commands::No },
        // A watch stays in its list, and a person wants to know why it shows nothing.
        { .name = "watch", .failure = Failure::IsShown, .commands = Commands::No },
        { .name = "hover", .failure = Failure::IsRefused, .commands = Commands::No },
        { .name = "repl", .failure = Failure::IsRefused, .commands = Commands::Yes },
    });

    // The names of what the server adds to the children of a value.
    constexpr auto RawName = std::string_view { "[raw]" };
    constexpr auto MoreName = std::string_view { "[more]" };
    constexpr auto EndName = std::string_view { "[end]" };
    constexpr auto AddedNames = std::to_array({ RawName, MoreName, EndName });

    [[nodiscard]] RequestError badValue(std::string detail)
    {
        return { .code = RequestErrorCode::BadValue, .detail = std::move(detail) };
    }

    [[nodiscard]] RequestError failedExpression(std::string why)
    {
        return { .code = RequestErrorCode::ExpressionFailed, .detail = std::move(why) };
    }

    /// A result that is only text.
    [[nodiscard]] json::Object plainResult(std::string text)
    {
        return { { "result", std::move(text) }, { "variablesReference", 0 } };
    }

    [[nodiscard]] RequestError errorOf(ReferenceError error, int64_t reference)
    {
        switch (error)
        {
            case ReferenceError::Unknown: return badValue(std::format("there is no reference {}", reference));
            case ReferenceError::Stale: return { .code = RequestErrorCode::StaleReference };
            case ReferenceError::StopIsFull:
                return badValue("too many variables were opened at this stop; go on or step to open others");
            case ReferenceError::SessionIsFull: break; // uncovered(session-full-shown)
        }
        return badValue("too many variables were opened in this session"); // uncovered(session-full-shown)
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

    /// Whether there is anything to open in a value.
    [[nodiscard]] bool hasContent(symbols::Value const& value)
    {
        return value.childCount() != uint64_t { 0 } || !value.raw().isSameAs(value);
    }

    /// Something the server adds to the children of a value.
    [[nodiscard]] json::Object added(json::Object shown)
    {
        shown.set("presentationHint",
                  json::Object { { "kind", "virtual" }, { "attributes", json::Array { "readOnly" } } });
        return shown;
    }
} // namespace

Variables::Variables(IStoppedFrames& frames,
                     IRequestWatch& watch,
                     Limits const& limits,
                     ClientFeatures const& client):
    _frames { &frames }, _watch { &watch }, _limits { limits }, _client { client }, _references { limits }
{
}

Answer Variables::scopes(std::size_t place)
{
    return answered([&]() -> Expected<json::Object> {
        auto shown = json::Array {};
        auto const scopes = scopesOf(place);
        auto const isOfProgram = [](ScopeView const& each) {
            return each.frame.level == FrameView::Level::Program;
        };
        auto const hasProgram = std::ranges::any_of(scopes, isOfProgram);
        for (auto const& view: scopes)
        {
            auto const reference = referenceFor({ .kind = Origin::Kind::Scope,
                                                  .parent = static_cast<int64_t>(place),
                                                  .index = numberOf(place, view) },
                                                std::nullopt);
            if (!reference.has_value())
                return std::unexpected { reference.error() };
            auto const& row = rowOf(view.scope.kind);
            auto name = shownName(view.scope.name, _limits.nameBytes);
            auto each =
                json::Object { { "name", isOfProgram(view) ? std::move(name) : "WebAssembly: " + name } };
            // A frame has one scope of a hint, the program's.
            if (isOfProgram(view) && !row.hint.empty())
                each.set("presentationHint", row.hint);
            each.set("variablesReference", *reference);
            // Beside the program few people want to see the machine.
            each.set("expensive", row.opened == Opened::WhenAsked || (hasProgram && !isOfProgram(view)));
            shown.emplace_back(std::move(each));
        }
        return json::Object { { "scopes", std::move(shown) } };
    }());
}

Answer Variables::evaluate(std::size_t place, Request const& request)
{
    auto const context =
        std::ranges::find(Contexts, request.arguments["context"].asString().value_or(""), &ContextRow::name);
    auto const& row = context != Contexts.end() ? *context : Contexts.front();
    auto const text = *request.arguments["expression"].asString();
    auto const line =
        row.commands == Commands::Yes ? readConsoleLine(text) : ConsoleLine { .expression = text };
    auto result = [&]() -> Expected<json::Object> {
        if (!line.has_value())
            return std::unexpected { failedExpression(line.error()) };
        if (line->verb == ConsoleVerb::Help)
            return plainResult(consoleHelp());
        return resultOf(*line, place, request);
    }();
    if (!result.has_value() && result.error().code == RequestErrorCode::ExpressionFailed
        && row.failure == Failure::IsShown)
        result = plainResult(std::move(result).error().detail);
    return answered(std::move(result));
}

Variables::Expected<json::Object> Variables::resultOf(ConsoleLine const& line,
                                                      std::size_t place,
                                                      Request const& request)
{
    auto const expression = symbols::Expression::parse(line.expression);
    if (!expression.has_value())
        return std::unexpected { failedExpression(symbols::describe(expression.error(), line.expression)) };
    auto const found = evaluated(*expression, place, [&] { return _watch->isCancelled(request.seq); });
    if (!found.has_value())
        return std::unexpected { found.error() };
    auto const doubt = found->doubt().empty() ? std::string {} : std::format(" ({})", found->doubt());
    if (!found->value().has_value())
        return plainResult(line.verb == ConsoleVerb::Explain
                               ? std::string { "it is a number that was computed, which no rule shows" }
                               : found->text() + doubt);
    auto const& value = *found->value();
    if (line.verb == ConsoleVerb::Explain)
    {
        auto why = value.explanation();
        return plainResult(why.empty() ? std::string { "its source has no rules to show values by" }
                                       : std::move(why));
    }
    auto const raw = value.raw();
    auto const isRawAsked = line.verb == ConsoleVerb::Raw && !raw.isSameAs(value);
    // Only what the client can open has to be found again.
    auto origin = Expected<Origin> {};
    if (isRawAsked || hasContent(value))
        origin = originOf(*expression, place);
    if (!origin.has_value())
        return std::unexpected { origin.error() };
    auto shown = Expected<json::Object> {};
    if (isRawAsked)
        shown = referenceFor(*origin, value).and_then([&](int64_t reference) {
            return described({}, { .kind = Origin::Kind::Raw, .parent = reference }, place, raw);
        });
    else
        shown = described({}, *origin, place, value);
    if (!shown.has_value())
        return shown;
    if (!isRawAsked)
        _references.setExpression(*origin, std::string { expression->text() });
    auto result = json::Object {};
    for (auto const& member: *shown)
        if (member.name == "value")
            result.set("result", std::string { member.value.asString().value_or("") } + doubt);
        else
            result.set(member.name, member.value);
    return result;
}

Variables::Expected<symbols::ExpressionResult> Variables::evaluated(symbols::Expression const& expression,
                                                                    std::size_t place,
                                                                    std::function<bool()> isGivenUp)
{
    auto const views = _frames->views(place);
    if (views.empty())
        return std::unexpected { failedExpression("nothing is known of the variables here: the frame is of "
                                                  "the host, or of code without debug information") };
    return evaluateIn(expression, views, std::move(isGivenUp))
        .transform_error([&](symbols::ExpressionError const& error) {
            if (error.code == symbols::ExpressionErrorCode::GivenUp)
                return RequestError { .code = RequestErrorCode::Cancelled };
            return failedExpression(symbols::describe(error, expression.text()));
        });
}

Variables::Expected<Origin> Variables::originOf(symbols::Expression const& expression, std::size_t place)
{
    auto known = _numbers.find(expression.text());
    if (known == _numbers.end())
    {
        if (_expressions.size() >= _limits.resultsOfStop)
            return std::unexpected { errorOf(ReferenceError::StopIsFull, 0) };
        known = _numbers.emplace(expression.text(), _expressions.size()).first;
        _expressions.push_back(expression);
    }
    return Origin { .kind = Origin::Kind::Result,
                    .parent = static_cast<int64_t>(place),
                    .index = known->second };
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

Variables::Expected<json::Array> Variables::childrenShown(Container const& container,
                                                          Page const& page,
                                                          symbols::ChildCount count,
                                                          Request const& request)
{
    auto shown = json::Array {};
    auto const first = container.first + page.start;
    auto const wanted =
        std::min<uint64_t>(page.count.value_or(_limits.variablesOfPage), _limits.variablesOfAnswer);
    auto found = childrenOf(container, first, static_cast<uint32_t>(wanted), request);
    if (!found.has_value())
        return std::unexpected { found.error() };
    auto& children = *found;
    auto const naming = namingOf(container, request);
    auto bytes = std::size_t { 0 };
    for (auto const& [index, child]: core::views::enumerate(children.values))
    {
        // To read the text of a child is a walk of its own.
        if (_watch->isCancelled(request.seq))
            return std::unexpected { RequestError { .code = RequestErrorCode::Cancelled } };
        auto each = this->shown(container, naming, first + static_cast<uint64_t>(index), child, request);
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
    auto const& end = symbols::WalkEndTable[static_cast<std::size_t>(std::to_underlying(children.end))];
    // A client that got as many as it asked for knows that there may be others.
    if (children.end == symbols::WalkEnd::PageFull && shown.size() != page.count)
    {
        auto const reference = referenceFor(
            { .kind = Origin::Kind::More, .parent = container.reference, .index = next }, std::nullopt);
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
    return shown;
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
            auto children = childrenShown(*container, *page, count, request);
            if (!children.has_value())
                return std::unexpected { children.error() };
            shown = *std::move(children);
        }
        auto const isFromStart = container->first == 0 && page->start == 0;
        if (value != nullptr && page->filter != Page::Filter::Indexed && isFromStart)
            if (auto const raw = value->raw(); !raw.isSameAs(*value))
            {
                auto each = described({ { "name", RawName } },
                                      { .kind = Origin::Kind::Raw, .parent = container->reference },
                                      container->frame,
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
    auto const page = pageOf(container, sent.index, 1);
    // The program did not run since, but a write may have changed what a container has.
    if (page.values.empty() || !sent.isNamed(page.values.front().name()))
        return std::unexpected { badValue(std::format("`{}` is no longer there", sent.own)) };
    // Elements are called by their numbers, and what a pointer leads to is `*`, wherever that is.
    if (page.values.front().place() != sent.place)
        return std::unexpected { badValue(
            sent.own == "*" ? std::string { "`*` is another variable now; open the pointer again" }
                            : std::format("`{}` is another element now; open the list again", sent.own)) };
    return page.values.front();
}

Answer Variables::setVariable(Request const& request)
{
    auto const reference = *request.arguments["variablesReference"].asInteger();
    auto const written = [&]() -> Expected<SentChild> {
        auto const container = containerOf(reference);
        if (!container.has_value())
            return std::unexpected { container.error() };
        if (auto why = _frames->whyReadOnly(container->frame); why.has_value())
            return std::unexpected { badValue(*std::move(why)) };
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
    auto shown = [&]() -> Expected<json::Object> {
        auto const container = containerOf(reference);
        if (!container.has_value())
            return std::unexpected { container.error() };
        auto const value = childAgain(*container, *written);
        if (!value.has_value())
            return std::unexpected { value.error() };
        return described(
            {},
            { .kind = Origin::Kind::Child, .parent = container->reference, .index = written->index },
            container->frame,
            *value);
    }();
    // The program has the new value: that it cannot be shown is no failure of the request.
    if (!shown.has_value())
        shown =
            json::Object { { "value",
                             std::format("changed, and cannot be shown now: {}", describe(shown.error())) },
                           { "variablesReference", 0 } };
    return answered(std::move(shown));
}

std::vector<json::Object> Variables::changed()
{
    _references.dropValues();
    auto events = std::vector<json::Object> {};
    if (_client[static_cast<std::size_t>(ClientFeature::InvalidatedEvent)] == Support::Yes)
        events.push_back(event("invalidated", json::Object { { "areas", json::Array { "variables" } } }));
    return events;
}

symbols::Children Variables::pageOf(Container const& container, uint64_t first, uint32_t count)
{
    return std::visit(core::Overloaded {
                          [&](ScopeView const& view) {
                              return view.frame.source->variables(
                                  *view.frame.frame, view.scope, *view.frame.guest, first, count);
                          },
                          [&](symbols::Value const& value) { return value.children(first, count); },
                      },
                      container.view);
}

Variables::Expected<symbols::Children> Variables::childrenOf(Container const& container,
                                                             uint64_t first,
                                                             uint32_t count,
                                                             Request const& request)
{
    auto result = symbols::Children { .values = {}, .end = symbols::WalkEnd::PageFull };
    while (result.values.size() < count)
    {
        if (_watch->isCancelled(request.seq))
            return std::unexpected { RequestError { .code = RequestErrorCode::Cancelled } };
        auto page = pageOf(
            container, first + result.values.size(), count - static_cast<uint32_t>(result.values.size()));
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
        return scopeOf(*origin).transform([&](ScopeView view) {
            return Container { .view = std::move(view),
                               .reference = reference,
                               .frame = static_cast<std::size_t>(origin->parent) };
        });
    return valueOf(reference).transform([&](symbols::Value value) {
        return Container { .view = std::move(value), .reference = reference, .frame = frameOf(reference) };
    });
}

uint64_t Variables::numberOf(std::size_t place, ScopeView const& view)
{
    auto& sent = _scopes[place];
    auto each = SentScope { .level = view.frame.level, .scope = view.scope };
    auto const known = std::ranges::find(sent, each);
    auto const number = static_cast<uint64_t>(known - sent.begin());
    if (known == sent.end())
        sent.push_back(std::move(each));
    return number;
}

Variables::Expected<Variables::ScopeView> Variables::scopeOf(Origin const& origin)
{
    // What was sent lives as long as the reference, but the frame's scopes may be others by now.
    auto const place = static_cast<std::size_t>(origin.parent);
    auto const& sent = _scopes.at(place).at(static_cast<std::size_t>(origin.index));
    for (auto& view: scopesOf(place))
        if (view.frame.level == sent.level && view.scope == sent.scope)
            return std::move(view);
    return std::unexpected { badValue(std::format("`{}` is no longer there", sent.scope.name)) };
}

std::vector<Variables::ScopeView> Variables::scopesOf(std::size_t place)
{
    auto all = std::vector<ScopeView> {};
    for (auto const& view: _frames->views(place))
        for (auto& scope: view.source->scopes(*view.frame))
            all.push_back({ .frame = view, .scope = std::move(scope) });
    return all;
}

std::size_t Variables::frameOf(int64_t reference) const
{
    auto origin = *_references.find(reference);
    while (!origin.isRoot())
        origin = *_references.find(origin.parent);
    return static_cast<std::size_t>(origin.parent);
}

Variables::Expected<symbols::Value> Variables::valueOf(int64_t reference)
{
    // Up to a value that was not dropped, or to a scope, and down again. Not by recursion: a client may have
    // opened a list as deep as it is long.
    if (auto const& known = _references.valueOf(reference); known.has_value())
        return *known;
    auto way = std::vector<int64_t> { reference };
    auto value = std::optional<symbols::Value> {};
    while (!value.has_value())
    {
        auto const origin = *_references.find(way.back());
        if (origin.kind == Origin::Kind::Result)
            break;
        auto const parent = origin.parent;
        if (_references.find(parent)->kind == Origin::Kind::Scope)
            break;
        way.push_back(parent);
        value = _references.valueOf(parent);
    }
    if (value.has_value())
        way.pop_back();
    auto const readNext = [&](int64_t each) {
        auto next = read(*_references.find(each), value.has_value() ? &*value : nullptr);
        if (next.has_value())
            _references.keep(each, *next);
        return next;
    };
    for (auto const each: way | std::views::drop(1) | std::views::reverse)
    {
        auto next = readNext(each);
        if (!next.has_value())
            return next;
        value = *std::move(next);
    }
    return readNext(reference);
}

Variables::Expected<symbols::Value> Variables::read(Origin const& origin, symbols::Value const* parent)
{
    if (origin.kind == Origin::Kind::Raw)
        return parent->raw();
    if (origin.kind == Origin::Kind::Result)
    {
        auto result = evaluated(_expressions[static_cast<std::size_t>(origin.index)],
                                static_cast<std::size_t>(origin.parent),
                                [this] { return _watch->isClientGone(); });
        if (!result.has_value())
            return std::unexpected { result.error() };
        // Whether it is a value or a number that was computed is the expression's, and does not change.
        Require(result->value().has_value());
        return *result->value();
    }
    auto page = symbols::Children {};
    if (parent != nullptr)
        page = parent->children(origin.index, 1);
    else
    {
        auto scope = scopeOf(*_references.find(origin.parent));
        if (!scope.has_value())
            return std::unexpected { std::move(scope).error() };
        page = pageOf({ .view = *std::move(scope) }, origin.index, 1);
    }
    if (page.values.empty())
        return std::unexpected { badValue("the value is no longer there") };
    return page.values.front();
}

Naming Variables::namingOf(Container const& container, Request const& request)
{
    if (_limits.evaluateNameBytes == 0)
        return {};
    auto views = _frames->views(container.frame);
    auto const isGivenUp = [this, &request] {
        return _watch->isCancelled(request.seq);
    };
    auto const* const value = std::get_if<symbols::Value>(&container.view);
    if (value == nullptr)
        return Naming::ofScope(std::move(views), _limits, isGivenUp);
    auto const& text = _references.expressionOf(container.reference);
    // What a pointer leads to is `*pointer`, and what is in it a person writes as `pointer->member`.
    auto const origin = *_references.find(container.reference);
    if (origin.kind == Origin::Kind::Child && !_references.find(origin.parent)->isRoot())
        if (auto const& pointer = _references.expressionOf(origin.parent); text == "*" + pointer)
            if (auto const parent = valueOf(origin.parent); parent.has_value())
                return Naming::ofTarget(std::move(views),
                                        _limits,
                                        pointer,
                                        *parent,
                                        _references.proofOf(origin.parent),
                                        isGivenUp);
    return Naming::ofValue(
        std::move(views), _limits, text, *value, _references.proofOf(container.reference), isGivenUp);
}

Variables::Expected<json::Object> Variables::shown(Container const& container,
                                                   Naming const& naming,
                                                   uint64_t index,
                                                   symbols::Value const& value,
                                                   Request const& request)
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
    auto name = _references.nameOf(container.reference, index, own, value.place());
    if (!name.has_value())
        return std::unexpected { errorOf(name.error(), 0) };
    auto const origin = Origin { .kind = Origin::Kind::Child, .parent = container.reference, .index = index };
    auto each = described({ { "name", *std::move(name) } }, origin, container.frame, value);
    if (!each.has_value())
        return each;
    auto expression = naming.nameOf(index, own, value);
    // A search that was given up says nothing of the name, and the client may hold the reference already.
    if (_watch->isCancelled(request.seq))
        return std::unexpected { RequestError { .code = RequestErrorCode::Cancelled } };
    if (expression.has_value())
        each->set("evaluateName", *expression);
    _references.setExpression(origin, std::move(expression).value_or(""));
    auto const* const scope = std::get_if<ScopeView>(&container.view);
    if (scope == nullptr)
        return each;
    if (auto const attribute = rowOf(scope->scope.kind).attribute; !attribute.empty())
        each->set("presentationHint", json::Object { { "attributes", json::Array { attribute } } });
    return each;
}

Variables::Expected<json::Object> Variables::described(json::Object shown,
                                                       Origin const& origin,
                                                       std::size_t frame,
                                                       symbols::Value const& value)
{
    auto const count = value.childCount();
    auto const hasRaw = !value.raw().isSameAs(value);
    auto reference = Expected<int64_t> { 0 };
    if (hasContent(value))
        reference = referenceFor(origin, value);
    if (!reference.has_value())
        return std::unexpected { reference.error() };
    auto text = value.text();
    shown.set("value", text.empty() ? std::string { "not available" } : std::move(text));
    if (_client[static_cast<std::size_t>(ClientFeature::VariableType)] == Support::Yes)
        shown.set("type", shownName(value.typeName(), _limits.typeBytes));
    shown.set("variablesReference", *reference);
    if (*reference != 0 && isPagedByClient(count))
    {
        shown.set("indexedVariables", static_cast<int64_t>(std::min(*count, uint64_t { INT32_MAX })));
        shown.set("namedVariables", hasRaw ? 1 : 0);
    }
    if (_client[static_cast<std::size_t>(ClientFeature::MemoryReferences)] == Support::Yes)
        if (auto const address = value.address(); address.has_value())
            if (auto memory = _frames->memoryReference(frame, *address); memory.has_value())
                shown.set("memoryReference", *std::move(memory));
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
