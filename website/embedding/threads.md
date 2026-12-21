# Threads

This page shows how guests run on several threads at once. It does not cover shared memories between
threads, or fibers; the [contract's threads section](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#threads) states every rule.

The rules, in short:

- an `Engine` and a `Module` are immutable: share them, and load and instantiate on any number of threads;
- a `Store`, with its instances and handles, is used by one thread at a time, and may move between calls;
- each thread prepares itself once (`Engine::prepareThread()`) and keeps the token while it runs guests;
- a host function that several stores import is called on each of their threads, so it must be thread-safe.

## A store per thread

One engine and one module serve two threads, each of which makes a store of its own:

```cpp
--8<-- "examples/website/store_per_thread.cpp:threads"
```

```text
--8<-- "examples/website/store_per_thread.expected.txt"
```

Each store is made on the thread that uses it, so that `FitToThisThread` fits its nesting limit to that
thread's stack.
