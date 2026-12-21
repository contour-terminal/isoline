# Engines

This page says which engines run a guest, how to pick one, and what changes when you do. It does not cover
what each engine does inside, or the precompiled code a compiled engine can save and load again; the
[contract](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#engines-and-dispatches)
and the [cache](https://github.com/contour-terminal/isoline/blob/master/docs/cache.md) do.

## Three engines

An `EngineConfig` names the engine its `Engine` runs guests with:

| Engine | Where it runs | What it is for |
|---|---|---|
| `ExecutionEngine::Interpreter` | everywhere | the default: it lowers a guest once, at load, and runs the result |
| `ExecutionEngine::Compiled` | x86-64 and arm64 | native code compiled at load: the fastest |
| `ExecutionEngine::Reference` | everywhere | the specification's oracle, for testing Isoline itself; never for production |

Every engine gives the same answers. This program runs one guest on every engine the computer can run, and
fails if any one disagrees:

```cpp
--8<-- "examples/website/engine_choice.cpp:engines"
```

```cpp
--8<-- "examples/website/engine_choice.cpp:run"
```

```text
--8<-- "examples/website/engine_choice.expected.txt"
```

The compiled engine needs two things the interpreters do not: the features of the processor it may use,
named by you rather than assumed, and a backend for the processor. `checkCompiledHere()` asks both before
any guest is loaded.

## Make it fast

To use native code where Isoline can make it, and the interpreter elsewhere, ask `bestExecutionEngine()`:

```cpp
--8<-- "examples/website/fastest_engine.cpp:config"
```

Each thread that runs guests prepares itself once, and keeps what `prepareThread()` returns while it runs
them. The interpreters need nothing of a thread; a compiled engine that leaves bounds checks to guard pages
needs a signal stack, which this sets up:

```cpp
--8<-- "examples/website/fastest_engine.cpp:use"
```

```text
--8<-- "examples/website/fastest_engine.expected.txt"
```

Nothing else in your program changes: loading, starting and calling a guest are the same for every engine.
