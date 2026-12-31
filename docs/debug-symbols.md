# Debugging a guest's source

With `isoline::symbols` a debugger shows a paused guest as the program its author wrote. A person can

- set a breakpoint on a line of a file, or on a function by its name;
- see the call stack with files and lines, calls that the compiler inlined among them;
- step by a line: into a call, over it, or out of a function;
- look at arguments, locals and static variables by their names: numbers, enumerators, texts, structures, pointers,
  and the containers of the C++ library by their elements;
- change a value, and let the guest go on with it.

It reads the debug information (DWARF 4 or 5) that a compiler such as clang puts into the module; of a module that has
none it shows [functions, locals and operands](#code-without-debug-information). The guest itself runs
under the debugger of `isoline::debug`, which [embedding.md](embedding.md#debugging-a-guest) describes: engine, stops,
threads. This page is about the source on top of it. It is a library for the authors of debuggers. To debug a program in
your editor, you need none of it: see [debugging.md](debugging.md), which describes `isoline debug`.

## A guest to debug

Compile it with debug information and without optimisation: `clang -g -O0`. Link with `--no-wasm-opt`: otherwise clang
runs a `wasm-opt` it finds on the `PATH`, which changes the code behind the debug information's back. Do not strip the
result.

This one counts what a shop's stock is worth. It is `examples/website/debug_source/inventory.cpp`, compiled with
wasi-sdk:

<!-- example: examples/website/debug_source/inventory.cpp#guest -->
```cpp
#include <map>
#include <string>

struct Item
{
    int count;
    double price;
};

using Stock = std::map<std::string, Item>;

static double worthOf(Stock const& stock)
{
    if (stock.empty())
        return 0;
    double worth = 0;
    for (auto const& [name, item]: stock)
        worth += item.count * item.price;
    return worth;
}

extern "C" __attribute__((export_name("run"))) int run()
{
    Stock stock { { "apples", { 3, 0.5 } }, { "pears", { 5, 0.25 } } };
    int plums = 4;
    stock["plums"] = Item { plums, 1.5 }; // the breakpoint
    double worth = worthOf(stock);
    return static_cast<int>(worth * 100);
}
```

## A small debugger

`examples/website/debug_source.cpp` is a whole one. It stops at the marked line, makes `plums` 6, steps over the line,
steps into `worthOf()` and lets the guest go. It writes `api`, `debug` and `symbols` for the namespaces in `isoline`.

**Open.** A `DwarfSymbols` is the source behind one module. Paths are matched by their ends, and a prefix maps the
directory the compiler saw to the one the files are in now. A rule tells how to show an `Item`, a type of the program's
own ([below](#rules-for-your-own-types)); the containers of the C++ library need none:

<!-- example: examples/website/debug_source.cpp#open -->
```cpp
auto const engine = api::Engine { api::EngineConfig { .debugCode = api::DebugCode::Emitted } };
auto const bytes = read("inventory.wasm");
auto const module = engine.load(std::as_bytes(std::span { bytes }));
if (!module)
    website::fail(api::describe(module.error()));
auto const map = debug::CodeMap::of(*module);
if (!map)
    website::fail("the module has no debug code");

// The compiler knew the source's directory as /guest. Here it is another one.
auto options = symbols::SymbolOptions {};
options.prefixes = { { .debugInformation = "/guest", .client = "debug_source" } };
// The containers of the C++ library are shown by their elements. This is a type of the program's own.
auto rules = symbols::FormatterRules::read(R"({ "version": 1, "rules": [
  { "type": "Item", "variants": [ { "summary": "{count} at {price}",
                                    "fields": { "members": [] } } ] } ] })");
if (!rules)
    website::fail(rules.error().message);
options.formatters.user = { *std::move(rules) };
auto const source = symbols::DwarfSymbols::create(*map, options);
if (!source)
    website::fail(symbols::describe(source.error()));
```

**Set breakpoints.** `placesOf()` takes lines of a file and `placesOfFunction()` a name. Either gives every place in the
code to stop at, since a template or an inlined function has its lines in several:

<!-- example: examples/website/debug_source.cpp#breakpoint -->
```cpp
auto const line = uint32_t { 31 }; // stock["plums"] = …
auto const places = (*source)->placesOf("debug_source/inventory.cpp", std::span { &line, 1 }).front();
if (!places)
    website::fail(symbols::describe(places.error()));
// The line really used: one without code is moved to the next that has some.
auto client = Client { { .module = *module, .source = **source }, places->position };
auto debugger = debug::Debugger { client };
// An inlined function, or a template, has its line in several places.
for (auto const& place: places->places)
    if (!debugger.setBreakpoint(*module, place.location))
        website::fail("the breakpoint was refused");
```

**Stop and step.** `PausedProgram` is the paused guest with the sources of its modules. `StepDriver` does what lies
between two stops that a person sees: it goes on through the code that sets up a function, through functions without a
source, and through a line that the compiler cut into parts. `stopped()` and `step()` give the answer for the debugger,
or nothing where the stop is one to show, with the frames in `shown()`:

<!-- example: examples/website/debug_source.cpp#client -->
```cpp
/// The debugger's client: it stands in for a person, who asks for a step in and then lets the guest go.
class Client final: public debug::IDebugHandler
{
  public:
    /// @param module The guest's module, and its source, which must outlive this.
    /// @param line The line the breakpoint is for.
    Client(symbols::ModuleSymbols module, symbols::SourcePosition line):
        _modules { std::move(module) }, _line { std::move(line) }
    {
    }

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        auto program = symbols::PausedProgram { guest, _modules };
        // Within a step the guest stops at places that are nothing to show. The driver knows how to go on.
        if (auto plan = _driver.stopped(program, guest.reason(), std::span { &_line, 1 }))
            return *std::move(plan);
        for (;;)
        {
            show(program);
            auto const next = _next < Steps.size() ? Steps.at(_next++) : debug::ResumeKind::Continue;
            if (auto plan = _driver.step(next))
                return *std::move(plan);
            // The step went into an inlined call that is about to begin, and nothing ran: show that.
        }
    }

  private:
    /// Shows where the guest stands, and the innermost frame's variables.
    void show(symbols::PausedProgram& program)
    {
        if (_driver.shown().empty())
            return; // At a trap there may be no frame left.
        for (auto const& frame: _driver.shown())
            std::println("{} at {}:{}",
                         frame.function,
                         frame.position ? frame.position->path : "?",
                         frame.position ? frame.position->line : 0);
        auto const& frame = _driver.shown().front();
        auto* const source = program.sourceOf(frame.physicalFrame);
        if (source == nullptr)
            return; // A function of a module without debug information.
        for (auto const& scope: source->scopes(frame))
        {
            // A program may have thousands of static variables: show them when somebody asks.
            if (scope.kind == symbols::ScopeKind::Statics)
                continue;
            std::println("  {}", scope.name);
            auto const page = source->variables(frame, scope, program.guest(frame.physicalFrame), 0, 100);
            for (auto const& variable: page.values)
            {
                print(variable, 4);
                // The first time, what a person types over a value.
                if (variable.name() != "plums" || std::exchange(_isChanged, true))
                    continue;
                if (auto const written = variable.write("6"); !written)
                    std::println("    not changed: {}", symbols::describe(written.error()));
                else
                    std::println("    plums is now {}", variable.text());
            }
        }
    }

    static constexpr auto Steps = std::array { debug::ResumeKind::StepOver, debug::ResumeKind::StepIn };

    std::array<symbols::ModuleSymbols, 1> _modules; ///< Each module of the program that has a source.
    symbols::SourcePosition _line;
    symbols::StepDriver _driver;
    std::size_t _next = 0;
    bool _isChanged = false;
};
```

**Show values.** A `Value` has a name, a type, a text and children, read when they are asked for. So a container with a
million elements costs what is shown of it:

<!-- example: examples/website/debug_source.cpp#value -->
```cpp
/// Prints a variable, and what is in it: the elements of a container, the members of a structure.
void print(symbols::Value const& value, std::size_t indent)
{
    std::println("{:{}}{} = {}", "", indent, value.name(), value.text());
    if (value.childCount() == 0)
        return;
    // A page of them: a container may have millions.
    auto const page = value.children(0, 10);
    for (auto const& child: page.values)
        print(child, indent + 2);
    // A list may be broken behind sound elements, and only the end of the page tells.
    auto const& end = symbols::WalkEndTable.at(static_cast<std::size_t>(page.end));
    auto const note = page.end == symbols::WalkEnd::PageFull ? std::string_view { "more" } : end.message;
    if (!note.empty())
        std::println("{:{}}({})", "", indent + 2, note);
}
```

The program prints:

<!-- example: examples/website/debug_source.expected.txt -->
```text
run at debug_source/inventory.cpp:31
  Locals
    stock = size 2
      ["apples"] = 3 at 0.5
      ["pears"] = 5 at 0.25
    plums = 4
    plums is now 6
    worth = not yet declared
run at debug_source/inventory.cpp:32
  Locals
    stock = size 3
      ["apples"] = 3 at 0.5
      ["pears"] = 5 at 0.25
      ["plums"] = 6 at 1.5
    plums = 6
    worth = 0
worthOf at debug_source/inventory.cpp:19
run at debug_source/inventory.cpp:32
  Arguments
    stock = size 3
      ["apples"] = 3 at 0.5
      ["pears"] = 5 at 0.25
      ["plums"] = 6 at 1.5
  Locals
    worth = not yet declared
run() = 1175
```

Some rules a client keeps:

- A `Value` reads the paused guest, so it ends with `onStop()`. Frames, scopes and places are plain data, and stay good
  as long as the source.
- A breakpoint whose condition does not hold is answered with `ResumeKind::Proceed`, without asking the driver: a step in
  progress then goes on.
- The driver always shows a stop that answers a `Debugger::requestPause()`, whatever its reason is.
  `PausedGuest::answersPauseRequest()` tells the client that it was one. A client that also pauses the guest for reasons
  of its own, such as to set a breakpoint, tells the driver of a person's pauses alone
  (`IPausedProgram::answersPauseRequest()`), or a step ends early. Its own `IPausedProgram` in front of a `PausedProgram`
  passes `depth()` on, too: the default makes the whole call stack at every stop of a step to count its frames.
- A step that comes to no line for 10,000 turns is given up (`StepLimits::turns`), and `hasGivenUp()` says so. A step out
  helps from there.
- One source, and one `StepDriver` for each thread of the guest, are used by one thread at a time. A `Value` uses its
  source: where two threads of the guest are stopped at once, their values are not shown side by side, but one after the
  other.
- Of a component's threads one stops, and the others wait. `PausedProgram` made with one of `PausedGuest::suspended()`
  shows such a thread's frames and variables, memory being as it is at the stop. They are read, and not written.

## What a value says

| Text | Meaning |
|---|---|
| `not available` | The compiler left the variable no place here, or none that is sure, as its local may have another value by now; or the function is still setting its variables up. |
| `not yet declared` | The program has not come to the declaration. |
| `outside of the memory`, `no memory` | The variable, or what a pointer leads to, is not in the guest's memory. |
| `damaged, or not constructed` | A container whose members cannot be right: it is broken, or its constructor has not run. Its children are its plain members. |
| `…` | Something is left out here, as the text would get too long; `{…}` is a structure. `children()` gives it. |

A list or a map can be broken behind elements that are sound. Then its text and those elements look as ever, and only the
end of the page that `children()` gives tells it:

| `Children::end` | Meaning |
|---|---|
| `Complete` | There are no more children. |
| `PageFull` | There may be more: ask for the children behind these. |
| `SizeReached`, `StepLimit`, `Cycle`, `OutsideMemory`, `Damaged`, `NotReadable` | The children end here for a reason that a person should see. `WalkEndTable` has a text for each, to show behind the last child. |

An answer that is not sure is not given: `not available` is better than a wrong value. What the compiler itself says
wrongly nobody can know; see [the limits](#limits).

`Value::write()` takes a text as `text()` gives it: a number, `true`, `'x'`, an enumerator or `null`. It refuses what the
type does not hold (`OutOfRange`) and what has no single place, such as a structure or the key of a map (`NotWritable`).
Nothing is changed then.

## Code without debug information

`WasmSymbols` (`isoline/symbols/WasmSymbols.hpp`) is a source for a module that has no DWARF. It is made of the module's
`debug::CodeMap` alone, `WasmSymbols { map }`, and shows the machine instead of a program's source:

| | What it gives |
|---|---|
| Functions | By the names of the module's name section, and `function12` for one without a name there. A breakpoint on a function takes such a name. |
| Files and lines | None: `placesOf()` answers `NoDebugInformation`. |
| Steps | Of one instruction, or out of the function. |
| Variables | `local0`, `operand0`, `global0` and so on, in the scopes `Locals`, `Operands` and `Globals`. |

A whole number is shown with a sign, a vector as one number of 128 bits, `0x…`, and a NaN with its bits behind it. A
reference is shown by its kind, `function` or `struct`, or as `null`; what it refers to is not opened. Locals and
globals that are numbers or vectors can be changed.

`PausedProgram` takes it like any other source, so a program may have modules with DWARF and without. A step in at a line
of C then passes the functions of a module without lines, and ends where they call code that has some, or on the next
line.

**Beside `DwarfSymbols`** it shows what optimised code has lost. Ask each source for its own `stack()`, and take the
frames of the same `LogicalFrame::physicalFrame`: a frame of one source means nothing to the other.

The operands of an instruction that trapped cannot be read. Their page is empty then and ends with `NotReadable`.

To show the instructions themselves, `text::InstructionPrinter` of `isoline::text` gives the text of each, and
`CodeMap::instructionAt()` the instruction at an offset. Give the printer `WriterOptions::maxTextBytes`, the most text of
one instruction, such as 4096: a `br_table` has as many labels as its module likes, and the default allows 1 GiB. Beyond
it the answer is `TextTooLarge`.

## Rules for your own types

A type of a program or a library is shown by its members, unless a rule says otherwise. Rules are data, never code: a
file of JSON, which `FormatterRules::read()` reads. `SymbolOptions::formatters` takes those of the person who debugs and
those of the embedder. They come before the built-in ones. Those are for the C++ library (libc++) of wasi-sdk 34:
strings, views, spans, arrays, all sequences, maps and sets, `pair`, `tuple`, `optional`, `variant`, `expected`, the smart
pointers and the adapters. And for the library of Rust, as rustc 1.99.1 lays it out: `String`, `&str`, `Box<str>`, slices,
`Vec`, `Rc`, `Arc`, `Cell` and `RefCell`. `FormatterRules::builtInText()` gives their file, which has an example of every kind. With
`BuiltInRules::Ignored` in the options they do not count: for another library whose types have the same names.

A rule names a type by a pattern, in which `*` stands for a template argument and `$1` for what the first `*` was. Its
first variant whose members exist and whose conditions hold is taken. `when` tells variants apart; `valid` is what must be
true of a sound value, or the value is shown as damaged. With `"language": "rust"`, or `"c"` for C and C++, a rule is for
types in that language alone. The pattern for a slice of Rust is `&[*]`, and for a text `&str`: they look like references,
but are structures. There are seven kinds of variants. In each example the comment
is the type:

**`items`**: elements that lie one behind the other. With `"text": "utf8"` they are the characters of a text.

<!-- example: examples/website/formatter_rules.cpp#items -->
```cpp
// template <typename T> struct Stack { T* data_; unsigned used_; unsigned room_; };
constexpr auto Items = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Stack<*>",
    "variants": [ { "valid": "used_ <= room_",
                    "items": { "data": "data_", "size": "used_" } } ] } ] })" };
```

Where the pointer has another type than the elements, `element` names theirs, such as `"$1"`: one of the template
arguments, or a type of the program. If nothing describes it, the rule does not fit. With `"capacity"`, how many there is
room for, a greater size is one of a damaged value. A `Vec` of Rust has a buffer of bytes and needs both: see its rule in
`FormatterRules::builtInText()`.

**`list`**: nodes that lead from one to the next, up to a null pointer.

<!-- example: examples/website/formatter_rules.cpp#list -->
```cpp
// template <typename T> struct Queue { struct Node { Node* next; T value; }; Node* head_; unsigned count_; };
constexpr auto List = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Queue<*>",
    "variants": [ { "list": { "first": "head_", "next": "next", "node": "app::Queue<$1>::Node",
                              "value": "value", "size": "count_" } } ] } ] })" };
```

**`tree`**: nodes with others to their left and right, shown in order. `key` and `mapped` name an element by its key.

<!-- example: examples/website/formatter_rules.cpp#tree -->
```cpp
// template <typename K, typename V> struct Index
// { struct Node { Node* less; Node* more; std::pair<K, V> entry; }; Node* top_; };
constexpr auto Tree = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Index<*, *>",
    "variants": [ { "tree": { "root": "top_", "left": "less", "right": "more", "node": "app::Index<$1, $2>::Node",
                              "value": "entry", "key": "first", "mapped": "second" } } ] } ] })" };
```

**`segments`**: elements in blocks of one length, behind a table of pointers, as a `std::deque` has them.

<!-- example: examples/website/formatter_rules.cpp#segments -->
```cpp
// template <typename T> struct Log { T** blocks_; unsigned start_; unsigned size_; }; // Blocks of 4096
// bytes.
constexpr auto Segments = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Log<*>",
    "variants": [ { "segments": { "blocks": "blocks_", "start": "start_", "size": "size_",
                                  "blockBytes": 4096, "blockLeast": 1 } } ] } ] })" };
```

**`fields`**: some members, with other names or without the unimportant ones. `summary` is the text of the value; it may
stand in the rule, too, for all variants without one.

<!-- example: examples/website/formatter_rules.cpp#fields -->
```cpp
// struct Span { int begin_; int end_; void* cache_; };
constexpr auto Fields = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Span",
    "variants": [ { "summary": "{begin_} to {end_}",
                    "fields": { "members": [ { "name": "begin", "path": "begin_" },
                                             { "name": "end", "path": "end_" } ] } } ] } ] })" };
```

**`choice`**: one of several things, or none.

<!-- example: examples/website/formatter_rules.cpp#choice -->
```cpp
// template <typename T> struct Maybe { bool has_; union { char none_; T value_; }; };
constexpr auto Choice = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Maybe<*>",
    "variants": [ { "when": "has_ == 0", "choice": { "text": "nothing" } },
                  { "choice": { "value": "value_" } } ] } ] })" };
```

**`adapter`**: a type that is shown as one of its members.

<!-- example: examples/website/formatter_rules.cpp#adapter -->
```cpp
// template <typename T> struct Locked { T value_; int lock_; };
constexpr auto Adapter = std::string_view { R"({ "version": 1, "rules": [
  { "type": "app::Locked<*>",
    "variants": [ { "adapter": { "member": "value_" } } ] } ] })" };
```

A mistake in a file is found when it is read, with its place:

<!-- example: examples/website/formatter_rules.cpp#mistake -->
```cpp
  auto const wrong = symbols::FormatterRules::read(R"({ "version": 1, "rules": [
{ "type": "app::Stack<*>",
  "variants": [ { "items": { "data": "data_", "length": "used_" } } ] } ] })");
  if (!wrong)
      std::println(
          "line {}, column {}: {}", wrong.error().line, wrong.error().column, wrong.error().message);
```

It prints:

<!-- example: examples/website/formatter_rules.expected.txt -->
```text
items: 1 rule
list: 1 rule
tree: 1 rule
segments: 1 rule
fields: 1 rule
choice: 1 rule
adapter: 1 rule
line 3, column 49: unknown key `length` in `items`: expected one of `data`, `array`, `size`, `end`, `text`, `textEnd`, `element`, `capacity`
```

Where a rule is right as JSON but does not fit the type, the value is shown by its members, and `Value::explanation()`
says what became of each variant. `isoline/symbols/FormatterRules.hpp` describes the whole format.

## Limits

**Optimised code**

- **Values can be wrong.** At `-O1` and above clang describes some variables by a place that already holds something
  else, and in a loop some by the value of a neighbouring turn. No debugger can tell. Debug at `-O0` to be sure.
- **LLVM uses one WebAssembly local for several values**, one after the other, in every language, and its debug
  information goes on to name the first one. A variable whose local was written since is `not available`; of a structure
  or an array in pieces only the pieces are for which that holds. `Value::explanation()` tells two cases apart: "it was
  overwritten" where the debug information goes on for the sake of the value that was written, and "it may have been
  overwritten" everywhere else.
- **That holds for the address of a function's stack frame, too.** Where the rest of a function needs it no more, as in a
  branch that ends in `abort()`, clang computes other values in its local. All variables on the stack are `not available`
  there, with that reason. Elsewhere in the function they are shown, and at `-O0` always.
- **Some values are hidden though they are right**, as nobody can tell. A write on another branch counts, too. So does
  one of the variable's own next value: of `return fib2(n - 2) + fib2(n - 1);` in a function `fib2(n)` clang makes a loop
  of the second call, and writes `n - 1` into the local that has `n`. From there on `n` is `not available`, though the
  local has what `n` is by then. The same holds for every compiler that assigns to a variable in the local that it
  keeps it in.
- **How much is lost** depends on the program: some values in ordinary code, and many in cryptographic code, which
  computes with many numbers at once and unrolls its loops.
- Of a function with so many writes that `SymbolOptions::memoryBudget` does not hold them, no variable in a local is
  available, and the explanation says that.
- Variables that the optimiser keeps on WebAssembly's operand stack are `not available`.
- Steps follow the compiler's line table, which may go back and forth between lines.
- A step over or out that comes back from the function it began in ends at a statement of the code that called it. It
  passes what the optimiser put behind the call of other inlined calls. In a loop that it unrolled, that may be the next
  turn of an inlined function: breakpoints on its lines and steps in still stop there.
- A breakpoint can stop on a line that did not run: at `-Os` the compiler gives some of the code behind a loop to a line
  in it.

**At any level**

- On the line that declares it a variable shows what its memory held before.
- A value changed at a breakpoint may not reach that same line: clang counts some of the instructions that load
  a line's variables for the line before. It holds from the next line on.
- **A container in the middle of a change can look sound and be wrong.** While the guest is inside `push_back()`,
  `insert()` or `erase()`, its size may not fit its elements yet: a `push_back()` shows size 0 on the way. A container that
  was destroyed may go on showing its elements for a while. Look at containers from outside of the library's
  functions.
- A `std::vector<bool>` is shown by its members. The target of a `std::weak_ptr` may be gone, and its text says so.

**Names in a condition or an expression**

- A name means what it means in the source where the frame stands. Where the debug information leaves a doubt, the answer
  says so and why, such as for an enumerator of a function: clang does not tell in which block its enumeration is.
- **What clang does not write down cannot be missed**, and a global of the same name is found in its place, without a word:
  what `using enum E;` and `using E::Off;` bring; the statics of a class in a friend that is defined within the class; and
  constants and enumerations that the source file does not use. Write the whole name there, `E::Off` or `Class::count`.
- **A class that is described in another file.** Clang describes a class with virtual functions only in the file that has its
  first one that is not inline, and a class with constructors only where one is defined or used. Its members are found there,
  for names and for values. A class stays an `incomplete type`, and names in its methods uncertain:
  - where no file describes it;
  - where files describe different types of its name, or types of it with parts that differ (the text says so). What such a
    class leads to is asked for in the same way: a pointer in it leads to an `incomplete type` where files describe
    different types of the name that it leads to, though one of them is in the file that describes the class;
  - where a template argument is a type of one file or one function, or may be one: the file that only declares
    `Box<Shared>` must have `Shared` itself, at least declared, else the text says why not. `Box<int>` is no doubt, nor is
    `Box<Vec<int>>`, but `Box<Vec<Shared>>` is where only its name tells what it is made of, and so is an instance for the
    address of an object;
  - for an instance of a template, with `-gsimple-template-names`;
  - where too much would have to be read. A page of values may read 16 MiB of other files for its types, and what a look-up
    reads of them counts for its `lookupBudget`. The text says so, and the next question looks for it again. One type may
    read 4 MiB, so that the others get their turn; one that needs more is not found, and has a text of its own. Making
    the indexes of the first 16 files that a page or a look-up asks for does not count, nor does the one of all files.
    That of a further file counts, and a type that is not found for it is looked for again by the next question.
    A static member of an instance of a template is one of the dearer names: each type among the arguments is looked for
    in the file that defines the member. If that has many megabytes of debug information, the look-up may spend its
    budget there, and is uncertain then.
    What a pointer leads to is looked for when somebody opens it, not for the text of the pointer.

  `-fstandalone-debug` describes all classes everywhere.
- **A type of a function that hides a global one of its name** is taken for the global one if it is an argument of a template
  that its file only declares: clang writes `Box<Local>` for both, and nothing of the `Local` in the function. The members
  that another file gives its own `Box<Local>` are shown then.
- **A static member** is looked for among the members only in the file that describes the class, and is `not available`
  there if another one defines it. Its name in a watch, as `Shape::count`, may tell more: that is looked for in all files.
  Of an instance of a template another file may have one that is made of its own type of the name. The linkage name of
  the definition tells them apart, `_ZN4CellIZ5localvE6SharedE5countE` for a `Shared` in a function; without one,
  the file that defines the member must have the types of the arguments, as above; with one that has a `Z` in it, it must
  describe the instance, too. Where a doubt is left, the member is `not available`, and the answer is uncertain and says
  why. If another file defines the member, that is always so for an instance for the address of an object, and for
  every instance with `-gsimple-template-names`.
- **In C a tag is of one file.** Where a file only declares `struct state`, and the only `struct state` that is described is an
  unrelated one of another file, that one's members are shown: nothing tells the two apart.

**What is not read**

- Debug information in another file. `DwarfSymbols::create()` answers `ExternalDebugInformation` with the name that the
  module gives; a client that has the file passes its sections to `createFrom()`.
- Programs compiled with `-gsimple-template-names` have types without template arguments, so no rule applies to their
  containers.
- The built-in rules are for libc++ of wasi-sdk 34 and for the library of Rust that comes with rustc 1.99.1. With another
  library a container is shown by its members.
- DWARF 2 and 3, `.debug_types`, `.debug_frame`, `.debug_names` and `.debug_aranges`, compressed sections, and object
  files before they are linked.
- Lines of a function whose code another tool rewrote, so that its rows do not fit any more.

**Languages**

- C and C++ are tested with real guests.
- Rust was tried with real guests, but no test has one. Breakpoints, call stacks, steps, numbers, structures and pointers
  work. An enum whose variants have fields, `Option` and `Result` among them, shows the variant that the value has: `None`,
  `Some(6)`, or `Square {…}` where the fields have names. Its children are the fields, and only these are found by name; the
  variant is one, too (`shape.Square.side`). A text has 8 fields at most. Variants that cannot exist, as one that holds an
  `Infallible`, do not count, so `Result<i32, Infallible>` shows `Ok(12)`. Where it is not certain which variant it is, the
  value is `not available` with the reason. The future of an `async fn` is such an enum, too: `Suspend0 {…}`. `()` shows
  `()`.
- The built-in rules show Rust's `String`, `&str` and `Box<str>` as their text, `Vec`, `&[T]` and `Box<[T]>` as their size and
  elements, and `Rc`, `Arc`, `Cell` and `RefCell` as the value in them, also within an enum: `Some("x")`, `Ok(size 3)`. The
  names of members in Rust's library may change with any rustc. The rules know those of 1.99.1; from another library with
  other names these types show their inner members. So do `Rc<str>` and `Arc<[T]>`, `Weak`, `HashMap`, `VecDeque`, `BTreeMap`
  and raw pointers to slices, `*const [T]`, which rustc sometimes gives to a `&[T]` in optimised code.
- Other languages are read as far as their compilers describe them in the same way.
- Names and values of all of them are written as C++ writes them, but a pointer type of Rust that has a name keeps it, as
  most do: `&i32`, `*const i32`. An array of three of them is `&i32[3]`. rustc does not name the pointers within `&str`,
  slices and `&dyn` references, which are `u8*` and the like.

**Damaged or hostile debug information** is safe to open. What cannot be read is left out, and everything is bounded.
`SymbolOptions` has the bounds:

| Option | Default | What it bounds |
|---|---|---|
| `memoryBudget` | 64 MiB | what a source keeps beside the sections |
| `readBudget` | 256 MiB | what one question may read |
| `lookupBudget` | 8 MiB | what may be decoded to find one name, as one in a condition, types of other files included; behind that the answer is uncertain, and says so; the indexes of names, which are made once, do not count |
| `nameBudget` | 1 GiB | what is read, once, to find functions, globals and types of all files by name |
| `locationBudget` | 64 MiB | the location lists that the variables of one stop may read |
| `limits` | see `isoline/dwarf/Limits.hpp` | units, nesting, files, ranges and steps in the debug information |

Past them an answer is `TooLarge`, or says in `detail` what may be missing.

## What it costs

Nothing is read before it is asked for. Measured for a program of 1.5 MB with every container of the C++ library
(`tests/debug-guests/containers.cpp`), a release build on x86-64, in millions of instructions:

| Question | Instructions | Memory kept after it |
|---|---|---|
| Load the module with debug code | 147 | 6.7 MiB |
| Open the debug information | 0.005 | 10 KiB |
| Places of a line, the first one of a file | 13 | 403 KiB |
| Places of another line | 3 | - |
| Call stack at the first stop in a unit | 89 | 132 KiB |
| All 108 values of a function with some 55 containers | 75 | 62 KiB |
| The same again | 48 | - |
| A stop at the end of a step | 0.08 | - |
| Find a function by its name, the first time | 90 | 24 KiB |
| Another one | 0.2 | 1 KiB |

At most 1 MiB was used on the way. A program that is not debugged pays nothing: the library is one of its own,
`isoline::symbols`, and an embedder that does not link it has none of it.

## The libraries

| CMake target | Headers | What it is |
|---|---|---|
| `isoline::symbols` | `isoline/symbols/` | this page. `ISymbolSource` is the interface a client uses, and `DwarfSymbols` implements it; `WasmSymbols` does for code without debug information. |
| `isoline::dwarf` | `isoline/dwarf/` | a reader of DWARF without any knowledge of a debugger: units, entries, line tables, ranges, location expressions. It links nothing of Isoline. To read on several threads, open one `DebugInfo` for each. |
| `isoline::json` | `isoline/json/` | JSON values, in which the rules are read. |

`find_package(isoline COMPONENTS symbols)` brings all three. A source for another language, or another format than DWARF,
implements `ISymbolSource`; `StepDriver` and `PausedProgram` work with it as they are.
