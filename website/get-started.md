---
hide:
  - navigation
---

# Get started

In a few minutes you'll have Isoline built and a first WebAssembly program running.

## What you need

- Git, [CMake](https://cmake.org/) 3.25 or newer, and [Ninja](https://ninja-build.org/)
- A C++23 compiler: GCC 14 or newer, Clang 19 or newer, a recent Apple Clang, or Visual Studio's MSVC

The commands on this page are for Linux and macOS. On Windows, follow
[the build guide](https://github.com/contour-terminal/isoline/blob/master/docs/building.md) instead.

!!! tip "Is your default compiler older?"

    Some systems still come with an older one. Name the one to use before you start, for example with
    `export CC=gcc-14 CXX=g++-14`.

## Build it

Fetch the source:

<!-- not checked: the gate builds the checkout it runs in -->
```sh
git clone https://github.com/contour-terminal/isoline.git
```

Then build the `isoline` tool:

```sh
--8<-- "examples/website/build.sh:build"
```

Put it on your path for this terminal, and check that it answers:

```sh
--8<-- "examples/website/build.sh:path"
```

## Run your first program

WebAssembly has a text form that you can write by hand. Save this as `gcd.wat`:

```wat
--8<-- "examples/website/cli/gcd.wat"
```

It holds one function, `gcd`, which finds the greatest common divisor of two numbers. Call it:

```console
--8<-- "examples/website/cli/run.console"
```

You've just run WebAssembly.

## Where to go next

- [Command line](command-line.md): convert programs, compile them ahead of time, and read errors.
- [Use it in your app](embedding.md): run guests from your own C++ code.
