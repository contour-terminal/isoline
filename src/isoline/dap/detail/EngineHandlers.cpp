// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/EngineHandlers.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <format>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/dap/Address.hpp>
#include <isoline/dap/detail/Output.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// How a stop of the engine is shown, where nothing more is known of it.
    struct StopRow
    {
        debug::StopReason reason; ///< The engine's reason.
        StopKind kind;            ///< The protocol's.
    };

    constexpr auto StopRows = std::to_array<StopRow>({
        { .reason = debug::StopReason::Breakpoint, .kind = StopKind::Breakpoint },
        { .reason = debug::StopReason::Step, .kind = StopKind::Step },
        { .reason = debug::StopReason::Pause, .kind = StopKind::Pause },
        { .reason = debug::StopReason::Entry, .kind = StopKind::Entry },
        { .reason = debug::StopReason::Trap, .kind = StopKind::Exception },
        { .reason = debug::StopReason::Throw, .kind = StopKind::Exception },
    });

    constexpr bool isControl(char character) noexcept
    {
        return static_cast<unsigned char>(character) < 0x20 || character == 0x7F;
    }

    /// A count or position the client gave, of which a negative one is 0.
    std::size_t countIn(json::Value const& value, std::size_t absent)
    {
        auto const number = value.asInteger();
        return number.has_value() ? static_cast<std::size_t>(std::max(*number, int64_t { 0 })) : absent;
    }
} // namespace

std::string shownName(std::string_view name, std::size_t most)
{
    auto shown = std::string { name.substr(0, endOfCharacters(name.substr(0, most))) };
    std::ranges::replace_if(shown, isControl, '?');
    if (shown.size() < name.size())
        shown += "...";
    return shown;
}

EngineHandlers::EngineHandlers(IGuestAccess& guest, Limits const& limits):
    _guest { &guest }, _limits { limits }
{
}

void EngineHandlers::clientIs(ClientFeatures const& features)
{
    _client = features;
}

std::vector<json::Object> EngineHandlers::programLoaded()
{
    auto events = std::vector<json::Object> {};
    for (auto const& [index, module]: core::views::enumerate(_guest->debuggee()->modules()))
    {
        auto map = debug::CodeMap::of(module.module);
        if (!map.has_value())
            events.push_back(outputEvent(
                OutputCategory::Console,
                std::format("{}: made without debug code, so nothing in it stops\n", module.name)));
        _maps.push_back(map.has_value() ? std::optional { *std::move(map) } : std::nullopt);
        events.push_back(event("module",
                               json::Object { { "reason", "new" },
                                              { "module",
                                                json::Object { { "id", static_cast<int64_t>(index) + 1 },
                                                               { "name", module.name } } } }));
    }
    return events;
}

std::span<EngineHandlers::Row const> EngineHandlers::rows() noexcept
{
    static constexpr auto Rows =
        std::to_array<Row>({ { .command = Command::StackTrace, .answer = &EngineHandlers::stackTrace } });
    return Rows;
}

Answer EngineHandlers::answer(Command command, Request const& request)
{
    auto const all = rows();
    auto const row = std::ranges::find(all, command, &Row::command);
    if (row != all.end())
        return (this->*row->answer)(request);
    return { .body = std::unexpected {
                 RequestError { .code = RequestErrorCode::Unsupported, .detail = request.command } } };
}

std::vector<ThreadEntry> EngineHandlers::threads()
{
    auto threads = _guest->debuggee()->threads();
    // A program between its last thread's end and its own has none.
    if (threads.empty())
        threads.push_back({ .id = 1, .name = "main", .state = ThreadState::Ready });
    return threads;
}

StopVerdict EngineHandlers::decide(debug::StopReason reason, PauseAsked /*asked*/)
{
    auto const threads = this->threads();
    auto const running = std::ranges::find(threads, ThreadState::Runs, &ThreadEntry::state);
    auto stop = ShownStop { .kind = std::ranges::find(StopRows, reason, &StopRow::reason)->kind,
                            .threadId = running != threads.end() ? running->id : threads.front().id };
    auto const* const guest = _guest->pausedGuest();
    if (auto const trap = guest->trap(); trap.has_value())
    {
        // A component's trap is a host function's to the core code; the component says which it is.
        auto const text = _guest->debuggee()->trapText();
        stop.text = text.empty() ? std::string { runtime::specMessage(*trap) } : text;
    }
    else if (guest->thrown().has_value())
        stop.text = "an exception is thrown";
    return stop;
}

void EngineHandlers::resumed()
{
    _firstFrame += static_cast<int64_t>(std::exchange(_framesGiven, 0));
}

Answer EngineHandlers::stackTrace(Request const& request)
{
    auto& guest = *_guest->pausedGuest();
    auto const frames = guest.frames();
    auto const start = std::min(countIn(request.arguments["startFrame"], 0), frames.size());
    // No count, and 0, are all frames.
    auto const asked = countIn(request.arguments["levels"], 0);
    auto const count =
        std::min({ frames.size() - start, asked == 0 ? frames.size() : asked, _limits.framesOfAnswer });
    _framesGiven = frames.size();
    auto shown = json::Array {};
    shown.reserve(count);
    for (auto const index: std::views::iota(start, start + count))
        shown.emplace_back(frameOf(_firstFrame + static_cast<int64_t>(index), guest, frames[index]));
    return { .body = json::Object { { "stackFrames", std::move(shown) }, { "totalFrames", frames.size() } } };
}

json::Object EngineHandlers::frameOf(int64_t id, debug::PausedGuest& guest, debug::FrameInfo const& frame)
{
    auto shown = json::Object { { "id", id }, { "name", "[host]" }, { "line", 0 }, { "column", 0 } };
    auto const* const module = guest.moduleOf(frame);
    if (module == nullptr)
    {
        shown.set("presentationHint", "label");
        return shown;
    }
    // Without a source, an editor shows it greyed.
    shown.set("presentationHint", "subtle");
    auto const place = placeOf(*module);
    if (!place.has_value())
    {
        shown.set("name", std::format("func[{}]", frame.location.function));
        return shown;
    }
    shown.set("name", nameOf(*place, frame.location.function));
    shown.set("moduleId", static_cast<int64_t>(*place) + 1);
    if (auto address =
            referenceTo({ .module = static_cast<uint32_t>(*place) + 1, .offset = frame.location.offset }))
        shown.set("instructionPointerReference", *std::move(address));
    return shown;
}

std::optional<std::size_t> EngineHandlers::placeOf(api::Module const& module) const
{
    // Copies of a module share their code.
    auto const modules = _guest->debuggee()->modules();
    auto const found = std::ranges::find_if(
        modules, [&](ModuleEntry const& entry) { return entry.module.code() == module.code(); });
    if (found == modules.end())
        return std::nullopt;
    return static_cast<std::size_t>(found - modules.begin());
}

std::string EngineHandlers::nameOf(std::size_t module, uint32_t function) const
{
    auto const& map = _maps[module];
    auto const name = map.has_value() ? map->functionName(function) : std::nullopt;
    return name.has_value() && !name->empty() ? shownName(*name, _limits.nameBytes)
                                              : std::format("func[{}]", function);
}

} // namespace isoline::dap::detail
