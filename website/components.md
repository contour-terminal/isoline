# Hosting components

A *component* is WebAssembly with a typed interface: its imports and exports are functions of strings, lists,
records, variants and resources, described in WIT, instead of a core module's numbers and one shared memory. This
page shows how a C++ application loads a component, calls it, and gives it functions and resources of its own. It
does not cover WASI, which is a set of components' interfaces the `isoline` tool provides
([WASI](https://github.com/contour-terminal/isoline/blob/master/docs/wasi.md)), nor every limit and failure: [the
embedding contract's Components section](reference/embedding.md#components) is the complete reference, and each
section here links the part it shortens.

The component API is built only in Isoline's own tree: it is not part of the installed package or of module
`isoline` yet.

## A first component

This component lifts a core module's `add` to the component type `add(a: u32, b: u32) -> u32`:

```cpp
--8<-- "examples/website/component_call.cpp:guest"
```

A component is loaded once, with the engine that runs its core modules, and is then immutable and shared:

```cpp
--8<-- "examples/website/component_call.cpp:load"
```

Each instance lives in a store of its own. The `Linker` holds what the host gives the component; this one imports
nothing:

```cpp
--8<-- "examples/website/component_call.cpp:instantiate"
```

`TypedFunction<Signature>::bind` finds the export and checks its type against the C++ signature once; the call is
then an ordinary C++ call, which converts the arguments and the result:

```cpp
--8<-- "examples/website/component_call.cpp:call"
```

```text
--8<-- "examples/website/component_call.expected.txt"
```

## The world's types in C++

Each WIT type has a C++ type: records, enums and flags by a specialization (`Record`, `Enum`, `Flags`), variants as
`std::variant`s of `Case`s, `result` as `std::expected`, `option` as `std::optional`, and a host resource as a tag
type that `Own` and `Borrow` name:

```cpp
--8<-- "examples/website/component_host.cpp:types"
```

```cpp
--8<-- "examples/website/component_host.cpp:record"
```

## Host functions and resources

The host's side is a `Linker`'s definitions. A host function is made from a lambda with
`makeTypedHostFunction<Signature>`, typed as the import is; here it opens a *surface*, a resource that lives on the
host's side and that the guest holds by handle. The resource's destructor runs when the guest drops its last handle:

```cpp
--8<-- "examples/website/component_host.cpp:host"
```

A host function fails with a `HostFailure`, never an exception: the call ends, and the store locks down. The store
the component is instantiated in, and the call of its export, are as before:

```cpp
--8<-- "examples/website/component_host.cpp:instantiate"
```

```cpp
--8<-- "examples/website/component_host.cpp:call"
```

```text
--8<-- "examples/website/component_host.expected.txt"
```

The guest opened a surface, dropped it, and rendered `[x]`; the host's destructor ran once. What a host function may
take and hold, and the caps on both, are in [Hosting an
extension](reference/embedding.md#hosting-an-extension).

## Asynchronous host functions

A host function of an async type answers later: it is started with its arguments and a *completion*, which it
settles once, from any thread, when the answer is ready. Its body and its deferred work must not throw, so running
out of memory is a failure like any other:

```cpp
--8<-- "examples/website/async_host.cpp:out-of-memory"
```

```cpp
--8<-- "examples/website/async_host.cpp:define"
```

```text
--8<-- "examples/website/async_host.expected.txt"
```

The completion's contract (who may settle it, when, and what a cancellation asks), the store's event loop and the
streams and futures a host can hand a guest are in [Async host functions and the event
loop](reference/embedding.md#async-host-functions-and-the-event-loop).

## When a guest misbehaves

A component runs inside its store's limits, and a failure locks the store down: every later call fails, and the
embedder makes a new store and instantiates the component again. A watchdog thread stops a call that runs past its
deadline through the store's interrupter, with the same result. The limits, the failures they end in and the
lockdown are in [Component limits](reference/embedding.md#component-limits), [Mapping
failures](reference/embedding.md#mapping-failures) and [Lockdown and core
modules](reference/embedding.md#lockdown-and-core-modules); [the checklist for an embedder hosting
extensions](reference/embedding.md#checklist-for-an-embedder-hosting-extensions) collects them.

## Bindings from a world

Writing the world's types and functions by hand is what the generator spares you: `isoline-wit-generator` writes them
from a WIT world, as [Generating bindings for a world](reference/embedding.md#generating-bindings-for-a-world)
shows.
