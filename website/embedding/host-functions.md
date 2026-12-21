# Host functions

A guest can't open files, print, or reach the network by itself. It can only call what you give it: host
functions. This page shows how to write one as an ordinary C++ function, how to write one whose signature you
learn only at run time, and how one calls back into its guest. It does not cover asynchronous host functions
or the component model's; the
[contract](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#calls-and-re-entrancy)
covers every rule of calls in both directions.

## A typed host function

This guest asks for a function called `print`, and tells it where in the guest's memory the text is:

```cpp
--8<-- "examples/website/host_function.cpp:guest"
```

On your side, that's an ordinary C++ function whose parameters are the guest's two numbers. Its first
parameter, the `HostContext`, lets it reach the memory of the guest that called it:

```cpp
--8<-- "examples/website/host_function.cpp:function"
```

Look at the check in the middle. The guest chose those two numbers, so make sure they stay inside its
memory before you use them.

Then hand the function over when you start the guest. `makeTypedHostFunction` takes its signature, and the
guest's import must have the same one, or the guest doesn't start:

```cpp
--8<-- "examples/website/host_function.cpp:define"
```

```text
--8<-- "examples/website/host_function.expected.txt"
```

A function that needs nothing from the guest can leave out the `HostContext` and take just the numbers. That
makes the call cheaper still. One that can fail returns `std::expected<R, Abrupt>`; its failure ends the
guest's call, as a trap does, and comes back to whoever called the guest.

## When the signature is only known at run time

Typed functions need their signature when you compile. Sometimes you only learn it from the guest, for
example when one function serves whatever a plugin imports. Then use the generic API: a host function
receives its arguments as a list of values, and you give it the type the guest asks for. This guest imports
two functions from `log`, with different parameters:

```cpp
--8<-- "examples/website/dynamic_call.cpp:guest"
```

One host function serves both of them:

```cpp
--8<-- "examples/website/dynamic_call.cpp:define"
```

Calling into the guest works the same way, with the arguments as a list of values:

```cpp
--8<-- "examples/website/dynamic_call.cpp:call"
```

```text
--8<-- "examples/website/dynamic_call.expected.txt"
```

A host function that takes or returns references, such as `externref`, uses this API too.

## Calling back into the guest

A host function may call the guest that called it, or any other instance of the store. Each such call is one
more invocation in progress, and takes some of your thread's stack, so the store limits how many may nest:
`StoreLimits::maxNestedInvocations`, 100 by default. One more traps with `CallStackExhausted` instead of
overflowing the stack.

This guest's `depth(n)` asks the host to go one level deeper:

```cpp
--8<-- "examples/website/reentrant_host.cpp:guest"
```

The store allows four invocations at once:

```cpp
--8<-- "examples/website/reentrant_host.cpp:limit"
```

The host calls back through its `HostContext`, which counts the nesting and hands the nested call's failure
back as its own. That is the generic API: `HostContext::invoke()` takes the function's address and its
arguments as values, because the guest's failure has to travel back through the host function unchanged.

```cpp
--8<-- "examples/website/reentrant_host.cpp:host"
```

```cpp
--8<-- "examples/website/reentrant_host.cpp:call"
```

```text
--8<-- "examples/website/reentrant_host.expected.txt"
```

The call from `main()` and three calls back ran; the fourth call back was one too many, and its trap ended
every call that waited on it.
