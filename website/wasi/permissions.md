# WASI and its permissions

WASI is the set of interfaces through which a WebAssembly component reaches the system it runs on: its arguments
and environment, standard input and output, clocks, randomness, files, sockets and HTTP. Isoline serves WASI 0.3 to
`wasi:cli/command` components (`isoline run`) and to `wasi:http/service` components (`isoline serve`), and an
application serves it to its own components from C++. This page shows what a component gets, how you grant it more,
and what it can never reach. It does not list every rule, limit and error code: [the WASI host's
reference](../reference/wasi.md) does, and each section here links the part it shortens. Core modules (no
component) get no WASI from Isoline; [Command line](../command-line.md) runs those.

## A first command

A `wasi:cli/command` component exports one function, `wasi:cli/run`. This one writes a line to standard output
through `wasi:cli/stdout`, the only interface it imports (`hello.wat`, written as component text, which `isoline
run` takes as it takes a binary; a toolchain such as Rust's `wasm32-wasip3` makes the binary):

```console
--8<-- "examples/website/cli/wasi-hello.console"
```

The examples below run `peek.wat`, a command that prints every environment variable it can see, then each file its
arguments name, read beneath the first directory it was granted. It asks the host for all of that:

```wat
--8<-- "examples/website/cli/peek.wat:imports"
```

Asking is not getting. What the host answers depends on what you granted.

## Nothing is granted unless you grant it

The design states the permission model in two sentences (§13, quoted as written):

> **Default grants of `run`:** arguments, stdin/stdout/stderr, clocks and randomness; **no** filesystem,
> environment variables or network. Directories, environment and network are opt-in flags.
>
> **WASI permission invariants:** a guest granted directory D reaches nothing outside D. Resolution is
> component-wise relative to a held directory handle and never follows a symlink by path
> (`openat2(RESOLVE_BENEATH)` or the OS equivalent). Tests per OS cover `..`, symlinks, and a rename/swap stress
> run. Network policy is an allow-list of address/port for connect, bind, listen and name lookup; `wasi:http` obeys
> the same policy.

So by default a command gets its arguments (the first is the component file's name, without its directory), the
three standard streams and whether each is a terminal, the monotonic and wall clocks, and random bytes. Nothing in
Isoline's WASI host reads the process's environment, files or network on its own: each is reached through what the
tool (or your application) hands it. The table of every grant and its default is [the reference's
Grants](../reference/wasi.md#grants-what-a-guest-gets).

### Environment variables

A command sees no environment variable at all, not even `PATH` or `HOME`, unless you pass it with `--env`:
`--env NAME=VALUE` with a value of your choosing, or `--env NAME` with the tool's own value (none, if the tool has
none):

```console
--8<-- "examples/website/cli/wasi-env-optin.console"
```

### Directories

A command opens no file unless you grant it a directory. `--read-only-dir HOST` lets it read beneath `HOST`;
`--dir HOST` lets it write and change the directory as well. Either takes `HOST::GUEST` to show the directory under
another name, and `--cwd GUEST` tells the command its initial working directory:

```console
--8<-- "examples/website/cli/wasi-dir-grant.console"
```

The first run has no directory, so `peek` has nowhere to open `notes.txt` from, and says so; its `run` then returns
`err`, which the tool turns into exit status 1. The command's own exit status always passes through: `exit(ok)` is
0, `exit(err)` 1, `exit-with-code(n)` n, and a trap 134 ([exit
status](../reference/cli.md#components-wasiclicommand)).

### What a grant cannot reach

A granted directory is opened once, when the run starts, and that opened handle is all the command holds. Every
path it names is resolved beneath that handle, one component at a time, by the operating system's own beneath
resolution: `..` that climbs out, an absolute path, and a symbolic link whose target lies outside are all refused,
on every OS. A read-only grant never becomes writable through any of them.

```console
--8<-- "examples/website/cli/wasi-dir-escape-refused.console"
```

`escape` is a symbolic link inside `data` that points at `secret.txt`, one level up. The command is told
`not-permitted`, and learns nothing of what lies outside its grant. These refusals are held by tests that run on
every OS Isoline supports: the escapes in
[`Escape_test.cpp`](https://github.com/contour-terminal/isoline/blob/master/src/isoline/wasi/filesystem/Escape_test.cpp),
and `SwapStress.renameRace`, which swaps a granted directory against one outside it while a guest opens beneath it
([the permission model](../reference/wasi.md#the-permission-model) has every consequence a guest sees).

### The key directory

`isoline run` seals the code it compiles under a per-user key, and loads only what verifies under it ([the cache
and its trust model](../cache/embedding.md)). A command that could read the key could forge code the tool would
trust. So **no grant may be, contain or lie beneath the directory that holds the key**, read-only or not, by any
spelling of the path:

```console
--8<-- "examples/website/cli/wasi-key-dir-refused.console"
```

(`~` is your home directory; the key lies in `~/.config/isoline` on Linux, the BSDs and macOS, and in
`%LOCALAPPDATA%\isoline\key` on Windows.) The tool creates the key directory before it checks any grant, so no grant
can cover a key that does not exist yet, and it compares the opened directories themselves, never the text of their
paths: the third run names the key's parent through `..` and is refused all the same. A refused grant ends the run
with exit status 125, naming the grant, the key directory and the reason ([the key-directory
guard](../reference/wasi.md#the-key-directory-guard)).

### The network

A command reaches the network only as its command line allows, row by row; with no flag, every connect, bind,
listen and name lookup is denied, and an HTTP request is refused as `destination-IP-prohibited`:

```sh
--8<-- "examples/website/commands/wasi.sh:network"
```

A rule names addresses and ports, never names: a lookup the rules admit that resolves to an address the connect
rules do not is refused at the connect, so a name cannot be rebound around them. `wasi:http`'s requests go through
the same rows. The flags and their syntax are [the reference's Network
grants](../reference/cli.md#network-grants); how each check is made, [the network
policy](../reference/wasi.md#the-network-policy).

## `isoline run` and `isoline serve`

`isoline run app.wasm [grants] [-- arguments]` runs a command to its end, as above. `isoline serve` runs a
`wasi:http/service` component as an HTTP server: it loads the component once, then answers each request with a
fresh store of its own, its grants opened anew, so one request cannot see another's state. It takes the same
grants as `run`, the network rows included, which bound what the handler may reach, not who may reach the server:

```sh
--8<-- "examples/website/commands/wasi.sh:serve"
```

A serve runs until it is stopped, so no transcript shows it. Each request is held to a deadline and the server to
a memory budget and a count of stores; [the reference](../reference/cli.md#serve-input-options) lists every option
and limit, and how a stop drains the requests in flight.

## What each package does, and does not

Every function of WASI 0.3.3 is served, but for those marked `@unstable` ([what is
implemented](../reference/wasi.md#what-is-implemented), with every function by name [below](#every-function)):

- **`wasi:cli`**: arguments, the environment you granted, the standard streams (written through, never buffered by
  the host), exit with a status, and whether each stream is a terminal. It does not give an initial working
  directory unless you grant one (`--cwd`).
- **`wasi:clocks`**: a monotonic clock and the wall clock. Not `wasi:clocks/timezone`, which is `@unstable`: a
  component importing it is refused when it is instantiated.
- **`wasi:random`**: secure random bytes, and the insecure source and seed, which are drawn from the same secure
  source.
- **`wasi:filesystem`**: the granted directories, and the files and directories beneath them. Nothing else.
- **`wasi:sockets`**: TCP and UDP sockets and name lookup, each operation checked against the network rows before it
  reaches the operating system.
- **`wasi:http`**: an HTTP/1.1 client under the network rows, and the handler `isoline serve` calls. `https` needs a
  build with TLS (`ISOLINE_WITH_TLS`); without it, an `https` request answers `configuration-error`. A
  `wasi:http/middleware` component, which imports a handler as well, is refused by `isoline serve`; an application
  can define that import itself.

WASI 0.1 (preview 1) and WASI 0.2 are not supported, with the one exception below.

## Rust's `wasm32-wasip3` and the WASI 0.2.9 interfaces

Rust's standard library for the `wasm32-wasip3` target still links fourteen WASI 0.2.9 interfaces beside 0.3's:
its standard streams, environment and exit, the monotonic clock, and `wasi:io`'s streams and polling. A component
built by it imports both versions. So Isoline serves those
0.2.9 interfaces too, from the same host and the same grants: a byte written through 0.2.9's standard output joins
the same ordered queue as one written through 0.3's. This is a narrow exception (D13), not WASI 0.2 support: any
other 0.2 import is refused, and a component that exports only `wasi:cli/run@0.2.x` is no command. Its
`wasi:cli/run@0.2.0` export is never called; `run` calls 0.3's. The interfaces it covers, from the functions the
host binds (two more, `terminal-input` and `terminal-output`, declare a resource and no function):

<!-- wasi-layer:begin -->
| Interface | Functions |
| --- | --- |
| `wasi:cli/environment@0.2.9` | `get-environment`, `get-arguments`, `initial-cwd` |
| `wasi:cli/exit@0.2.9` | `exit` |
| `wasi:cli/stderr@0.2.9` | `get-stderr` |
| `wasi:cli/stdin@0.2.9` | `get-stdin` |
| `wasi:cli/stdout@0.2.9` | `get-stdout` |
| `wasi:cli/terminal-stderr@0.2.9` | `get-terminal-stderr` |
| `wasi:cli/terminal-stdin@0.2.9` | `get-terminal-stdin` |
| `wasi:cli/terminal-stdout@0.2.9` | `get-terminal-stdout` |
| `wasi:clocks/monotonic-clock@0.2.9` | `now`, `resolution`, `subscribe-instant`, `subscribe-duration` |
| `wasi:io/error@0.2.9` | `error.to-debug-string` |
| `wasi:io/poll@0.2.9` | `poll`, `pollable.ready`, `pollable.block` |
| `wasi:io/streams@0.2.9` | `input-stream.read`, `input-stream.blocking-read`, `input-stream.skip`, `input-stream.blocking-skip`, `input-stream.subscribe`, `output-stream.check-write`, `output-stream.write`, `output-stream.blocking-write-and-flush`, `output-stream.flush`, `output-stream.blocking-flush`, `output-stream.subscribe`, `output-stream.write-zeroes`, `output-stream.blocking-write-zeroes-and-flush`, `output-stream.splice`, `output-stream.blocking-splice` |
<!-- wasi-layer:end -->

How each is served, and why, is [D13's exception](../reference/conformance.md#d13s-exception-the-wasi-02-interfaces-wasip3-toolchains-still-link).

## Embedding the WASI host from C++

An application serves WASI to its own components with the same host `isoline run` uses. Four pieces, each made
once and fully configured when it is made ([the WASI host](../reference/embedding.md#the-wasi-host)):

- **The native services**: the operating system's file system, clocks, randomness, standard streams and the
  policed network, over an event loop and a thread pool for the calls that block. The network policy is fixed here,
  and denies everything unless you pass rows:

```cpp
--8<-- "examples/website/wasi_command.cpp:services"
```

- **The grants** of one store: its arguments, environment and directories, and nothing else.

```cpp
--8<-- "examples/website/wasi_command.cpp:grants"
```

- **The context** made from them, which opens each granted directory once. The last argument is the guard each
  opened directory is checked by: `isoline run` passes its key-directory guard; an application with a directory of
  its own to protect passes a guard of its own, and this one passes none.

```cpp
--8<-- "examples/website/wasi_command.cpp:context"
```

- **The host**, one per process, which defines every WASI interface on a linker; the store holds the context, so
  that the host's functions reach this store's grants and no other's.

```cpp
--8<-- "examples/website/wasi_command.cpp:instantiate"
```

`wasi:cli/run` is an async export that waits on the host: its file reads and stream writes complete on the event
loop. So it is started with `callAsync` rather than called as a typed function, and the store is turned on the
loop's thread until the call resolves, giving the loop a turn whenever the guest awaits the host. A function that
returns without waiting is called as an ordinary typed function ([a first component](../components.md#a-first-component)):

```cpp
--8<-- "examples/website/wasi_command.cpp:call"
```

```cpp
--8<-- "examples/website/wasi_command.cpp:drive"
```

It prints the one variable it was given, then the one file:

```text
--8<-- "examples/website/wasi_command.expected.txt"
```

## Every function

Every function of WASI 0.3.3 the host binds, by interface, from the functions it binds (`run` and `handle` are the
exports it calls; every other one an import it serves):

<!-- wasi-functions:begin -->
| Interface | Functions |
| --- | --- |
| `wasi:cli/environment@0.3.3` | `get-environment`, `get-arguments`, `get-initial-cwd` |
| `wasi:cli/exit@0.3.3` | `exit`, `exit-with-code` |
| `wasi:cli/run@0.3.3` | `run` |
| `wasi:cli/stderr@0.3.3` | `write-via-stream` |
| `wasi:cli/stdin@0.3.3` | `read-via-stream` |
| `wasi:cli/stdout@0.3.3` | `write-via-stream` |
| `wasi:cli/terminal-stderr@0.3.3` | `get-terminal-stderr` |
| `wasi:cli/terminal-stdin@0.3.3` | `get-terminal-stdin` |
| `wasi:cli/terminal-stdout@0.3.3` | `get-terminal-stdout` |
| `wasi:clocks/monotonic-clock@0.3.3` | `now`, `get-resolution`, `wait-until`, `wait-for` |
| `wasi:clocks/system-clock@0.3.3` | `now`, `get-resolution` |
| `wasi:filesystem/preopens@0.3.3` | `get-directories` |
| `wasi:filesystem/types@0.3.3` | `descriptor.read-via-stream`, `descriptor.write-via-stream`, `descriptor.append-via-stream`, `descriptor.advise`, `descriptor.sync-data`, `descriptor.get-flags`, `descriptor.get-type`, `descriptor.set-size`, `descriptor.set-times`, `descriptor.read-directory`, `descriptor.sync`, `descriptor.create-directory-at`, `descriptor.stat`, `descriptor.stat-at`, `descriptor.set-times-at`, `descriptor.link-at`, `descriptor.open-at`, `descriptor.readlink-at`, `descriptor.remove-directory-at`, `descriptor.rename-at`, `descriptor.symlink-at`, `descriptor.unlink-file-at`, `descriptor.is-same-object`, `descriptor.metadata-hash`, `descriptor.metadata-hash-at` |
| `wasi:http/client@0.3.3` | `send` |
| `wasi:http/handler@0.3.3` | `handle` |
| `wasi:http/types@0.3.3` | `fields.constructor`, `fields.from-list`, `fields.get`, `fields.has`, `fields.set`, `fields.delete`, `fields.get-and-delete`, `fields.append`, `fields.copy-all`, `fields.clone`, `request.new`, `request.get-method`, `request.set-method`, `request.get-path-with-query`, `request.set-path-with-query`, `request.get-scheme`, `request.set-scheme`, `request.get-authority`, `request.set-authority`, `request.get-options`, `request.get-headers`, `request.consume-body`, `request-options.constructor`, `request-options.get-connect-timeout`, `request-options.set-connect-timeout`, `request-options.get-first-byte-timeout`, `request-options.set-first-byte-timeout`, `request-options.get-between-bytes-timeout`, `request-options.set-between-bytes-timeout`, `request-options.clone`, `response.new`, `response.get-status-code`, `response.set-status-code`, `response.get-headers`, `response.consume-body` |
| `wasi:random/insecure@0.3.3` | `get-insecure-random-bytes`, `get-insecure-random-u64` |
| `wasi:random/insecure-seed@0.3.3` | `get-insecure-seed` |
| `wasi:random/random@0.3.3` | `get-random-bytes`, `get-random-u64` |
| `wasi:sockets/ip-name-lookup@0.3.3` | `resolve-addresses` |
| `wasi:sockets/types@0.3.3` | `tcp-socket.create`, `tcp-socket.bind`, `tcp-socket.connect`, `tcp-socket.listen`, `tcp-socket.send`, `tcp-socket.receive`, `tcp-socket.get-local-address`, `tcp-socket.get-remote-address`, `tcp-socket.get-is-listening`, `tcp-socket.get-address-family`, `tcp-socket.set-listen-backlog-size`, `tcp-socket.get-keep-alive-enabled`, `tcp-socket.set-keep-alive-enabled`, `tcp-socket.get-keep-alive-idle-time`, `tcp-socket.set-keep-alive-idle-time`, `tcp-socket.get-keep-alive-interval`, `tcp-socket.set-keep-alive-interval`, `tcp-socket.get-keep-alive-count`, `tcp-socket.set-keep-alive-count`, `tcp-socket.get-hop-limit`, `tcp-socket.set-hop-limit`, `tcp-socket.get-receive-buffer-size`, `tcp-socket.set-receive-buffer-size`, `tcp-socket.get-send-buffer-size`, `tcp-socket.set-send-buffer-size`, `udp-socket.create`, `udp-socket.bind`, `udp-socket.connect`, `udp-socket.disconnect`, `udp-socket.send`, `udp-socket.receive`, `udp-socket.get-local-address`, `udp-socket.get-remote-address`, `udp-socket.get-address-family`, `udp-socket.get-unicast-hop-limit`, `udp-socket.set-unicast-hop-limit`, `udp-socket.get-receive-buffer-size`, `udp-socket.set-receive-buffer-size`, `udp-socket.get-send-buffer-size`, `udp-socket.set-send-buffer-size` |
<!-- wasi-functions:end -->
