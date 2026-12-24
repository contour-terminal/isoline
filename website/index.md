---
title: Isoline
hide:
  - navigation
  - toc
---

# Run WebAssembly, safely, from C++ { .home-title }

Isoline runs WebAssembly programs. Use it from your terminal, or build it into your own C++
application to run plugins and other people's code without handing over the keys.
{ .lead }

[Get started](get-started.md){ .md-button .md-button--primary }
[Use it in your app](getting-started/first-embed.md){ .md-button }

!!! warning "Still on the way to its first release"

    Isoline works, and it is tested heavily, but it isn't ready for production yet. There is nothing to
    download so far: you build it from source, and the API may still change. This site describes version
    <!-- isoline-version -->, as it is on `master` today.

## On the command line

Give it a program and the name of a function:

```console
--8<-- "examples/website/cli/run.console"
```

That's the greatest common divisor of 48 and 36, worked out by a small WebAssembly program.
[See what else the tool does](command-line.md).

## In your application

Load a guest, and call its function as if it were a C++ function:

```cpp
--8<-- "examples/website/taste.cpp:glance"
```

```text
--8<-- "examples/website/taste.expected.txt"
```

Here `value()` throws if a step fails. [The guide](getting-started/first-embed.md) starts from scratch, and shows how to handle
each failure where it happens.

## Why you might like it

<div class="grid cards two-by-two" markdown>

-   :material-shield-check-outline: **Guests stay in their box**

    A guest sees only the functions and memory you give it. If it crashes, you get an error value and
    your application carries on.

-   :material-timer-sand: **You stay in charge**

    Cap a guest's memory and how long it may run, or stop it from another thread at any moment.

-   :material-speedometer: **Fast where it counts**

    Guests are compiled to native code on x86-64 and arm64, and interpreted everywhere else. Wasmtime's
    speed is the bar, and [the measurements are public](https://github.com/contour-terminal/isoline/blob/master/docs/performance.md).

-   :material-language-cpp: **Just C++**

    Written in C++23, with no other language in the build. Add it to your CMake project and go.

</div>

## Where it comes from

Isoline is made by the people behind [Contour](https://github.com/contour-terminal/contour), a terminal
emulator that will use it to run its extensions. It's open source under the Apache 2.0 license, and
questions and bug reports are welcome
[on GitHub](https://github.com/contour-terminal/isoline/issues).
