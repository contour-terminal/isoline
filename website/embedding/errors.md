# Errors

Guests have bugs too, and some are hostile. This page shows what comes back when a guest does not load, and
when a call into it traps. It does not list every error of every step; the
[contract's errors section](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#errors)
does, and [Keep a guest within limits](index.md#keep-a-guest-within-limits) covers the failures a limit causes.

Every step that can fail returns a `std::expected`. A failure is a value for you to look at: it doesn't throw,
and it doesn't take your application down.

## A guest that does not load

Loading decodes and validates the whole guest before any of it runs, so a broken file is turned away there.
`api::describe()` says why in words:

```cpp
--8<-- "examples/website/load_errors.cpp:truncated"
```

The engine's load limits turn away a guest that is too large before a byte of it is decoded:

```cpp
--8<-- "examples/website/load_errors.cpp:limit"
```

```text
--8<-- "examples/website/load_errors.expected.txt"
```

## A call that traps

A guest that does something the WebAssembly specification forbids, such as dividing by zero, traps. The call
returns a `CallError`, whose `detail` says how it ended; a trap carries its code, and `api::specMessage()`
words it as the specification does:

```cpp
--8<-- "examples/website/call_traps.cpp:describe"
```

```cpp
--8<-- "examples/website/call_traps.cpp:calls"
```

```text
--8<-- "examples/website/call_traps.expected.txt"
```

## The store carries on

A trap ends the call, not the guest. The same instance answers the next call as if nothing had happened:

```cpp
--8<-- "examples/website/errors.cpp:calls"
```

```text
--8<-- "examples/website/errors.expected.txt"
```
