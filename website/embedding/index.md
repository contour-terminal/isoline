# Use it in your app

These guides put WebAssembly guests inside a C++ application, one topic each. They start where
[Your first embedding](../getting-started/first-embed.md) ends, and say what each feature does and what it
does not. They are not the contract: the
[embedding reference](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md) states every
rule, and the guides link the part of it each one rests on. All the code is taken from
[complete programs](https://github.com/contour-terminal/isoline/tree/master/examples/website) that the test
suite builds and runs, so what you copy works.

Calls in both directions are typed first: a guest's function is called as a C++ function, and a host function
is written as one. The generic API, with arguments as lists of values, follows where only it will do: for a
signature you learn at run time, and for references.

- [Engines](engines.md): which engine runs a guest, and how to pick the fastest.
- [Host functions](host-functions.md): give the guest functions of your own, and let them call back.
- [Errors](errors.md): what a guest that fails to load, or traps, hands back.
- [Limits](limits.md): cap a guest's steps and memory.
- [Interrupts](interrupts.md): stop a guest from another thread.
- [Memory](memory.md): give guests memory from an allocator of your own.
- [Threads](threads.md): run guests on several threads.
- [Determinism](determinism.md): the same results on every engine and host.

!!! note "The shorter examples"

    After [Your first embedding](../getting-started/first-embed.md), the examples use `website::load`,
    `website::makeStore`, `website::start` and `website::fail` for the steps it shows written out. They are a
    few lines each, in
    [`Guest.hpp`](https://github.com/contour-terminal/isoline/blob/master/examples/website/Guest.hpp).

## Go deeper

- [The embedding reference](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md)
  covers threads, lifetimes, every limit and every error.
- [The C API](https://github.com/contour-terminal/isoline/blob/master/docs/c-api.md) is there for
  programs that aren't C++.
- [The `hello` example](https://github.com/contour-terminal/isoline/tree/master/examples/hello) is a
  larger host that puts all of this together.
