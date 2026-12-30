# Debugging a program

`isoline debug` lets you debug a WebAssembly program in your editor. You set breakpoints on the lines of your C or C++
source, step through them, and read and change variables, as with a native program.

The editor starts `isoline debug` itself and talks to it over the
[Debug Adapter Protocol](https://microsoft.github.io/debug-adapter-protocol/). You do not run it in a terminal.

It takes a core module or a `wasm32-wasip3` command component, and runs it on the interpreter. To build a debugger of
your own instead, see [debug-symbols.md](debug-symbols.md).

What was tried for this page, and what was not, is said where it matters. The values shown are from real sessions,
with programs compiled with wasi-sdk 34.

## Start in five minutes

**1. A program.** [`examples/debug/main.cpp`](../examples/debug/main.cpp) counts the words of a text:

<!-- debug-example-program:begin -->
```cpp
// SPDX-License-Identifier: Apache-2.0
//
// A program to debug with `isoline debug` (README.md). Set a breakpoint in tally(), look at `word` and `counts`,
// and step: `counts` grows by a word at a time.
#include <cstdio>
#include <map>
#include <string>
#include <string_view>

/// Counts the words of a text, which blanks separate.
static std::map<std::string, int> tally(std::string_view text)
{
    auto counts = std::map<std::string, int> {};
    while (!text.empty())
    {
        auto const end = text.find(' ');
        auto const word = text.substr(0, end);
        if (!word.empty())
            ++counts[std::string { word }];
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    }
    return counts;
}

int main(int argc, char** argv)
{
    auto const* const text = argc > 1 ? argv[1] : "one two three two three three";
    for (auto const& [word, count]: tally(text))
        std::printf("%s: %d\n", word.c_str(), count);
    return 0;
}
```
<!-- debug-example-program:end -->

**2. Build it with debug information,** in `examples/debug/`:

```sh
"$WASI_SDK_PATH/bin/clang++" --target=wasm32-wasip3 -g -O0 --no-wasm-opt -fno-exceptions main.cpp -o program.wasm
isoline run program.wasm      # prints: one: 1, three: 3, two: 2, a line each
```

- `-g` writes the debug information.
- `-O0` keeps your program as you wrote it. See [Limits](#limits) for what optimisation costs.
- `--no-wasm-opt` stops clang from running a `wasm-opt` it finds on your `PATH`, which would change the code behind the
  debug information's back. It is a flag of clang itself: do not write `-Wl,--no-wasm-opt`.
- `-fno-exceptions`: without it this program does not link with wasi-sdk 34.

**3. Tell your editor.** For Neovim with [nvim-dap](https://github.com/mfussenegger/nvim-dap) this is
[`examples/debug/nvim.lua`](../examples/debug/nvim.lua):

<!-- debug-example-nvim:begin -->
```lua
local dap = require("dap")

dap.adapters.isoline = {
  type = "executable",
  command = "isoline",
  args = { "debug" },
  -- `launch` is answered once the program is loaded and configured; a large one takes longer than the 4 s that
  -- nvim-dap waits before it warns.
  options = { initialize_timeout_sec = 30 },
}

dap.configurations.cpp = {
  {
    type = "isoline",
    request = "launch",
    name = "isoline",
    program = "${workspaceFolder}/program.wasm",
  },
}
```
<!-- debug-example-nvim:end -->

Other editors are [below](#editors).

**4. Set a breakpoint** on line 19 of the file, `++counts[std::string { word }];`, and start. In Neovim, started in
`examples/debug/`, that is `:luafile nvim.lua`, `:DapToggleBreakpoint` on the line, then `:DapContinue`. The program
stops there.
The call stack is `tally` at line 19, `main` at line 28, then the C library. The variables are:

| Scope | Name | Value | Type |
| --- | --- | --- | --- |
| Arguments | `text` | `"one two three two three three"` | `std::string_view` |
| Locals | `end` | `3` | `std::basic_string_view<char>::size_type const` |
| Locals | `word` | `"one"` | `std::basic_string_view<char> const` |
| Locals | `counts` | `size 0` | `std::map<std::basic_string<...>, int>` |
| Statics | `std::piecewise_construct` (of the C++ library) | `{}` | `std::piecewise_construct_t const` |

Continue. At the next stop `word` is `"two"`, `counts` is `size 1`, and opening it shows `["one"]` = `1`.

## Breakpoints

**On a line.** Set it in the editor. Where a line has no code of its own, the breakpoint moves to the next line that has
some, and the editor shows where. A line past the end of the code is refused: `there is no code at this line or below it`.

**On a function,** by its name: `tally`, `Point::length`, `geometry::weighted`. A name that no code has is refused:

```text
no function `nope` has code: there is none of that name, or the compiler left nothing of it; set a breakpoint on a line that calls it instead
```

The second case is a function that the compiler inlined everywhere.

**At traps and throws.** Two filters, "Traps" (on by default) and "Thrown exceptions" (off). A trap stops the program
with its frames still there. A throw stops where it happens, whether it is caught later or not.

A program that runs `__builtin_trap()` stops with the reason `unreachable`, at the line that trapped.

**With a condition, a hit count or a log message.**

| Setting | What it does | Example |
| --- | --- | --- |
| Condition | Stops only where the [expression](#expressions) is true. If it cannot be decided, the program stops and says why. | `word == "two"` |
| Hit count | Stops by the number of hits: `N` or `>= N` (from the Nth hit on), `> N`, `== N` (the Nth alone), `< N`, `<= N` or `% N` (every Nth). Only hits where the condition holds are counted, for each breakpoint over all threads together, as in gdb and LLDB. | `% 10` |
| Log message | Writes text to the console and never stops. An expression stands in braces; `\{` is a brace. With more than one thread it names the thread. | `word is {word}` |

A condition that cannot be read is refused when you set the breakpoint:

```text
the condition cannot be read: column 8: a value is missing here: behind `==`
```

A condition that cannot be decided stops the program, so that you do not miss what you were looking for. With the
condition `total > 1` on line 19, where there is no `total`, every hit stops with this text, and the console says it once:

```text
breakpoint 1 stops here: whether `total > 1` holds is not known: column 1: no such name was found
```

A condition is judged at every hit, also at those that do not stop. That costs about 45 µs each time
where the condition names a local variable ([#513](https://github.com/contour-terminal/isoline/issues/513)), so such a
condition in a loop of a million turns takes three quarters of a minute. One on a global variable costs several times as
much, and any costs more the deeper the call stack is.

A log point never stops. The log message `word is {word}, {end} long` on that line writes to the console:

```text
word is "one", 3 long
word is "two", 3 long
word is "three", 5 long
```

A log point whose condition cannot be decided writes nothing and counts no hit; the console says why, once:

```text
breakpoint 1 logs nothing here: whether `total > 1` holds is not known: column 1: no such name was found
```

## Steps

Step over, step in and step out work by source lines, also over calls that the compiler inlined, which show as frames
of their own. In the disassembly view a step is one instruction.

**Pause** stops a running program. A program that is waiting, for example in `sleep()`, stops as
`main (waits for an event)`. Its newest frame is `[waits for an event]`, and below that are the program's own frames with
their lines. Their variables cannot be read then, and you can only continue or terminate the program.

## Variables and formatters

The scopes are those of the source (arguments, locals, statics) and three `WebAssembly` scopes (locals, operands,
globals), which show the machine. They help where optimised code has lost a variable.

In a watch, in the console, in a condition and in a log message you can also type the machine's names, such as `local0` and `global0`, to see their
values. Where the source has debug information they answer only if it surely has no variable of that name.

You can change a number, `true`, `'x'`, an enumerator or a pointer's `null` in the variables view. A structure as a
whole cannot be changed: the editor shows
`the value cannot be changed: its text is not that of one value`.

Large containers come in pages of 100. The C++ library's strings, containers and smart pointers show their elements by
built-in rules, and so do strings, vectors and slices of [Rust](#rust). You can write rules for your own types, in JSON; see
[Rules for your own types](debug-symbols.md#rules-for-your-own-types). For a
`struct Item { std::string name; int count; double price; };` this rule shows an item as `3 x "apples"`:

```json
{ "version": 1, "rules": [
  { "type": "Item", "variants": [ { "summary": "{count} x {name}", "adapter": { "member": "count" } } ] } ] }
```

Name the file in the launch: `"formatters": ["rules.json"]`. A mistake in a file is told on the console with its place,
and that file is left out:

```text
bad.json:1:28: a rule needs the key `variants`. No rule of this file is used
```

## Watches and the console

A watch and a hover take an [expression](#expressions). So does the console. At the second stop:

```text
> word
"two"
> end == std::string_view::npos
false
> word == "two"
true
> word.size()
column 1: calls are not supported
```

The console has three commands of its own:

| Command | What it does |
| --- | --- |
| `:explain EXPR` | Says which rule shows the value, and why the others do not. |
| `:raw EXPR` | Shows the value as the language has it, without a rule. |
| `:help` | Lists the commands. |

```text
> :explain word
the type `std::basic_string_view<char, std::char_traits<char>>` has a rule: line 51 of the built-in rules
variant in line 53: it fits and is shown
```

## Expressions

An expression reads the program; it never runs any of it.

| You can write | Example |
| --- | --- |
| Names, `::` paths, members with `.` or `->`, `*p`, indexes | `shop.items[2].name`, `argv[1]` |
| Numbers, `true`, `false`, `null`, `'x'`, `"text"` | `0x1F`, `count == 3` |
| `\|\|` `&&` `==` `!=` `<` `<=` `>` `>=` `\|` `^` `&` `<<` `>>` `+` `-` `*` `/` `%` `!` `~` | `flags & 4` in parentheses beside a comparison |

Not supported: calls (also `stock.size()`), assignments, casts, `sizeof`, `?:`, the address-of `&`, template arguments.
An error says what is not supported and at which column: `column 1: calls are not supported`. To change a value, use
the variables view.

Some things follow the language of the frame:

- **C and C++:** integers have C's widths and conversions. `size == -1` and `x + 1 == 0` mean what they mean in your
  program. Unsigned results wrap; a signed overflow is an error.
- **Rust:** a literal without a suffix takes the type of the other side. Operands of two types are refused, and a result
  that does not fit is an error.
- **A comparison beside `&`, `^` or `|`** needs parentheses in every language, because C and Rust read it differently.
- `m[2]` of a `std::map` is the value of the key 2, not its third element.

One expression looks at no more than 100,000 values for all its names together, and at 10,000 for each. That is far
more than most need, but a key at the far end of a large map may be behind it. The error then says that not all was
looked at, and a condition stops the program, as whether it holds is not known.

## Components and threads

A `wasm32-wasip3` program is a component. The editor's module list shows its own code and two small modules that the SDK
adds, named `component glue`.

A program of the wasi-sdk has one thread. A component may start more, and both `isoline run` and `isoline debug` take
such components; `isoline serve` does not.

The editor lists every thread: the first is `main`, the others have names such as `threaded, thread 3`, and a thread
that is waiting says so while the program is stopped, and what for. Breakpoints, conditions, hit counts and log points work in each. Hits count over all
threads together, and a log message begins with the name of its thread where there are several. Steps are those of the
thread that stopped.

> Not run: no program of the wasi-sdk starts a second thread.

Between two components there is a `[host]` frame. Values are shown as each module has them.

## Programs without debug information

You can still debug a program built without `-g`. There are no files and lines. Functions have the names of the
module's name section, so a function breakpoint takes the full name as that section has it, with the argument types, such
as `worthOf(std::__2::vector<Item, std::__2::allocator<Item>> const&)`. The variables are `local0`, `operand0`, `global0`
and so on, and a step is one instruction. Use the editor's disassembly view.

## Rust

Rust programs are read as far as their compiler describes them like C++. This was tried by hand, not tested, and not
for this page. Breakpoints, call stacks, steps, numbers, structures and pointers worked. Enums with data, `Option` and
`Result` among them, showed their variant and its fields, `Some(6)`, and `some.0` in a watch was the `6`. `String` and `Vec`
showed their text and their elements, `Some("x")` within an `Option`. `HashMap` and other types without a rule show their
inner members. See [Languages](debug-symbols.md#limits).

## Editors

Every editor needs the same two things: how to start the server (`isoline debug`), and a launch with the key `program`.

### Neovim

Tried: nvim-dap on Neovim 0.12.6, with [`nvim.lua`](../examples/debug/nvim.lua), stopped at line 19 and evaluated
`word`. nvim-dap warns if `launch` is not answered within 4 seconds, and the answer comes only after the program is
loaded, so the file raises `initialize_timeout_sec`.

### Visual Studio Code

Not tried. VS Code starts a debug server only through an extension. The repository has a small one in
[`editors/vscode/`](../editors/vscode); it is not published. To use it, link that folder to
`~/.vscode/extensions/isoline-debug` (`ln -s "$PWD/editors/vscode" ~/.vscode/extensions/isoline-debug`) and restart VS
Code. Set `isoline.path` if `isoline` is not on your `PATH`. Then, as
[`launch.json`](../examples/debug/launch.json) has it, in `.vscode/launch.json`:

<!-- debug-example-vscode:begin -->
```json
{
    // VS Code: as .vscode/launch.json, with the extension of editors/vscode installed.
    "version": "0.2.0",
    "configurations": [
        {
            "type": "isoline",
            "request": "launch",
            "name": "isoline",
            "program": "${workspaceFolder}/program.wasm"
        }
    ]
}
```
<!-- debug-example-vscode:end -->

### Helix

Not tried. This is [`languages.toml`](../examples/debug/languages.toml), as `.helix/languages.toml`; then
`:debug-start program program.wasm`:

<!-- debug-example-helix:begin -->
```toml
[[language]]
name = "cpp"

[language.debugger]
name = "isoline"
transport = "stdio"
command = "isoline"
args = ["debug"]

[[language.debugger.templates]]
name = "program"
request = "launch"
completion = [{ name = "program", completion = "filename" }]
args = { program = "{0}" }
```
<!-- debug-example-helix:end -->

Helix adds `cwd`, the editor's directory, to each launch. That is what this key means here too.

### Emacs (dape)

Not tried. Load [`dape.el`](../examples/debug/dape.el), then `M-x dape` and `isoline`.

### Zed

Not tried. Zed adds debug adapters through extensions; there is none for Isoline.

## Launch keys

The keys of a launch. Keys that your editor adds itself (`type`, `request`, `name`, and any that begins with `__`) are
ignored. Any other unknown key is named on the console, so a typo does not go unseen. A relative path is one from `cwd`.

<!-- launch-keys:begin -->
| Key | Value | Without it | What it means | Example |
| --- | --- | --- | --- | --- |
| `program` | string | required | The module (`.wasm`, `.wat`) or component to debug. | `"program": "shop.wasm"` |
| `stopOnEntry` | true or false | `false` | Stops at the first instruction. To stop in `main`, set a breakpoint on it instead. | `"stopOnEntry": true` |
| `noDebug` | true or false | `false` | Runs the program without stopping it anywhere. | `"noDebug": true` |
| `builtInFormatters` | true or false | `true` | Whether the built-in rules for the types of the C++ library and of Rust's are used. | `"builtInFormatters": false` |
| `cwd` | string | the server's directory | A directory of the host: the launch's relative paths are taken from it. | `"cwd": "/home/me/shop"` |
| `args` | array of strings | none | A component's arguments. | `"args": ["--verbose", "apples"]` |
| `invokeArgs` | array of strings | none | The arguments of the export a core module is run by. | `"invokeArgs": ["2", "3"]` |
| `stdin` | string | empty: the input is at its end | The file a component reads as its standard input. | `"stdin": "input.txt"` |
| `stdout` | string | the editor's console | The file the standard output is written to. | `"stdout": "output.txt"` |
| `stderr` | string | the editor's console | The file a component's standard error is written to. | `"stderr": "errors.txt"` |
| `formatters` | array of strings | none | Files of rules that say how values of your types are shown. | `"formatters": ["rules.json"]` |
| `symbolFiles` | array of strings | none | Files with the debug information that a module names but does not hold. | `"symbolFiles": ["shop.debug.wasm"]` |
| `sourceMap` | object, or array of pairs | none | Where a directory that the debug information names is on your machine. | `"sourceMap": { "/build": "/home/me/shop" }` |
| `dispatch` | string | the build's default | How the interpreter runs the code. It changes only the speed. | `"dispatch": "switch"` |
| `maxSteps` | number | no limit | The most steps the program may run before it is stopped. | `"maxSteps": 1000000000` |
| `maxCompileBytes` | number | `268435456` | The most memory that loading one module may take. Raise it for a very large program. | `"maxCompileBytes": 536870912` |
| `features` | string | `all` | The proposals the program may use: `all` or `wasm3`. | `"features": "wasm3"` |
| `invoke` | string | `_start` | The export of a core module to call. | `"invoke": "add"` |
| `dir` | array of strings or objects | none | Grants a component a directory, read and write. A string is HOST[::GUEST]; an object has `host` and `guest`, and can say any path. | `"dir": ["data::/data", { "host": "out", "guest": "/out" }]` |
| `readOnlyDir` | array of strings or objects | none | As `dir`, but the component may only read. | `"readOnlyDir": [{ "host": "assets", "guest": "/assets" }]` |
| `env` | object | none | A component's environment variables. A value of `null` passes the server's own value. | `"env": { "LANG": null, "MODE": "test" }` |
| `guestCwd` | string | none | A component's initial working directory, by its guest path. | `"guestCwd": "/data"` |
| `wasiCallLog` | string | none | A file that gets one line for each WASI function the component reached. | `"wasiCallLog": "calls.log"` |
| `allowConnect` | array of strings | none | Where a component may connect to: ADDRESS[/PREFIX]:PORT[-PORT], `*` for any. TCP, UDP and HTTP. | `"allowConnect": ["127.0.0.1:5432"]` |
| `allowBind` | array of strings | none | Where a component may bind a socket: ADDRESS[/PREFIX]:PORT[-PORT]. | `"allowBind": ["127.0.0.1:8080"]` |
| `allowListen` | array of strings | none | Where a component may listen: ADDRESS[/PREFIX]:PORT[-PORT]. | `"allowListen": ["127.0.0.1:8080"]` |
| `allowLookup` | array of strings | none | The names a component may look up: NAME, *.SUFFIX or `*`. | `"allowLookup": ["*.example.com"]` |
| `inheritNetwork` | true or false | `false` | Lets a component connect, bind, listen and look up anything that the server could. | `"inheritNetwork": true` |
| `tlsTrust` | string | `system` | What a component's TLS connections trust: `system`, or the certificates of a PEM file. Never nothing. | `"tlsTrust": "system"` |
<!-- launch-keys:end -->

A component gets nothing it is not given: no directory, no variable, no network. The keys `dir` to `tlsTrust` are those
of [`isoline run`](cli.md); a core module reaches none of them. For example:

```json
{
    "program": "trap.wasm",
    "args": ["a", "b"],
    "env": { "WHO": "me" },
    "readOnlyDir": [{ "host": "data", "guest": "/data" }],
    "stdin": "in.txt"
}
```

The program's standard output and error go to the editor's console unless `stdout` or `stderr` name a file. Its input
is empty unless `stdin` names a file: a pipe or a terminal is refused. A launch that would
write (`stdout`, `stderr`, `wasiCallLog`) over a file it reads, such as the program itself, or into the server's own
log (`--log`) is refused, and so is a `wasiCallLog` that is the file of `stdout` or `stderr`; those two may share one. A core module's exported function can be run
with `invoke` and `invokeArgs`; its result is printed to the console. A module without `_start` that exports
`_initialize` (a WASI reactor) has that called once before, so a breakpoint in the constructor of a global stops there.

## Limits

**Optimised code.**

- Debug at `-O0`. At `-O1` and above some variables show as `not available`, because the compiler left them no place.
  Some can still show a wrong value, and no debugger can tell; see [the limits of the reader](debug-symbols.md#limits).
- A variable whose place was overwritten is `not available`: the compiler keeps several variables in one place, one
  after the other. `:explain` then says "it was overwritten" or "it may have been overwritten". Some values are hidden
  this way although they are right, as nobody can tell.
- A function that was inlined everywhere cannot take a function breakpoint: set a breakpoint on a line instead. A line
  breakpoint
  may move further on than you expect, also into the function that the code was inlined into.
- On the line that declares it, a variable shows what its memory held before.

**What cannot be changed.** Structures as a whole, keys of a map, and values without one place.

**No attach, no socket.** The editor starts the server. `attach` is refused. To restart, the editor starts it again.

**The server never calls your program.** No expression runs a function, so no getter and no `size()`.

**Threads.** At a stop of another thread, a thread that is waiting shows its stack and its variables, which can be read
but not changed. While all threads wait, the stacks alone are shown. Only the thread that stopped can step.

**Machine names.** In a program built without `-g` whose libraries have debug information, as with the wasi-sdk's, a
watch, a condition or a log message may not find `local0` and the like; the variables view still shows them.

**Rust.** `HashMap`, `VecDeque`, `BTreeMap`, `Rc<str>` and `Rc<[T]>` show their inner members, not their text or
elements.

**Exit codes.** A code other than 0 that `main` returns arrives as 1; `exit()` arrives with its own code. A trap arrives
as 134. A program that you end with the editor's stop button arrives as 1, wherever it
was; one that had already trapped still arrives as 134.

**What an editor shows late.** A pause during a wait inside an atomic operation takes effect only when the program goes
on; the console says so after a second.

**Output that nobody takes.** Where the editor reads no more, the end of the program's output is waited for some five
seconds after the program ended. If it was not taken by then it may be missing, and the console says so.

**Not there:** data breakpoints, stepping back, changing the next statement, restarting a frame, casts in expressions,
and a stack that goes across components.

What is planned is listed under [issue #17](https://github.com/contour-terminal/isoline/issues/17).
