# Interrupts

A limit stops a guest at a point you chose in advance. An interrupt stops it when you decide to, from another
thread: when somebody presses *Cancel*, or a watchdog sees a deadline pass. This page shows how. It does not
cover where in a guest's code an interrupt is noticed, or how quickly; the
[contract's interrupts section](https://github.com/contour-terminal/isoline/blob/master/docs/embedding.md#interrupts-and-poll-sites) does.

## Stop a guest from another thread

Ask the store for its interrupter. It is the one part of a store that another thread may use while the
store runs:

```cpp
--8<-- "examples/website/interrupt_loop.cpp:interrupt"
```

The call ends with an error whose failure is `CallFailure::Interrupted`, which tells it apart from a trap
or a limit:

```cpp
--8<-- "examples/website/interrupt_loop.cpp:ended"
```

```text
--8<-- "examples/website/interrupt_loop.expected.txt"
```

An interrupt is final for its store. To run the guest again, make a new store and start it there.

The complete program also gives itself a deadline: should the interrupt ever fail to stop the guest, it ends
with status 2 after five seconds instead of hanging, and the test that runs it fails.
