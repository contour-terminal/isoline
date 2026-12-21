---
hide:
  - navigation
---

# Use it in your app

This guide puts a WebAssembly guest inside a C++ program: first the shortest version that works, then
the things a real application needs. All the code here is taken from
[complete programs](https://github.com/contour-terminal/isoline/tree/master/examples/website) that you
can build and change.

A few words that come up:

- the **host** is your application, and the **guest** is the WebAssembly program it runs;
- an **engine** turns guests into something that can run;
- a **store** is where running guests live, with the limits you set for them.

## Add Isoline to your project

With CMake, this is the whole `CMakeLists.txt`:

```cmake
--8<-- "examples/website/project/CMakeLists.txt:project"
```

Until the first release, `master` is the version to use. It moves, so put a commit's hash there once you
depend on it.

## Call your first guest

**Write the guest.** Yours will usually be a `.wasm` file that a compiler made. For a first try, text in
the source is easier:

```cpp
--8<-- "examples/website/first_call.cpp:guest"
```

**Load it.** Loading checks that the guest is valid, so a broken file is turned away before any of it
runs:

```cpp
--8<-- "examples/website/first_call.cpp:load"
```

**Start it.** The store holds the running guest, and `FitToThisThread` adapts its limits to the stack
your thread has:

```cpp
--8<-- "examples/website/first_call.cpp:instantiate"
```

**Call its function.** Ask for it by name and by its C++ signature. The signature is checked once, here, and
from then on `add` is called like any C++ function, with plain numbers in and out:

```cpp
--8<-- "examples/website/first_call.cpp:call"
```

Run it, and it prints:

```text
--8<-- "examples/website/first_call.expected.txt"
```

??? example "The whole program, ready to copy into `main.cpp`"

    ```cpp
    --8<-- "examples/website/first_call.cpp:program"
    ```

!!! note "The shorter examples below"

    From here on, `website::load`, `website::makeStore`, `website::start` and `website::fail` stand for the
    steps you have just seen. They are a few lines each, in
    [`Guest.hpp`](https://github.com/contour-terminal/isoline/blob/master/examples/website/Guest.hpp).

## Give the guest a function

A guest can't open files, print, or reach the network by itself. It can only call what you give it. This
one asks for a function called `print`, and tells it where in the guest's memory the text is:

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
makes the call cheaper still.

### When the signature is only known at run time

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

## Handle a guest that fails

Guests have bugs too. A failed call comes back as a value for you to look at. It doesn't throw, and it
doesn't take your application down. This guest divides two numbers, and we ask it to divide by zero
first:

```cpp
--8<-- "examples/website/errors.cpp:calls"
```

```text
--8<-- "examples/website/errors.expected.txt"
```

The second call works as if nothing had happened.

## Keep a guest within limits

What if a guest never finishes, or wants all your memory? Set limits on its store:

```cpp
--8<-- "examples/website/limits.cpp:limits"
```

You can also stop a guest from outside, for example when somebody presses *Cancel*. Ask the store for its
interrupter, and use it from any thread:

```cpp
--8<-- "examples/website/limits.cpp:interrupt"
```

Either way the call ends with an error, and you can tell the two apart:

```cpp
--8<-- "examples/website/limits.cpp:ended"
```

An interrupt is final for its store. To run the guest again, make a new one.

## Make it fast

The examples so far use the interpreter, which works on every computer. Where Isoline can produce native
code, ask for it:

```cpp
--8<-- "examples/website/fastest_engine.cpp:config"
```

```cpp
--8<-- "examples/website/fastest_engine.cpp:use"
```

Nothing else in your program changes.

## Go deeper

- [The embedding reference](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md)
  covers threads, lifetimes, every limit and every error.
- [The C API](https://github.com/contour-terminal/isoline/blob/master/docs/c-api.md) is there for
  programs that aren't C++.
- [The `hello` example](https://github.com/contour-terminal/isoline/tree/master/examples/hello) is a
  larger host that puts all of this together.
