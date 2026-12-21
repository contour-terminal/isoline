# WASI

Isoline's WASI host (`isoline::wasi`, `src/isoline/wasi/`) implements WASI 0.3, pinned to the WIT of the `v0.3.2`
tag (pins and the suite's results: [conformance.md](conformance.md#wasi)). `isoline run` serves it to a
`wasi:cli/command` component ([cli.md](cli.md#components-wasiclicommand)); an application serves it to its own
stores through `WasiHost` ([embedding.md](embedding.md#the-wasi-host)). This page says what the host implements, what
a guest is allowed, and what it is told when something fails.

## What is implemented

| Package (`@0.3.2`) | Interfaces | Notes |
| --- | --- | --- |
| `wasi:cli` | `environment`, `exit`, `run` (export), `types`, `stdin`, `stdout`, `stderr`, `terminal-input`, `terminal-output`, `terminal-stdin`, `terminal-stdout`, `terminal-stderr` | standard output and error are written through, never buffered by the host |
| `wasi:clocks` | `monotonic-clock`, `system-clock`, `types` | the monotonic clock is the event loop's; `timezone` is excluded (below) |
| `wasi:random` | `random`, `insecure`, `insecure-seed` | both sources are the system's secure source; the seed is drawn once per store |
| `wasi:filesystem` | `types`, `preopens` | every path beneath a granted directory (below) |
| `wasi:sockets` | `types`, `ip-name-lookup` | every operation checked by the network policy (below) |

`wasi:http` is not in this build (it follows with P14b): its bindings are generated, but the host defines none of
its functions, so a component importing it is refused at instantiation, naming the import (`isoline run` exits
126). WASI 0.1 (preview 1) and WASI 0.2 are not supported, with one exception: the
fourteen WASI 0.2.9 interfaces that `wasm32-wasip3` toolchains still link, served from the 0.3 host
([D13's exception](conformance.md#d13s-exception-the-wasi-02-interfaces-wasip3-toolchains-still-link): the list, how
each is served, and why `wasi:cli/run@0.2.0` is never called). The exception is no general WASI 0.2 support: any
other 0.2 import is refused, and a component exporting only `wasi:cli/run@0.2.x` is no command.

Every function the host binds is listed by the generator's `BoundFunctions` manifest, and each is reached by the
pinned wasi-testsuite or covered by a named unit test on every OS: the mechanical 100 % check
([conformance.md](conformance.md#the-mechanical-100--check-d11)).

### `@unstable` is excluded

WIT's `@unstable(feature = …)` items are dropped when the WIT is read unless their feature is enabled
(`isoline-wit-generator --features a,b`), and the host's bindings enable none. At the pin one feature gates
anything:

| Feature | What it gates | Status |
| --- | --- | --- |
| `clocks-timezone` | `wasi:clocks/timezone` (`iana-id`, `utc-offset`, `to-debug-string`) and its import in `wasi:clocks/imports` | not implemented, and not counted by the 100 % check |

A component importing `wasi:clocks/timezone` is refused at instantiation, as an import of an interface not in
this build is.

## Grants: what a guest gets

A guest reaches the system only through what it is granted (`wasi::Grants`, `Grants.hpp`): nothing is ambient.

| It gets | Unless granted more |
| --- | --- |
| its arguments (`isoline run`: the component file's name without its directory, then what follows `--`) | |
| standard input, output and error, and whether each is a terminal | |
| the monotonic and system clocks | |
| secure and insecure random bytes | |
| no environment variable | `--env NAME[=VALUE]`, `Grants::environment` |
| no directory | `--dir`, `--read-only-dir`, `Grants::directories` (`DirectoryGrant`, its `DirectoryAccess`) |
| no initial working directory (`get-initial-cwd` answers none) | `--cwd`, `Grants::initialWorkingDirectory` |
| no network: every socket operation and lookup is `access-denied` | the WasiHost's network policy ([below](#the-network-policy)); `isoline run`'s `--allow-*` flags follow with P14b |

Nothing in `isoline::wasi` reads the process's environment, clocks, randomness or files on its own: each is a
member of the injected `WasiServices`, and the lint `wasi-no-ambient-io` holds the directory to that.

## The permission model

**Capabilities only, decided on opened handles** (P14a D9). A granted directory is opened once, when the store's
`WasiContext` is made (`WasiContext::create`), with the rights of its access: `ReadOnly` reads files and
directories; `ReadWrite` also writes and changes the directory. That opened descriptor is the guest's preopen. Every
other descriptor descends from a preopen by `open-at`, and every path a guest names resolves **beneath** the
descriptor it is relative to, through core-cpp's beneath resolution (`..`, absolute paths and symbolic links that
leave the directory are refused, on every OS); a child never has a right its parent lacks (core-cpp's
`fs::checkOpenRights`). The WASI host holds no path logic of its own. Some consequences a guest sees:

- A symbolic link may be read (`readlink-at`), but one whose target is absolute or rooted (`/etc`, and on Windows
  `C:x` and `\x`) answers `not-permitted`: the host never tells a guest a path outside its grant.
- A hard link (`link-at`) and a rename (`rename-at`) may join two descriptors the guest holds, each path beneath
  its own descriptor; a `link-at` that follows a symbolic link is `invalid`.
- `open-at` with neither `read` nor `write` reads, and with `create` (not `directory`) writes as well: a `create`
  needs the parent's `mutate-directory`, which is all an explicit `write` needs, so neither widens the grant.
- A read-only grant never changes: every write, create, rename or removal beneath it is refused.

`src/isoline/wasi/filesystem/Escape_test.cpp` holds the escapes (`..`, absolute paths, symbolic
links followed or not, hard links out of a grant, a read-only grant) to never opening, and
`SwapStress.renameRace` swaps a granted directory against one outside it while a guest opens beneath it.

### The key-directory guard

`isoline run` seals its compiled code under a per-user key ([cache.md](cache.md#key-custody)); a guest that could
read the key could forge code the tool would trust. So **no grant may be, contain or lie beneath the directory
that holds the key**, `--read-only-dir` as much as `--dir`. `WasiContext::create` hands each preopen, as opened,
to an `IPreopenGuard` before keeping it, and keeps exactly the descriptor checked: a directory swapped by a rename
between the check and the open has nothing to race, as there is no second open. The tool's guard,
`policy::KeyDirectoryGuard`, asks the file system how the opened grant and the opened key directory relate
(`IDescriptorFileSystem::relation()`: the real parents of the opened handles, never path text, so a symbolic link
or a `..` on either path changes nothing):

| Relation of the grant to the key directory | Answer (`GrantRefusal`) |
| --- | --- |
| the same directory | refused, `IsKeyDirectory` |
| the grant contains it | refused, `ContainsKeyDirectory` |
| the grant lies beneath it | refused, `InsideKeyDirectory` |
| unrelated | kept |
| the file system cannot tell (an error: `unsupported` on FAT or SMB, `access`, a handle of another file system) | refused, `IdentityUnavailable`: the guard fails closed |

`isoline run` creates the key directory (owner-only) before it checks any grant, under `--no-cache` too, so no
grant can cover a key that does not exist yet, and opens the key directory and the grants by one file system, as
`relation()` across two is `cross-device`. A refused grant ends the run with exit 125, naming the grant, the key
directory and the reason. An embedder whose application holds secrets of its own passes its own `IPreopenGuard`.

### The network policy

A guest reaches the network only as the WasiHost's allow-list admits (`policy::NetworkPolicy`, P14b D2): one policy
per host, fixed when its socket factory and resolver are built (`NativeNetworkOptions::policy`), and **denying
everything by default**. `Grants` has no network field, so no store reaches the network under another store's
policy. Its rows:

| Row | Admits |
| --- | --- |
| `Connect ADDRESS[/PREFIX]:PORT[-PORT]` | a TCP connect, a UDP connect, each UDP datagram sent to an explicit remote |
| `Bind …` | a bind, the implicit one of an unbound listen included (below) |
| `Listen …` | a listen, checked on the address the socket is bound to |
| lookup `NAME`, `*.SUFFIX` or `*` | an `ip-name-lookup` of a name, compared as ASCII without regard to case |

Every check is made where nothing can come between it and the operation: the policed socket factory and resolver
(D3) are the only way `isoline::wasi` opens a socket or looks a name up (the lint `wasi-no-ambient-io` holds the
directory to them), and a refused operation never reaches the operating system. What a guest is told and why:

- **Addresses, never names.** A connect is checked on the address it is made to, at the moment it is made, so a
  name the lookup rules admit that resolves to an address the connect rules do not is refused at the connect (DNS
  rebinding stays closed). An IP literal given to `resolve-addresses` is answered as it is, without a lookup.
- **IPv4-mapped addresses** (`::ffff:a.b.c.d`) at `bind`, `connect` and a UDP `send` are `invalid-argument`
  whatever the policy, before it is asked (WIT); a lookup never answers one.
- **Implicit binds are rows** (`policy::ImplicitBindRows`). An unbound `listen` is bound by the host and checked as
  a `Bind` of the family's wildcard address at port 0, then as a `Listen` of the address bound: a `Listen` rule
  alone refuses it. A TCP `connect`, a UDP `connect` and a UDP `send` on an unbound socket take the kernel's
  ephemeral source and are governed by their `Connect` check alone.
- **A listen needs a `Listen` rule**: a socket bound as a `Bind` rule allows is not listening until one admits it.
- Wildcard and port-0 binds are checked as written. Accepted connections are not filtered by peer: the `Listen`
  rule admitted the socket.
- A refused operation is `access-denied`; a refused TCP connect leaves the socket closed.

`src/isoline/wasi/sockets/NetworkEscape_test.cpp` holds each of these to the operating system with probes the test
owns (a listener counting accepts, a datagram socket counting datagrams, a held port that a bind reaching the OS
would find in use), and `NetworkEscape.defaultRunGrants` holds the native services' default to refusing every
operation. One row needs a second loopback address, 127.0.0.2, which only Linux and Windows configure; macOS and
FreeBSD skip it.

## Shared ownership below the handle

A guest's handle is only a handle (P14a D7). A `descriptor` holds a share of the core-cpp descriptor it stands
for, and every stream made from it (`read-via-stream`, `write-via-stream`, `append-via-stream`, `read-directory`)
holds its own share, never the guest's handle or a pointer to it. Dropping a descriptor while one of its streams
is still being read is legal WIT: the stream goes on, and the file closes with its last share. Standard input is
claimed by one stream at a time; bytes a stream read but its guest never took (it dropped the stream) go to the
next stream first, up to `WasiLimits::maxStdinRemainder`. Standard output and error are each one ordered queue,
which `wasi:cli/stdout@0.3.2`'s streams and the 0.2.9 layer's `output-stream` share.

The host objects themselves belong to the store (`ComponentStore::newObject`): an own's last drop destroys one, as
the store's end destroys them all; a handle of another store, or a dropped one, finds no object, and the call fails
(`NoObject`).

## Limits

Every length a guest chooses is clamped before the host allocates for it (`WasiLimits`, given to `WasiHost` and to
each `WasiContext`):

| Limit | Default | Past it |
| --- | --- | --- |
| `maxReadChunk` | 64 KiB | one stream read takes no more |
| `maxRandomBytesPerCall` | 64 KiB | `get-random-bytes` returns no more |
| `maxDirectoryEntriesPerRead` | 256 | one directory read takes no more |
| `maxArgumentBytes` | 1 MiB | the context is not made (`ArgumentsTooLarge`) |
| `maxEnvironmentBytes` | 1 MiB | the context is not made (`EnvironmentTooLarge`) |
| `maxPreopens` | 256 | the context is not made (`TooManyPreopens`) |
| `maxStdinRemainder` | 64 KiB | the newest bytes not taken are lost |
| `maxOutputBacklog` | 1 MiB | a 0.2.9 `check-write` permits no more; a write past the permit traps |

The store's own limits (handles, tasks, memory) bound the rest ([embedding.md](embedding.md#component-limits)).

## What a guest is told: error mappings

Each mapping is a row table, one row per source error, held complete by a `static_assert`: a code core-cpp adds
fails the build until it has a row.

**`wasi:filesystem`'s `error-code`** (`filesystem::FsErrorRows`, `filesystem/ErrorMapping.hpp`): each of core-cpp's
`FsErrorCode`s is the case of the same name (`access`, `already`, `bad-descriptor`, `busy`, `deadlock`, `quota`,
`exist`, `file-too-large`, `illegal-byte-sequence`, `in-progress`, `interrupted`, `invalid`, `io`, `is-directory`,
`loop`, `too-many-links`, `message-size`, `name-too-long`, `no-device`, `no-entry`, `no-lock`,
`insufficient-memory`, `insufficient-space`, `not-directory`, `not-empty`, `not-recoverable`, `unsupported`,
`no-tty`, `no-such-device`, `overflow`, `not-permitted`, `pipe`, `read-only`, `invalid-seek`, `text-file-busy`,
`cross-device`), and the one without a case of its own:

| core-cpp | WIT |
| --- | --- |
| `WouldBlock` | `other(some("would-block"))` |

Where the WIT says an operation "is similar to" a POSIX call and is silent on an error, the host answers that
call's (`set-size` without write access is `bad-descriptor`, a read at an offset past the largest signed one is
`invalid`); [conformance.md](conformance.md#wasi) lists each such answer and the two rulings behind them.

**`wasi:cli`'s stream `error-code`** (`cli::CliErrorRows`, `cli/ErrorMapping.hpp`), for standard input, output and
error:

| core-cpp `NetErrorCode` | WIT |
| --- | --- |
| `Eof`, `ConnReset`, and a system error that is this OS's broken pipe (`EPIPE`; `ERROR_BROKEN_PIPE`, `ERROR_NO_DATA` on Windows) | `pipe` |
| any other | `io` |

**Failures of the host, not the guest** (`WasiHostFailure`, `HostFailures.hpp`) end the call and lock the store
down; a WIT error value is the guest's to handle, these are not:

| Code | Cause |
| --- | --- |
| `0xC1` `HostMemoryExhausted` | the host had no memory for the call's result |
| `0xC2` `ExitRequested` | the guest called `wasi:cli/exit`: `WasiContext::exitRequest()` holds the status |
| `0xC3` `HostEndRefused` | the store refused a stream or future the host made for the guest |
| `0xC4` `IoContractBroken` | the guest broke a WASI 0.2.9 `wasi:io` precondition that traps: a write past `check-write`'s permit, a blocking write of more than 4096 bytes, a `poll` of nothing |

**A context that cannot be made** (`WasiSetupFailure`, `WasiSetupFailureTable` in `WasiContext.hpp`): a grant that
does not open (with the file system's error), a grant the guard refused (with its `GrantRefusal`), a limit above
exceeded, or the native standard streams or file system that cannot be made. `isoline run` reports each as exit
125 with its row's message and the grant or limit it names.

How `isoline run` turns a guest's exit, a trap and a host failure into its exit status:
[cli.md](cli.md#exit-status).
