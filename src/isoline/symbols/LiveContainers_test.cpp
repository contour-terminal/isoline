// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/dwarf/Expression.hpp>
#include <isoline/dwarf/testing/DebugGuest.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/testing/LiveGuest.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/SourceText.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

// The standard library's containers in a guest that runs (containers.cpp): their raw views, what they show at
// every line of the library that changes them, and what a person changes in them. LiveValues compares their
// values at rest.

using namespace isoline::symbols;
using namespace isoline::symbols::testing;
namespace debug = isoline::debug;

namespace
{

constexpr auto Source = std::string_view { "containers.cpp" };

/// A type of the library, and what its raw view has.
struct RawView
{
    std::string_view type;    ///< What the type's name begins with; the first row that fits is meant.
    std::string_view members; ///< The names of the children, or what the only or first one begins with.
};

/// Every type of the library that Isoline shows in its own way, and vector<bool>, which it does not.
constexpr auto RawViews = std::to_array<RawView>({
    { "std::string_view", "npos __data_ __size_" },
    { "std::string", "__endian_factor __rep_ __alloc_ npos __alignment" },
    { "std::vector<bool>", "__begin_ __size_ __cap_ __alloc_ __bits_per_word" },
    { "std::vector<", "__layout_" },
    { "std::array<int, 0>", "" },
    { "std::array<", "__elems_" },
    { "std::span<int, 3>", "extent __data_" },
    { "std::span<", "extent __data_ __size_" },
    { "std::deque<", "__block_size __map_ __start_ __size_ __alloc_" },
    { "std::list<", "std::__list_imp<" },
    { "std::forward_list<", "std::__forward_list_base<" },
    { "std::map<", "__tree_" },
    { "std::multimap<", "__tree_" },
    { "std::set<", "__tree_" },
    { "std::multiset<", "__tree_" },
    { "std::unordered_map<", "__table_" },
    { "std::unordered_multimap<", "__table_" },
    { "std::unordered_set<", "__table_" },
    { "std::unordered_multiset<", "__table_" },
    { "std::pair<", "first second" },
    { "std::tuple<>", "" },
    { "std::tuple<", "__base_" },
    { "std::optional<", "std::__optional_iterator_base<" },
    { "std::variant<", "std::__sfinae_ctor_base<" },
    { "std::expected<", "std::__expected_base<" },
    { "std::unique_ptr<", "__ptr_ __deleter_" },
    { "std::shared_ptr<", "__ptr_ __cntrl_" },
    { "std::weak_ptr<", "__ptr_ __cntrl_" },
    { "std::stack<", "c" },
    { "std::queue<", "c" },
    { "std::priority_queue<", "c comp" },
});

/// What a container shows that cannot be one.
constexpr auto NotOne = "damaged, or not constructed";

/// The variables of a frame's scopes of some kind.
[[nodiscard]] std::vector<Value> variablesOf(LiveGuest& live,
                                             PausedGuestStack& physical,
                                             LogicalFrame const& frame,
                                             std::initializer_list<ScopeKind> kinds)
{
    auto result = std::vector<Value> {};
    for (auto const& scope: live.symbols().scopes(frame))
        if (std::ranges::contains(kinds, scope.kind))
            for (auto const& value:
                 live.symbols().variables(frame, scope, physical.guest(frame.physicalFrame), 0, 1000).values)
                result.push_back(value);
    return result;
}

/// A value with its children and theirs, and why they end if anything is wrong: `size 2 { [0] = 1 }
/// !Damaged`. Of one that says itself that it cannot be shown, only that.
[[nodiscard]] std::string shown(Value const& value, int depth)
{
    auto text = value.text();
    auto const page = value.children(0, 20);
    if (depth == 0 || text == NotOne)
        return text;
    if (!page.values.empty())
    {
        auto separator = std::string_view { " { " };
        for (auto const& child: page.values)
            text += std::format("{}{} = {}",
                                std::exchange(separator, std::string_view { ", " }),
                                child.name(),
                                shown(child, depth - 1));
        text += " }";
    }
    switch (page.end)
    {
        case WalkEnd::Complete: return text;
        case WalkEnd::SizeReached: return text + " !SizeReached";
        case WalkEnd::Damaged: return text + " !Damaged";
        // No line of the library leaves a container so.
        case WalkEnd::PageFull:
        case WalkEnd::StepLimit:
        case WalkEnd::Cycle:
        case WalkEnd::OutsideMemory:
        case WalkEnd::NotReadable: break;
    }
    return text + " !Unexpected";
}

/// Reads a value and all below it, as deep as @p depth, and checks that what it says of itself is true.
void checkHonest(Value const& value, int depth)
{
    auto const text = value.text();
    CAPTURE(value.name(), value.typeName(), text);
    CHECK_FALSE(text.empty());
    CHECK_FALSE(value.typeName().empty());
    constexpr auto MostChildren = uint32_t { 50 };
    auto const page = value.children(0, MostChildren);
    CHECK(page.values.size() <= MostChildren);
    CHECK((page.end != WalkEnd::PageFull || !page.values.empty()));
    if (page.end == WalkEnd::Complete)
    {
        // Every child was reached: then they are as many as are promised.
        if (auto const count = value.childCount())
            CHECK(*count == page.values.size());
        constexpr auto Size = std::string_view { "size " };
        if (text.starts_with(Size))
            CHECK(text == std::format("{}{}", Size, page.values.size()));
    }
    if (depth > 0)
        for (auto const& child: page.values)
            checkHonest(child, depth - 1);
}

/// A line of `changing`, and what its container shows one after the other on the way to the next line. The
/// library keeps the size and the links in several steps, so in between there may be more or fewer elements
/// than the size says, or none that can be told. Each is what the memory holds.
struct Change
{
    std::string line;
    std::vector<std::string> states;
};
[[nodiscard]] std::vector<Change> changes()
{
    return {
        { "std::vector<int> row { 1, 2, 3 };", { NotOne, "size 0", "size 3 { [0] = 1, [1] = 2, [2] = 3 }" } },
        { "row.erase(row.begin());",
          { "size 3 { [0] = 1, [1] = 2, [2] = 3 }",
            "size 3 { [0] = 2, [1] = 3, [2] = 3 }",
            "size 2 { [0] = 2, [1] = 3 }" } },
        { "row.insert(row.begin(), 4);",
          { "size 2 { [0] = 2, [1] = 3 }",
            "size 3 { [0] = 2, [1] = 3, [2] = 3 }",
            "size 3 { [0] = 2, [1] = 2, [2] = 3 }",
            "size 3 { [0] = 4, [1] = 2, [2] = 3 }" } },
        { "row.push_back(5);",
          { "size 3 { [0] = 4, [1] = 2, [2] = 3 }",
            "size 0",
            NotOne,
            "size 4 { [0] = 4, [1] = 2, [2] = 3, [3] = 5 }" } },
        { "std::list<int> chain { 1, 2, 3 };",
          { NotOne,
            "size 0",
            NotOne,
            "size 1 { [0] = 1 }",
            "size 1 { [0] = 1 } !SizeReached",
            "size 2 { [0] = 1, [1] = 2 }",
            "size 2 { [0] = 1, [1] = 2 } !SizeReached",
            "size 3 { [0] = 1, [1] = 2, [2] = 3 }" } },
        { "chain.erase(chain.begin());",
          { "size 3 { [0] = 1, [1] = 2, [2] = 3 }",
            NotOne,
            "size 3 { [0] = 2, [1] = 3 } !Damaged",
            "size 2 { [0] = 2, [1] = 3 }" } },
        { "chain.push_front(5);",
          { "size 2 { [0] = 2, [1] = 3 }",
            NotOne,
            "size 2 { [0] = 5, [1] = 2 } !SizeReached",
            "size 3 { [0] = 5, [1] = 2, [2] = 3 }" } },
        { R"(std::map<int, std::string> names { { 1, "a" }, { 2, "b" }, { 3, "c" } };)",
          { NotOne,
            "size 0",
            NotOne,
            R"(size 1 { [1] = "a" })",
            R"(size 1 { [1] = "a" } !SizeReached)",
            R"(size 2 { [1] = "a", [2] = "b" })",
            R"(size 2 { [1] = "a", [2] = "b" } !SizeReached)",
            R"(size 2 { [1] = "a" } !Damaged)",
            R"(size 2 { [2] = "b", [3] = "c" })",
            NotOne,
            R"(size 2 { [1] = "a", [2] = "b" } !SizeReached)",
            R"(size 3 { [1] = "a", [2] = "b", [3] = "c" })" } },
        { "names.erase(2);",
          { R"(size 3 { [1] = "a", [2] = "b", [3] = "c" })",
            R"(size 2 { [1] = "a", [2] = "b" } !SizeReached)",
            R"(size 2 { [1] = "a", [2] = "b" })",
            R"(size 2 { [3] = "c" } !Damaged)",
            NotOne,
            R"(size 2 { [1] = "a", [3] = "c" })" } },
        { R"(names.insert({ 4, "a text too long to lie in the string" });)",
          { R"(size 2 { [1] = "a", [3] = "c" })",
            R"(size 2 { [1] = "a", [3] = "c" } !SizeReached)",
            R"(size 3 { [1] = "a", [3] = "c", [4] = "a text too long to lie in the string" })" } },
        { "std::unordered_set<int> hashed { 1, 2 };",
          { NotOne,
            "size 0",
            NotOne,
            "size 1 { [0] = 1 }",
            "size 1 { [0] = 2 } !SizeReached",
            "size 2 { [0] = 2, [1] = 1 }" } },
        { "hashed.insert(3);",
          { "size 2 { [0] = 2, [1] = 1 }",
            "size 2 { [0] = 3, [1] = 2 } !SizeReached",
            "size 3 { [0] = 3, [1] = 2, [2] = 1 }" } },
        { "hashed.rehash(20);", { "size 3 { [0] = 3, [1] = 2, [2] = 1 }" } },
        { "hashed.erase(2);",
          { "size 3 { [0] = 3, [1] = 2, [2] = 1 }",
            "size 3 { [0] = 3, [1] = 1 } !Damaged",
            "size 2 { [0] = 3, [1] = 1 }" } },
        { "std::deque<int> both { 1, 2 };", { NotOne, "size 0", "size 2 { [0] = 1, [1] = 2 }" } },
        { "both.push_front(0);",
          { "size 2 { [0] = 1, [1] = 2 }",
            NotOne,
            // It has its new blocks already, but not yet the place in them where it begins now. Nothing in it
            // tells that these are no elements.
            "size 2 { [0] = 200, [1] = 201 }",
            "size 2 { [0] = 1, [1] = 2 }",
            "size 2 { [0] = 0, [1] = 1 }",
            "size 3 { [0] = 0, [1] = 1, [2] = 2 }" } },
        { "both.pop_back();", { "size 3 { [0] = 0, [1] = 1, [2] = 2 }", "size 2 { [0] = 0, [1] = 1 }" } },
        { R"(std::string text = "short";)", { R"("")", R"("short")" } },
        { R"(text += ", and then too long to lie in the string";)",
          { R"("short")", R"("short, and then too long to lie in the string")" } },
        { R"(std::optional<std::string> maybe = "set";)", { NotOne, R"("set")" } },
        { "maybe.reset();", { R"("set")", "empty" } },
        { "std::variant<int, std::string> either = 1;", { NotOne, "1" } },
        { R"(either = "other";)", { "1", "valueless", R"("other")" } },
        { "}",
          {
              R"(size 3 { [1] = "a", [3] = "c", [4] = "a text too long to lie in the string" })",
              NotOne,
          } },

    };
}

/// The variable that a line of containers.cpp is marked with: `// changes: NAME`.
[[nodiscard]] std::map<uint32_t, std::string> markedLines()
{
    auto marked = std::map<uint32_t, std::string> {};
    auto number = uint32_t { 0 };
    auto const source = isoline::dwarf::testing::readGuestFile(Source);
    for (auto const each: source | std::views::split('\n'))
    {
        ++number;
        constexpr auto Mark = std::string_view { "// changes: " };
        auto const line = std::string_view { each };
        if (auto const at = line.find(Mark); at != std::string_view::npos)
            marked[number] = line.substr(at + Mark.size());
    }
    return marked;
}

/// The memory from where a function stands on the stack to the end: what the functions it calls keep below
/// that is not in it, so that it is the same as long as nothing changed that the function's variables have.
class MemoryAbove
{
  public:
    /// Begins at the stack pointer, which clang has in the first global, of the function that is paused.
    void begin(debug::PausedGuest& guest, IGuest& frame)
    {
        auto const pointer = frame.readWasm(WasmSpace::Global, 0);
        CHECK((pointer.has_value() && pointer->size == 4));
        _begin = 0;
        for (auto const index: { 3U, 2U, 1U, 0U })
            _begin = (_begin << 8U) | std::to_integer<uint64_t>(pointer.value().bytes[index]);
        _bytes.clear();
        static_cast<void>(hasChanged(guest));
    }

    /// Whether it changed since the last call.
    [[nodiscard]] bool hasChanged(debug::PausedGuest& guest)
    {
        auto const instance = guest.frames().back().instance;
        auto now = std::vector<std::byte>(guest.memorySize(instance, 0).value() - _begin);
        CHECK(guest.readMemory(instance, 0, _begin, now).has_value());
        return std::exchange(_bytes, std::move(now)) != _bytes;
    }

  private:
    uint64_t _begin = 0;
    std::vector<std::byte> _bytes;
};

/// What a path leads to from a local of a frame: names of children joined by `/`, `raw` being the raw view.
[[nodiscard]] std::optional<Value> valueAt(LiveGuest& live,
                                           PausedGuestStack& physical,
                                           LogicalFrame const& frame,
                                           std::string_view variable,
                                           std::string_view path)
{
    auto const locals = variablesOf(live, physical, frame, { ScopeKind::Locals });
    auto const local = std::ranges::find(locals, variable, &Value::name);
    auto part = local != locals.end() ? std::optional { *local } : std::nullopt;
    for (auto const each: path | std::views::split('/'))
    {
        if (!part.has_value())
            break;
        auto const name = std::string_view { each };
        if (name == "raw")
        {
            part = part->raw();
            continue;
        }
        auto const children = part->children(0, 100).values;
        auto const found = std::ranges::find(children, name, &Value::name);
        part = found != children.end() ? std::optional { *found } : std::nullopt;
    }
    return part;
}

/// A change that a person makes in a container, and the line of containers.cpp that finds it.
struct Written
{
    std::string_view variable;
    std::string_view path; ///< Which part of it (valueAt()).
    std::string_view text; ///< What is written.
    std::string_view then; ///< What the container shows then.
    std::string_view comparedIn;
};

constexpr auto Writes = std::to_array<Written>({
    { "localVector", "[1]", "51", "size 2 { [0] = 40, [1] = 51 }", "localVector[1] == 50" },
    { "localStrings",
      "[0]/raw/__rep_/__s/__data_/raw/[0]",
      "'e'",
      "size 1 { [0] = \"e\" }",
      "localStrings[0] == \"d\"" },
    { "localArray", "[2]", "1", "size 3 { [0] = 7, [1] = 8, [2] = 1 }", "localArray[2] == 9" },
    { "localDeque", "[2]", "1", "size 3 { [0] = 4, [1] = 5, [2] = 1 }", "localDeque[2] == 6" },
    { "localList", "[2]", "1", "size 3 { [0] = 3, [1] = 4, [2] = 1 }", "localList.back() == 5" },
    { "localMap",
      "[9]/raw/__rep_/__s/__data_/raw/[0]",
      "'j'",
      "size 1 { [9] = \"j\" }",
      "localMap.begin()->second == \"i\"" },
    { "localUnorderedMap",
      "[\"two\"]",
      "1",
      "size 1 { [\"two\"] = 1 }",
      "localUnorderedMap.begin()->second == 2" },
    { "localPair",
      "second",
      "'e'",
      "(2, 101 'e') { first = 2, second = 101 'e' }",
      "localPair.second == 'd'" },
    { "localTuple",
      "[1]",
      "5.5",
      R"((3, 5.5, "y") { [0] = 3, [1] = 5.5, [2] = "y" })",
      "std::get<1>(localTuple) == 4.5" },
    { "localOptional", "", "7", "7", "localOptional == 6" },
    { "localFirstVariant", "", "14", "14", "std::get<0>(localFirstVariant) == 13" },
    { "localExpected", "", "5", "5", "*localExpected == 4" },
    { "localUniquePointer", "", "23", "23", "*localUniquePointer == 22" },
    { "localStack", "[0]", "4", "size 1 { [0] = 4 }", "localStack.top() == 3" },
});

/// Elements that nobody may change: their containers found their places by them, or they may be gone.
constexpr auto Refused = std::to_array<std::pair<std::string_view, std::string_view>>({
    { "localSet", "[0]" },
    { "localMultiSet", "[0]" },
    { "localUnorderedSet", "[0]" },
    { "localPriorityQueue", "[0]" },
    { "localWeakPointer", "*" },
    { "localVector", "" },
});

} // namespace

TEST_CASE("LiveContainers.everyTypeHasItsRawView")
{
    auto live = LiveGuest { "containers-o0-v4" };
    live.breakAtLineWith(Source, "// stop: globals");
    live.breakAtLineWith(Source, "// stop: locals");
    // Of each type how many variables were seen, filled and empty, global and local.
    auto seen = std::map<std::string_view, int> {};
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frame = live.symbols().stack(physical).front();
        for (auto const& variable:
             variablesOf(live, physical, frame, { ScopeKind::Locals, ScopeKind::Statics }))
        {
            auto const type = variable.typeName();
            auto const view = std::ranges::find_if(
                RawViews, [&type](RawView const& each) { return type.starts_with(each.type); });
            // The library has constants of its own, and of other types.
            auto const name = variable.name();
            if (view == RawViews.end() || name.starts_with("std::"))
                continue;
            CAPTURE(name, type);
            ++seen[view->type];
            auto const raw = variable.raw();
            auto members = std::string {};
            for (auto const& member: raw.children(0, 100).values)
                members += (members.empty() ? "" : " ") + member.name();
            CHECK(members.starts_with(view->members));
            if (!members.empty())
                CHECK(raw.text() == "{…}");
            CHECK((variable.text() == raw.text()) == (view->type == "std::vector<bool>"));
            CHECK(raw.typeName() == type);
        }
        return debug::Resume {};
    };
    CHECK(live.run() == 63);
    for (auto const& view: RawViews)
    {
        CAPTURE(view.type);
        CHECK(seen[view.type] >= 2);
    }
}

TEST_CASE("LiveContainers.showWhatEveryLineOfTheLibraryLeaves")
{
    auto live = LiveGuest { "containers-o0-v4" };
    auto driver = StepDriver {};
    auto const marked = markedLines();
    for (auto const& [line, variable]: marked)
        live.breakAt(placesOf(live.symbols(), "/guest/containers.cpp", line).value());

    auto line = marked.end();
    auto memory = MemoryAbove {};
    auto functions = std::set<std::string> {};
    auto states = std::vector<Change> {};
    auto const look = [&](debug::PausedGuest& paused) {
        auto physical = PausedGuestStack { paused, live.module() };
        for (auto const& frame: driver.shown())
        {
            if (simpleName(frame.function) != "changing")
                continue;
            auto const locals = variablesOf(live, physical, frame, { ScopeKind::Locals });
            auto const container = std::ranges::find(locals, line->second, &Value::name);
            CHECK(container != locals.end());
            auto& own = states.back().states;
            if (auto now = shown(*container, 2); own.empty() || own.back() != now)
                own.push_back(std::move(now));
            else
                return;
        }
        // Whatever else is there can be read, too: the library's own variables and what they lead to. Once
        // for each of its functions that changes something is enough.
        if (!functions.insert(driver.shown().front().function).second)
            return;
        for (auto const& frame: driver.shown())
            for (auto const& value:
                 variablesOf(live, physical, frame, { ScopeKind::Arguments, ScopeKind::Locals }))
                checkHonest(value, 2);
    };
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto program = live.program(paused);
        if (auto resume = driver.stopped(program, paused.reason()))
            return *std::move(resume);
        auto isDone = false;
        auto resume = std::optional<debug::Resume> {};
        while (!resume.has_value() && !isDone)
        {
            auto const& frame = driver.shown().front();
            auto const isInChanging = simpleName(frame.function) == "changing";
            auto const here = isInChanging ? marked.find(frame.position->line) : marked.end();
            // Up to a line that changes nothing, or, from the last one, until the function returned.
            isDone = isInChanging ? here == marked.end()
                                  : std::ranges::none_of(driver.shown(), [](LogicalFrame const& each) {
                                        return simpleName(each.function) == "changing";
                                    });
            if (here != marked.end() && here != line)
            {
                line = here;
                states.push_back({ lineOf(frame), {} });
                auto physical = PausedGuestStack { paused, live.module() };
                memory.begin(paused, physical.guest(0));
                look(paused);
            }
            else if (!isDone && memory.hasChanged(paused))
                look(paused);
            resume = isDone ? debug::Resume {} : driver.step(debug::ResumeKind::StepIn);
        }
        return resume.value();
    };
    CHECK(live.run() == 63);
    CHECK_FALSE(driver.hasGivenUp());
    CHECK(functions.size() > 20);
    auto const expected = changes();
    REQUIRE(states.size() == expected.size());
    for (auto const& [index, change]: core::views::enumerate(expected))
    {
        CAPTURE(change.line);
        CHECK(states.at(static_cast<std::size_t>(index)).line == change.line);
        CHECK(states.at(static_cast<std::size_t>(index)).states == change.states);
    }
}

TEST_CASE("LiveContainers.changedElementsAreWhatTheGuestGoesOnWith")
{
    // `locals` compares its variables behind the stop, and run() returns the line that finds one changed.
    auto live = LiveGuest { "containers-o0-v4" };
    live.breakAtLineWith(Source, "// stop: locals");
    for (auto const& change: Writes)
    {
        CAPTURE(change.variable, change.path, change.text);
        live.onStopped = [&](debug::PausedGuest& paused) {
            auto physical = PausedGuestStack { paused, live.module() };
            auto const frame = live.symbols().stack(physical).front();
            auto const part = valueAt(live, physical, frame, change.variable, change.path);
            CHECK((part.has_value() && part->write(change.text).has_value()));
            auto const whole = valueAt(live, physical, frame, change.variable, "");
            CHECK((whole.has_value() && shown(*whole, 2) == change.then));
            return debug::Resume {};
        };
        CHECK(live.run() == -static_cast<int32_t>(lineWith(Source, change.comparedIn)));
    }
}

TEST_CASE("LiveContainers.elementsThatOthersDependOnStayAsTheyAre")
{
    auto live = LiveGuest { "containers-o0-v4" };
    live.breakAtLineWith(Source, "// stop: locals");
    live.onStopped = [&](debug::PausedGuest& paused) {
        auto physical = PausedGuestStack { paused, live.module() };
        auto const frame = live.symbols().stack(physical).front();
        for (auto const& [variable, path]: Refused)
        {
            CAPTURE(variable, path);
            auto const part = valueAt(live, physical, frame, variable, path);
            CHECK((part.has_value() && part->write("9").error().code == SymbolErrorCode::NotWritable));
        }
        return debug::Resume {};
    };
    CHECK(live.run() == 63);
}
