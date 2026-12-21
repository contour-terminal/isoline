# The security model

Isoline runs code you did not write inside your process. This page says what such a guest can reach, what it
cannot, what protects the host on each platform, and what Isoline does not promise. It does not repeat the rules it
summarizes: each section links the contract, the test or the page that holds them. To report a vulnerability, see
[Reporting](#reporting) below.

<!-- security-facts:begin -->
The security facts of the first release, each with the test that holds it, are published with 1.0 (P15b).
<!-- security-facts:end -->

## What a guest can reach

A guest is a WebAssembly module or component. It reaches exactly what its host gives it, and nothing is ambient:

- **Its own state**: its memories, tables and globals, which no guest can address beyond their bounds. An access
  out of bounds traps, by an explicit check or by a guard page, whichever the engine uses
  ([bounds checks](reference/embedding.md#bounds-checks-explicit-or-guard-pages)).
- **The host functions it imports**, and only those: a function the host never defined is no import that links
  ([host functions](embedding/host-functions.md)).
- **What a component is lent**: resources and values it is handed through its interface, by handle, never by
  pointer ([components](components.md)).
- **With WASI**, what it is granted: by default its arguments, its standard streams, the clocks and random bytes;
  no environment variable, no directory and no network unless granted
  ([WASI](https://github.com/contour-terminal/isoline/blob/master/docs/wasi.md#grants-what-a-guest-gets)).

What it cannot do, and what each ends in:

- **Use more than its host allows.** Every resource a guest can grow has a cap set at construction: memory, stack,
  table elements, instances, handles, tasks and the rest. Past a cap, the guest is refused or traps; the host never
  runs out ([limits](embedding/limits.md), and the [contract's limits](reference/embedding.md#limits)).
- **Outrun an interrupt.** Every engine polls at each loop back-edge and function entry, and bulk operations every
  64 KiB of work: a guest that is interrupted from another thread returns `Interrupted` and runs no further
  ([interrupts](embedding/interrupts.md)).
- **Crash the host.** A trap is a value the call returns, never a crash; the instance stays usable after it
  ([errors](embedding/errors.md)). A host function fails with a value too, and never throws through a guest.

## Platform hardening

The compiled engine writes native code, so the host's own defences must hold around it:

- **W^X.** Code memory is never writable and executable at once: it is written, then sealed read-execute, and
  every seal is proved unwritable by a test that writes to it.
- **macOS** runs it under the hardened runtime with `com.apple.security.cs.allow-jit` alone, the code copied into
  `MAP_JIT` pages, never mapped from a file.
- **Windows** registers the code's unwind information and its Control Flow Guard call targets; the code is
  shadow-stack compatible (`/CETCOMPAT`). Arbitrary Code Guard must be off in a process that compiles.
- **arm64 Linux** maps code with branch-target protection where the kernel and processor offer it.
- **Signal handlers are optional.** Guard-page bounds checks need a process-wide fault handler, which the embedder
  installs and owns; explicit bounds checks need none, for a process that forbids signal handlers.

The [platform layer](https://github.com/contour-terminal/isoline/blob/master/docs/platform.md) records each of these
per system and architecture, with the tables the code reads.

## Files and the command line

`isoline run` gives a component only the directories it is granted with `--dir` or `--read-only-dir`. Every path a
guest names resolves beneath the directory handle it is relative to, on every OS: `..`, absolute paths and symbolic
links that leave the grant are refused, and a race that swaps a granted directory is tested. No grant may be,
contain or lie beneath the directory that holds the tool's key, so a guest can never read the key that vouches for
compiled code ([the permission model](https://github.com/contour-terminal/isoline/blob/master/docs/wasi.md#the-permission-model)).

## Compiled code from the cache

Code loaded from the cache or an `.isoline` file runs natively, so it is trusted only once its MAC verifies under the
key holder's key; tampered, truncated, swapped and foreign objects are refused and never run. Against a compromised
compiler, a split embedder risks one cache entry, and the command-line tool, which compiles in the process that
holds the key, promises authentication against other writers of the cache only. [The cache and its trust
model](cache/embedding.md) says who is trusted for what.

## Out of scope

- **Another process of the same user** that can read the cache key, or the host process's memory: it can do what
  the user can.
- **The host program's own mistakes**: a host function that hands a guest more than it meant to, or an embedder
  that breaks the API's documented preconditions.
- **Resource use within the limits a host set**: a guest that is slow, or uses all the memory it was allowed, is
  doing what it was permitted.
- **Keeping a guest's code or data secret**: an object holds the module's bytes and its code.
- **Spectre-class attacks**, beyond the compiled engine's Spectre guard: where it is on (`SpectreGuard::Enabled`), a
  misspeculated memory access is clamped to stay within the guest's memory and its guard
  ([the compiler](https://github.com/contour-terminal/isoline/blob/master/docs/compiler.md)). Nothing more is
  claimed.

## Reporting

A guest that escapes, crashes the host, exceeds its limits, or a memory-safety bug in Isoline itself is a
vulnerability. Report it privately, as [SECURITY.md](https://github.com/contour-terminal/isoline/blob/master/SECURITY.md)
says: through the repository's **Security** tab, never a public issue.
