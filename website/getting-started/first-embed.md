# Your first embedding

This page puts a WebAssembly guest inside a C++ program: it adds Isoline to a CMake project, loads a guest,
and calls one of its functions. It does not cover giving the guest functions of your own, handling its
failures, or limiting what it may use; [the embedding guides](../embedding/index.md) do, one topic each.
Every piece of code here is part of a complete program that the test suite builds and runs.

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

Each step returns a `std::expected`: a failure is a value you look at, never an exception, and never the end
of your program. [Handle a guest that fails](../embedding/errors.md) says what each one can be.

## Where to go next

- [Engines](../embedding/engines.md): the interpreter runs everywhere; native code runs faster where Isoline
  can make it.
- [Host functions](../embedding/host-functions.md): give the guest functions of your own to call.
- [Errors](../embedding/errors.md): what a guest that fails to load, or traps, hands back.
