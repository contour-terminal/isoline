// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/detail/Breakpoints.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <ranges>
#include <system_error>
#include <utility>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/dap/detail/Output.hpp>
#include <isoline/dap/detail/ShownName.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::dap::detail
{

namespace
{
    /// What a person is told of a breakpoint that the debugger refused.
    struct RefusalRow
    {
        debug::BreakpointErrorCode code;
        std::string_view message;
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
    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, Refusals.size()),
                                      [](std::size_t index) {
                                          return std::to_underlying(Refusals[index].code) == index;
                                      }),
                  "each refusal is at the index of its code");

    constexpr std::string_view messageOf(debug::BreakpointErrorCode code)
    {
        return Refusals.at(std::to_underlying(code)).message;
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
                         ClientFiles& files,
                         Limits const& limits):
    _debugger { &debugger },
    _modules { modules },
    _files { &files },
    _most { limits.breakpoints },
    _mostOfRequest { limits.breakpointsOfRequest },
    _mostLogged { limits.outputEventBytes }
{
}

std::vector<BreakpointState> Breakpoints::replace(BreakpointGroup const& group,
                                                  std::span<AskedBreakpoint const> asked)
{
    // A group is a file of the client's: another one keeps its breakpoints, though it may lead to the same
    // file of the program.
    auto known = group;
    auto file = FileChoice {};
    if (group.kind == BreakpointKind::Line)
    {
        known.file = ClientFiles::keyOf(group.file);
        file = _files->choose(group.file);
        _files->named(group.file,
                      file,
                      asked.empty() ? ClientFiles::Breakpoints::None : ClientFiles::Breakpoints::Some);
    }
    auto old = std::vector<int64_t> {};
    for (auto const& [id, row]: _rows)
        if (row.group == known)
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
        _rows.emplace(*id, rowOf(*id, known, each));
    }
    auto found =
        group.kind == BreakpointKind::Line ? placesOfLines(file, lines) : std::vector<Found>(fresh.size());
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
    {
        if (!id.has_value())
        {
            states.push_back(
                { .message = std::format("too many breakpoints: at most {} are set at once, and {} in all",
                                         _mostOfRequest,
                                         _most) });
            continue;
        }
        auto& state = states.emplace_back(_rows.at(*id).state);
        if (group.kind != BreakpointKind::Line || state.set == BreakpointState::Set::No)
            continue;
        // The answer is of the file the client knows: an editor would take a breakpoint along to any other.
        state.position.path = group.file;
        if (!file.remark.empty())
            state.message += (state.message.empty() ? "" : "; ") + file.remark;
    }
    return states;
}

BreakpointHit Breakpoints::hit(CodeAddress const& where, IHitFrame& frame)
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
        auto const place = std::ranges::find(row.places, key, &Breakpoints::keyOf);
        auto const line = place != row.places.end() ? place->position : symbols::SourcePosition {};
        auto judgement = judge(row, line, frame);
        if (judgement.log.has_value())
            hit.notes.push_back(
                { .kind = NoteKind::Log, .text = *std::move(judgement.log), .position = line });
        if (judgement.holds == Holds::No)
            continue;
        if (judgement.holds == Holds::NotKnown)
        {
            // Who asks for a message does not want the program to stop, whatever the reason.
            auto const isLogPoint = row.logMessage.has_value();
            auto why = std::format(
                "breakpoint {} {} here: {}", id, isLogPoint ? "logs nothing" : "stops", judgement.reason);
            if (!isLogPoint)
                hit.description += (hit.description.empty() ? "" : "; ") + why;
            if (row.told.size() < MostReasons && row.told.insert(std::move(judgement.reason)).second)
                hit.notes.push_back({ .text = std::move(why) });
            if (isLogPoint)
                continue;
        }
        if (hit.ids.empty())
            hit.kind = row.group.kind;
        hit.ids.push_back(id);
        if (line.line != 0)
            hit.lines.push_back(line);
    }
    return hit;
}

Breakpoints::Judgement Breakpoints::judge(Row& row,
                                          symbols::SourcePosition const& line,
                                          IHitFrame& frame) const
{
    if (row.condition.has_value())
    {
        auto const holds =
            frame.evaluate(*row.condition, line).and_then([](symbols::ExpressionResult const& result) {
                return result.holds();
            });
        if (!holds.has_value())
            return { .holds = Holds::NotKnown,
                     .reason = std::format("whether `{}` holds is not known: {}",
                                           shownName(row.asked.condition, row.asked.condition.size()),
                                           holds.error()) };
        if (!*holds)
            return { .holds = Holds::No };
    }
    ++row.hits;
    if (row.hitCondition.has_value() && !row.hitCondition->holds(row.hits))
        return { .holds = Holds::No };
    if (row.logMessage.has_value())
        return { .holds = Holds::No, .log = row.logMessage->written(frame, line, _mostLogged) };
    return {};
}

Breakpoints::Row Breakpoints::rowOf(int64_t id, BreakpointGroup const& group, AskedBreakpoint const& asked)
{
    auto row = Row { .group = group, .asked = asked, .state = { .id = id } };
    // What cannot be read is refused now: at a hit nobody could say what was meant. Of several mistakes a
    // person is told all.
    auto const refuse = [&row](std::string_view why) {
        row.refusal.append(row.refusal.empty() ? "" : "; ").append(why);
    };
    auto const isBlank = [](std::string_view text) {
        return text.find_first_not_of(" \t") == std::string::npos;
    };
    if (!isBlank(asked.condition))
    {
        auto condition = symbols::Expression::parse(asked.condition);
        if (condition.has_value())
            row.condition = *std::move(condition);
        else
            refuse(std::format("the condition cannot be read: {}",
                               symbols::describe(condition.error(), asked.condition)));
    }
    if (!isBlank(asked.hitCondition))
    {
        row.hitCondition = HitCondition::read(asked.hitCondition);
        if (!row.hitCondition.has_value())
            refuse(std::format(
                "`{}` is no condition on hits, which is one of {}", asked.hitCondition, HitConditionForms));
    }
    if (!asked.logMessage.empty())
    {
        auto message = LogMessage::read(asked.logMessage);
        if (message.has_value())
            row.logMessage = *std::move(message);
        else
            refuse(std::format("the log message cannot be read: {}", message.error()));
    }
    return row;
}

std::vector<Breakpoints::Found> Breakpoints::placesOfLines(
    FileChoice const& file, std::span<AskedBreakpoint const* const> asked) const
{
    auto found = std::vector<Found>(asked.size());
    // Only a number of 32 bits is a line.
    constexpr auto MostLine = int64_t { std::numeric_limits<uint32_t>::max() };
    auto lines = std::vector<uint32_t> {};
    auto places = std::vector<std::size_t> {}; // Whose each line is.
    for (auto const index: std::views::iota(std::size_t { 0 }, asked.size()))
    {
        auto const line = asked[index]->line;
        if (!file.problem.empty())
            found[index].notes.push_back(file.problem);
        else if (line < 1 || line > MostLine)
            found[index].notes.push_back(std::format("there is no line {}", line));
        else
        {
            lines.push_back(static_cast<uint32_t>(line));
            places.push_back(index);
        }
    }
    for (auto const& each: file.files)
    {
        auto ofFile = std::vector<Found>(lines.size());
        for (auto const module: each.modules)
            addPlacesOfLines(each.path, module, lines, ofFile);
        for (auto const index: std::views::iota(std::size_t { 0 }, lines.size()))
        {
            auto& one = found[places[index]];
            if (one.places.empty())
                one.position = ofFile[index].position;
            std::ranges::move(ofFile[index].places, std::back_inserter(one.places));
            std::ranges::move(ofFile[index].notes, std::back_inserter(one.notes));
        }
    }
    for (auto const index: places)
        if (auto& one = found[index]; one.places.empty() && one.notes.empty())
            one.notes.push_back(symbols::describe({ .code = symbols::SymbolErrorCode::NoCode }));
    return found;
}

void Breakpoints::addPlacesOfLines(std::string const& file,
                                   std::size_t module,
                                   std::span<uint32_t const> lines,
                                   std::span<Found> found) const
{
    auto const answers = _modules[module].symbols->placesOf(file, lines);
    // A source may be anybody's: what it does not answer has no code.
    for (auto const index: std::views::iota(std::size_t { 0 }, std::min(answers.size(), lines.size())))
    {
        auto& one = found[index];
        auto const& answer = answers[index];
        if (!answer.has_value())
        {
            // That there is no code is of interest only if no module has any.
            if (answer.error().code != symbols::SymbolErrorCode::NoCode)
                one.notes.push_back(symbols::describe(answer.error()));
            continue;
        }
        // Where a module has no code of the line but another has, the next line of the first is not meant.
        if (answer->places.empty() || (!one.places.empty() && answer->position.line > one.position.line))
            continue;
        if (one.places.empty() || answer->position.line < one.position.line)
        {
            one.places.clear();
            one.position = answer->position;
        }
        if (!answer->detail.empty())
            one.notes.push_back(answer->detail);
        for (auto const& place: answer->places)
            one.places.push_back(
                { .module = module, .location = place.location, .position = place.position });
    }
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
            if (all.error().code != symbols::SymbolErrorCode::NoSuchFunction)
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
        found.notes.push_back(
            indexIn(name).has_value()
                ? std::format("there is no function `{}`", name)
                : std::format(
                      "no function `{}` has code: there is none of that name, or the compiler left nothing "
                      "of it; set a breakpoint on a line that calls it instead",
                      name));
    return found;
}

void Breakpoints::addNamedFunction(std::size_t module, std::string_view name, Found& found) const
{
    auto const& map = _modules[module].map;
    if (!map.has_value() || firstWithCodeOf(_modules, module) != module)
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
    auto const module = firstWithCodeOf(_modules, std::size_t { address->module } - 1);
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
    if (!row.refusal.empty())
    {
        row.state.message = row.refusal;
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
    // An instruction may be the first of an inlined call, whose frame is shown for its line.
    if (row.group.kind == BreakpointKind::Instruction)
        for (auto& place: row.places)
            if (auto const& symbols = _modules[place.module].symbols; symbols != nullptr)
                place.position = symbols->positionOf(place.location).value_or(symbols::SourcePosition {});
    auto const& first = row.places.front();
    row.state.set = BreakpointState::Set::Yes;
    row.state.address = { .module = static_cast<uint32_t>(first.module) + 1,
                          .offset = first.location.offset };
    row.state.position = row.group.kind == BreakpointKind::Instruction ? first.position : found.position;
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
        Require(cleared.has_value());
        _stops.erase(stop);
    }
}

} // namespace isoline::dap::detail
