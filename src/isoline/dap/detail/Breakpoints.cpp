// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Breakpoints.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <functional>
#include <limits>
#include <ranges>
#include <system_error>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// What a person is told of a breakpoint that the debugger refused.
    struct RefusalRow
    {
        debug::BreakpointErrorCode code; ///< Why it was.
        std::string_view message;        ///< It in words.
    };

    constexpr auto Refusals = std::to_array<RefusalRow>({
        { .code = debug::BreakpointErrorCode::NoSuchFunction, .message = "there is no such function" },
        { .code = debug::BreakpointErrorCode::ImportedFunction,
          .message = "the function is imported: its code is not in this module" },
        { .code = debug::BreakpointErrorCode::NoSuchInstruction, .message = "there is no such instruction" },
        { .code = debug::BreakpointErrorCode::NotAStop,
          .message = "nothing there is ever run, nor behind it in the function" },
        { .code = debug::BreakpointErrorCode::NoDebugCode,
          .message = "the module was made without debug code, so nothing in it stops" },
        { .code = debug::BreakpointErrorCode::NoSuchBreakpoint, .message = "there is no such breakpoint" },
    });

    constexpr std::string_view messageOf(debug::BreakpointErrorCode code)
    {
        return std::ranges::find(Refusals, code, &RefusalRow::code)->message;
    }

    /// The function index of `func[7]`.
    std::optional<uint32_t> indexIn(std::string_view name)
    {
        constexpr auto Before = std::string_view { "func[" };
        if (!name.starts_with(Before) || !name.ends_with(']'))
            return std::nullopt;
        auto const digits = name.substr(Before.size(), name.size() - Before.size() - 1);
        auto index = uint32_t { 0 };
        auto const* const end = std::to_address(digits.end());
        auto const read = std::from_chars(std::to_address(digits.begin()), end, index);
        return read.ec == std::errc {} && read.ptr == end ? std::optional { index } : std::nullopt;
    }

    /// The functions a module itself calls @p name: in its name section, by an export, or by their index.
    std::vector<uint32_t> functionsNamed(debug::CodeMap const& map, std::string_view name)
    {
        auto const& module = map.module();
        auto const imported = static_cast<uint32_t>(module.importedCount(binary::ExternKind::Func));
        auto const count = imported + static_cast<uint32_t>(module.code.size());
        auto found = std::vector<uint32_t> {};
        if (auto const index = indexIn(name); index.has_value() && *index < count)
            found.push_back(*index);
        for (auto const& each: module.exports)
            if (each.kind == binary::ExternKind::Func && each.name == name)
                found.push_back(each.index);
        for (auto const function: std::views::iota(uint32_t { 0 }, count))
            if (map.functionName(function) == name)
                found.push_back(function);
        std::ranges::sort(found);
        auto const again = std::ranges::unique(found);
        found.erase(again.begin(), again.end());
        return found;
    }

    /// Whether an error of a symbol source says no more than that this module has nothing to do with it.
    bool isElsewhere(symbols::SymbolError const& error)
    {
        return error.code == symbols::SymbolErrorCode::NoSuchFile
               || error.code == symbols::SymbolErrorCode::NoSuchFunction;
    }

    std::string joined(std::vector<std::string> const& notes)
    {
        auto text = std::string {};
        for (auto const& note: notes)
            text += (text.empty() ? "" : "; ") + note;
        return text;
    }
} // namespace

Breakpoints::Breakpoints(debug::Debugger& debugger,
                         std::span<ModuleView const> modules,
                         Limits const& limits):
    _debugger { &debugger },
    _modules { modules },
    _most { limits.breakpoints },
    _mostOfRequest { limits.breakpointsOfRequest }
{
}

std::vector<BreakpointState> Breakpoints::replace(BreakpointGroup const& group,
                                                  std::span<AskedBreakpoint const> asked)
{
    auto old = std::vector<int64_t> {};
    for (auto const& [id, row]: _rows)
        if (row.group == group)
            old.push_back(id);

    // First those that stay, each once, and those that go: they make room.
    auto const taken = asked.first(std::min(asked.size(), _mostOfRequest));
    auto ids = std::vector<std::optional<int64_t>>(asked.size());
    for (auto const& [index, each]: core::views::enumerate(taken))
    {
        auto const same = std::ranges::find_if(old, [&](int64_t id) { return _rows.at(id).asked == each; });
        if (same == old.end())
            continue;
        ids[static_cast<std::size_t>(index)] = *same;
        old.erase(same);
    }
    for (auto const id: old)
    {
        clear(id, _rows.at(id));
        _rows.erase(id);
    }

    // Then the new ones, whose lines are looked for all at once.
    auto fresh = std::vector<int64_t> {};
    auto lines = std::vector<AskedBreakpoint const*> {};
    for (auto const& [index, each]: core::views::enumerate(taken))
    {
        auto& id = ids[static_cast<std::size_t>(index)];
        if (id.has_value() || _rows.size() >= _most)
            continue;
        id = ++_lastId;
        fresh.push_back(*id);
        lines.push_back(&each);
        _rows.emplace(*id,
                      Row { .group = group,
                            .asked = each,
                            .hitCondition = HitCondition::read(each.hitCondition),
                            .state = { .id = id } });
    }
    auto found = group.kind == BreakpointKind::Line ? placesOfLines(group.file, lines)
                                                    : std::vector<Found>(fresh.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, fresh.size()))
    {
        auto& row = _rows.at(fresh[index]);
        if (group.kind == BreakpointKind::Function)
            found[index] = placesOfFunction(row.asked.name);
        else if (group.kind == BreakpointKind::Instruction)
            found[index] = placeOfInstruction(row.asked.address);
        set(fresh[index], row, std::move(found[index]));
    }

    auto states = std::vector<BreakpointState> {};
    states.reserve(asked.size());
    for (auto const& id: ids)
        states.push_back(
            id.has_value()
                ? _rows.at(*id).state
                : BreakpointState { .message = std::format(
                                        "too many breakpoints: at most {} are set at once, and {} in all",
                                        _mostOfRequest,
                                        _most) });
    return states;
}

BreakpointHit Breakpoints::hit(CodeAddress const& where)
{
    auto hit = BreakpointHit {};
    auto const key = Key { where.module - 1, where.offset };
    auto const stop = _stops.find(key);
    // Those that were here may have been cleared while the guest was parked at them.
    if (stop == _stops.end())
        return hit;
    for (auto const id: stop->second.rows)
    {
        auto& row = _rows.at(id);
        auto const judgement = judge(row);
        if (judgement.holds == Holds::No)
            continue;
        if (judgement.holds == Holds::NotKnown)
            hit.notes.push_back(std::format("breakpoint {} stops here: {}", id, judgement.reason));
        if (hit.ids.empty())
            hit.kind = row.group.kind;
        hit.ids.push_back(id);
        for (auto const& place: row.places)
            if (keyOf(place) == key && place.position.line != 0)
                hit.lines.push_back(place.position);
    }
    return hit;
}

Breakpoints::Judgement Breakpoints::judge(Row& row)
{
    ++row.hits;
    if (!row.asked.condition.empty())
        return { .holds = Holds::NotKnown,
                 .reason = std::format("whether `{}` holds is not known, as conditions are not evaluated yet",
                                       row.asked.condition) };
    if (row.hitCondition.has_value() && !row.hitCondition->holds(row.hits))
        return { .holds = Holds::No };
    if (!row.asked.logMessage.empty())
        return { .holds = Holds::NotKnown, .reason = "log messages are not written yet" };
    return {};
}

std::vector<Breakpoints::Found> Breakpoints::placesOfLines(
    std::string_view file, std::span<AskedBreakpoint const* const> asked) const
{
    auto found = std::vector<Found>(asked.size());
    auto errors = std::vector<std::vector<symbols::SymbolError>>(asked.size());
    constexpr auto MostLine = int64_t { std::numeric_limits<uint32_t>::max() };
    // Only a number of 32 bits is a line. The others are answered below.
    auto lines = std::vector<uint32_t> {};
    auto places = std::vector<std::size_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, asked.size()))
    {
        auto const line = asked[index]->line;
        if (line < 1 || line > MostLine)
        {
            found[index].notes.push_back(std::format("there is no line {}", line));
            continue;
        }
        lines.push_back(static_cast<uint32_t>(line));
        places.push_back(index);
    }
    if (lines.empty())
        return found;

    auto isAnySource = false;
    for (auto const module: std::views::iota(std::size_t { 0 }, _modules.size()))
    {
        auto const& symbols = _modules[module].symbols;
        if (symbols == nullptr)
            continue;
        isAnySource = true;
        auto answers = symbols->placesOf(file, lines);
        for (auto const answer: std::views::iota(std::size_t { 0 }, answers.size()))
        {
            auto& one = found[places[answer]];
            if (!answers[answer].has_value())
            {
                errors[places[answer]].push_back(answers[answer].error());
                continue;
            }
            auto const& all = *answers[answer];
            // Where a module has no code of the line but another has, the next line of the first is not
            // meant.
            if (!one.places.empty() && all.position.line > one.position.line)
                continue;
            if (one.places.empty() || all.position.line < one.position.line)
            {
                one.places.clear();
                one.position = all.position;
            }
            if (!all.detail.empty())
                one.notes.push_back(all.detail);
            for (auto const& place: all.places)
                one.places.push_back(
                    { .module = module, .location = place.location, .position = place.position });
        }
    }
    for (auto const index: places)
    {
        auto& one = found[index];
        // A module that has never heard of the file is of interest only if none has.
        for (auto const& error: errors[index])
        {
            // Nor is one without code there, if another has some.
            auto const isMissed =
                error.code == symbols::SymbolErrorCode::NoCode ? one.places.empty() : !isElsewhere(error);
            if (isMissed)
                one.notes.push_back(symbols::describe(error));
        }
        if (!one.places.empty() || !one.notes.empty())
            continue;
        one.notes.push_back(isAnySource ? symbols::describe(errors[index].front())
                                        : std::string { "no module of the program has debug information" });
    }
    return found;
}

Breakpoints::Found Breakpoints::placesOfFunction(std::string_view name) const
{
    auto found = Found {};
    for (auto const module: std::views::iota(std::size_t { 0 }, _modules.size()))
    {
        auto const& symbols = _modules[module].symbols;
        if (symbols == nullptr)
        {
            addNamedFunction(module, name, found);
            continue;
        }
        auto const all = symbols->placesOfFunction(name);
        if (!all.has_value())
        {
            if (!isElsewhere(all.error()))
                found.notes.push_back(symbols::describe(all.error()));
            // A function made without debug information has a name all the same.
            addNamedFunction(module, name, found);
            continue;
        }
        if (found.places.empty())
            found.position = all->position;
        if (!all->detail.empty())
            found.notes.push_back(all->detail);
        for (auto const& place: all->places)
            found.places.push_back(
                { .module = module, .location = place.location, .position = place.position });
    }
    if (found.places.empty() && found.notes.empty())
        found.notes.push_back(std::format("there is no function `{}`", name));
    return found;
}

void Breakpoints::addNamedFunction(std::size_t module, std::string_view name, Found& found) const
{
    auto const& map = _modules[module].map;
    if (!map.has_value())
        return;
    for (auto const function: functionsNamed(*map, name))
    {
        auto const location = map->locationOf(function, 0);
        if (location.has_value())
            found.places.push_back({ .module = module, .location = *location });
        else
            found.notes.push_back(
                std::format("{}: {}", _modules[module].name, messageOf(location.error().code)));
    }
}

Breakpoints::Found Breakpoints::placeOfInstruction(std::optional<CodeAddress> const& address) const
{
    if (!address.has_value())
        return { .notes = { "it is not the address of an instruction" } };
    if (address->module < 1 || address->module > _modules.size())
        return { .notes = { "no module of the program has this address" } };
    auto const module = std::size_t { address->module } - 1;
    auto const& view = _modules[module];
    if (!view.map.has_value())
        return { .notes = { std::string { messageOf(debug::BreakpointErrorCode::NoDebugCode) } } };
    auto const function = view.map->functionAt(address->offset);
    if (!function.has_value())
        return { .notes = { "there is no code at this address" } };
    return { .places = {
                 { .module = module, .location = { .function = *function, .offset = address->offset } } } };
}

void Breakpoints::set(int64_t id, Row& row, Found found)
{
    if (!row.asked.hitCondition.empty() && !row.hitCondition.has_value())
    {
        row.state.message = std::format(
            "`{}` is no condition on hits, which is one of {}", row.asked.hitCondition, HitConditionForms);
        return;
    }
    auto notes = std::move(found.notes);
    auto refused = std::size_t { 0 };
    auto refusal = std::string_view {};
    for (auto& place: found.places)
    {
        auto taken = take(id, std::move(place));
        if (!taken.has_value())
        {
            ++refused;
            refusal = messageOf(taken.error().code);
        }
        // Two places may have moved to one.
        else if (!std::ranges::contains(row.places, keyOf(*taken), &Breakpoints::keyOf))
            row.places.push_back(*std::move(taken));
    }
    if (refused != 0)
        notes.push_back(row.places.empty() ? std::string { refusal }
                                           : std::format("{} of its {} places cannot be set: {}",
                                                         refused,
                                                         found.places.size(),
                                                         refusal));
    row.state.message = joined(notes);
    if (row.places.empty())
        return;
    auto const& first = row.places.front();
    row.state.set = BreakpointState::Set::Yes;
    row.state.address = { .module = static_cast<uint32_t>(first.module) + 1,
                          .offset = first.location.offset };
    row.state.position = std::move(found.position);
    if (row.group.kind == BreakpointKind::Instruction)
        if (auto const& symbols = _modules[first.module].symbols; symbols != nullptr)
            row.state.position = symbols->positionOf(first.location).value_or(symbols::SourcePosition {});
}

std::expected<Breakpoints::Place, debug::BreakpointError> Breakpoints::take(int64_t id, Place place)
{
    if (auto const there = _stops.find(keyOf(place)); there != _stops.end())
    {
        if (there->second.rows.back() != id)
            there->second.rows.push_back(id);
        return place;
    }
    auto const made = _debugger->setBreakpoint(_modules[place.module].module, place.location);
    if (made.has_value())
    {
        _stops.emplace(keyOf(place), Stop { .breakpoint = *made, .rows = { id } });
        return place;
    }
    if (!made.error().nextStop.has_value())
        return std::unexpected { made.error() };
    // The next stop is one: this ends with it.
    place.location = *made.error().nextStop;
    return take(id, std::move(place));
}

void Breakpoints::clear(int64_t id, Row const& row)
{
    for (auto const& place: row.places)
    {
        auto const stop = _stops.find(keyOf(place));
        std::erase(stop->second.rows, id);
        if (!stop->second.rows.empty())
            continue;
        // Nobody else clears any.
        auto const cleared = _debugger->clearBreakpoint(stop->second.breakpoint);
        ISOLINE_PRECONDITION(cleared.has_value());
        _stops.erase(stop);
    }
}

} // namespace isoline::dap::detail
