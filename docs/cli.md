# The command-line tool

`isoline` is a thin client of the library. This page is the reference of its verbs: `compile` and `disassemble`
convert between WebAssembly text and binary, `aot` compiles a module to an object, and `run` runs a module or an
object. `aot` and `run` use the compiled engine, and `run` keeps what it compiles in the [cache](cache.md). The
build makes the tool at `out/<preset>/src/isoline/cli/isoline`.

<!-- command: examples/website/commands/cli.sh#verbs -->
```sh
isoline compile app.wat -o app.wasm       # text to a binary
isoline disassemble app.wasm -o app.wat   # a binary to text
isoline aot app.wasm -o app.isoline       # compile once, to an object sealed under the per-user key
isoline run app.isoline                   # load that code: no compile; runs _start
isoline run app.wasm                      # compile and cache the first time, load from the cache after
isoline run app.wasm --invoke add 2 3     # call an export with arguments, print its results
isoline run app.wasm --no-cache           # neither read nor write the cache
```

## Every verb

The verbs, and the options each takes, as the tool's own rows (`cli::Verbs`) say; `isoline help` prints the same:

<!-- cli-verbs:begin -->
| Verb | What it does | Options |
| --- | --- | --- |
| `compile` | Compiles a text module (.wat) to a binary (.wasm). | `--output`, `--features` |
| `disassemble` | Writes a binary (.wasm) as text (.wat). | `--output`, `--features` |
| `run` | Runs a module (.wasm, .wat) or an object (.isoline): calls its _start, or the export --invoke names; or runs a wasi:cli/command component with the grants given. | `--engine`, `--bounds`, `--mode`, `--cpu-features`, `--features`, `--invoke`, `--no-cache`, `--cache-dir`, `--cache-max-bytes`, `--dir`, `--read-only-dir`, `--env`, `--cwd`, `--wasi-call-log`, `--prepare-only`, `--allow-connect`, `--allow-bind`, `--allow-listen`, `--allow-lookup`, `--inherit-network`, `--tls-trust` |
| `aot` | Compiles a core module (.wasm) to an object (.isoline) that run loads without compiling. | `--output`, `--engine`, `--bounds`, `--mode`, `--cpu-features`, `--features` |
| `serve` | Serves a wasi:http/service component over HTTP, a store per request, until interrupted. | `--engine`, `--bounds`, `--mode`, `--cpu-features`, `--features`, `--dir`, `--read-only-dir`, `--env`, `--cwd`, `--wasi-call-log`, `--allow-connect`, `--allow-bind`, `--allow-listen`, `--allow-lookup`, `--inherit-network`, `--tls-trust`, `--listen`, `--max-connections`, `--drain-timeout`, `--max-concurrent-requests`, `--max-queued-requests`, `--request-timeout`, `--post-response-grace`, `--memory-budget` |
| `debug` | Serves an editor over the Debug Adapter Protocol, on standard input and output: the editor starts it and names the module or component to debug. | `--log` |
<!-- cli-verbs:end -->

## `compile` and `disassemble`

`compile` decodes and validates what it compiles; `disassemble` writes any module that decodes, valid or not.
Both take components too: `compile` reads component text and validates the component under the WASI 0.3 features,
and `disassemble` writes a component's text, its core modules nested.

The inputs are bounded by the text format's published limits (`text::TextLimits`, see
[docs/conformance.md](conformance.md#text-format-limits)): `compile` reads at most 1 GiB of text, nested at most
10 000 lists deep, and refuses a module whose binary would pass 64 MiB; `disassemble` reads at most 64 MiB of
binary and writes at most 1 GiB of text, so that what it writes reads back. Past a limit the run is refused,
having held about the limit, never the whole input.

## `aot <input> -o <output> [options]`

Compiles one core module (a `.wasm`, or a `.wat` compiled first) with the compiled engine, its only engine,
and writes an object that `run` loads without compiling. The object records the engine it was made for (its
identity: features, mode, bounds checking, target architecture and CPU features), is sealed under the
per-user key, and runs only where that key is held and that build of `isoline` runs: an object is not a
portable executable. A cross-target `aot` is refused for that reason.

- `-o`, `--output <file>`: where to write it; required. It is written atomically, and a terminal is refused.
- `--engine compiled`: the only engine with objects. `interpreter` and `reference` are a command-line error
  (exit 125).
- `--bounds explicit|guard-pages` (default `explicit`), `--mode production|deterministic` (default
  `production`), `--cpu-features native|baseline` (default `native`), `--features all|wasm3` (default `all`):
  the engine the object is made for. `baseline` is the object that runs on any CPU of its architecture;
  `native` uses this CPU's features.

A component, an object, and a module whose object would pass 256 MiB are refused (exit 126). The key is
created on first use, only once a module has compiled.

## `run <input> [options] [-- arguments]`

Runs a module (`.wasm` or `.wat`) or an object (`.isoline`), calling `_start` (taking and returning nothing)
unless `--invoke <export>` names another. A module that exports `_initialize`, without parameters and results, and
no `_start` is a WASI reactor: `_initialize` is called once before the invoked export, and its trap ends the run as
the export's does. The options `--engine`, `--bounds`, `--mode`, `--cpu-features` and
`--features` are `aot`'s, with `--engine`'s default the compiled engine where the host has a code generator and
the interpreter elsewhere. `reference` is the specification's semantics, and the slowest.

The arguments after the export's name are its parameters, written as the text format writes constants: integers
in decimal or `0x` hexadecimal, signed or unsigned within their type's range (`-1` and `4294967295` are the same
i32), floats in decimal or hexadecimal, `inf`, `nan` and `nan:0x…`; a `v128` or reference parameter cannot be
given. An argument that starts with `-` follows a `--`: `isoline run app.wasm --invoke f -- -1`. The results
print one per line: integers in signed decimal, floats in the shortest decimal that reads back (`nan:0x…` for a
NaN of another payload than the canonical one), a `v128` as `i32x4 a b c d`, a reference as `ref.null`,
`ref.func`, `ref.extern` or `ref.exn`. A trap ends the run with `app.wasm: trap: <message>` and its own exit
status.

The store is fitted to the thread that runs it: where the thread's stack holds fewer nested calls between the
guest and the host than the store's default limit (a debug build on Windows' 1 MiB main thread), the store takes
the lower limit rather than being refused.

- **A module** on the compiled engine goes through the cache: the key is the module's hash, the engine's
  identity, this build and the key's holder, so a changed module, option, CPU feature a lowering reads, or build misses and
  compiles again. A hit loads the stored code without compiling; a miss compiles, stores and runs. `run`
  compiles at most one module, before any guest code runs.
- **An object** is run on the engine it records. The engine, mode, bounds and CPU features come from the
  object, and an option that disagrees (`--bounds explicit` for an object made with guard pages) is a
  command-line error (exit 125). Whether the host can run the object (its architecture, ABI, page size and
  CPU features) is checked before an engine is built; an object that fails any check, or was made under
  another key or by another build, or is damaged, is refused with exit 126 and says why, and every such
  refusal advises recompiling ("recompile it from the .wasm"; for another key, "made with another key:
  recompile it from the .wasm").
- **The interpreters** (`--engine interpreter|reference`) never touch the key or the cache.
- A module that imports anything is refused before it is compiled: `run` provides no host functions yet.
  An object that imports is refused the same way (exit 126, with the same words), once it has verified and
  loaded, since `aot` seals any module.
- **A component** (binary or text) runs as a `wasi:cli/command` with WASI 0.3.2: see below.
- Cache options: `--no-cache` neither reads nor writes; `--cache-dir <path>` names another directory (a
  relative path is taken below the working directory; a missing last component is created owner-only);
  `--cache-max-bytes <n>` is the size past which the least recently used entries go (default 268435456, 256
  MiB; at least 1). A cache that cannot be opened or written costs one `warning:` line, never the run. That
  includes a cache directory that is, or contains, the key directory (also by a link or a `..`): it is
  refused, and the run goes on uncached.

### Components: `wasi:cli/command`

`isoline run app.wasm [grants] [-- arguments]` instantiates a component over the WASI 0.3.2 host (wasi:cli,
wasi:clocks, wasi:random, wasi:filesystem, wasi:sockets and wasi:http, every network operation denied unless
granted, see [Network grants](#network-grants)) and calls its
`wasi:cli/run@0.3.2#run`, or that of any semver-compatible 0.3 release the component was built against (the WASI 0.2.9 interfaces `wasm32-wasip3` toolchains still link are served too, and
`wasi:cli/run@0.2.0` is never called: [wasi.md](wasi.md) has what is implemented and the permission model). A
component gets its arguments (the first is the component file's name, without its directory), the standard
streams, the clocks and randomness, and **nothing else unless granted**:

| Option | Grants |
| --- | --- |
| `--dir HOST[::GUEST]` | the directory HOST, read-write, as GUEST (by default the same path); repeatable |
| `--read-only-dir HOST[::GUEST]` | the directory HOST, read-only; repeatable |
| `--env NAME[=VALUE]` | the variable NAME with VALUE, or with the tool's own value (none if it has none); repeatable |
| `--cwd GUEST` | the initial working directory the component is told |

Every path a component opens resolves beneath one of its granted directories, by the opened handles. No grant
may be, contain or lie inside the directory that holds the tool's key (`cache.key`, see below), through a
symbolic link on either path too, and with `--read-only-dir` as with `--dir`: such a grant is refused with exit
125, naming the grant, the key directory and the reason. The key directory is created before any grant is
checked, under `--no-cache` too. `--invoke` is refused for a component (126); so is a component without
`wasi:cli/run` (126, "not a wasi:cli/command component"; a component that exports `wasi:http/handler` instead is told to use
`isoline serve`) and one importing what this build does not provide (126, naming the import). `--prepare-only` loads the component (decodes, validates and compiles its core modules)
and exits 0: it parses the grants but opens none, does not instantiate (an import this build lacks is not yet
found), and runs nothing; as components are not cached yet, it warms nothing for the next run.
`--wasi-call-log FILE` writes every WASI function the component reached to FILE, one `<path> import|export`
per line.

A component may have threads of its own, the component model's threading built-ins (`thread.new-indirect` and
the others); what `serve` does with them is told [there](#threads-in-a-service). The run ends with the result of the
component's `run`: threads that still have work then do not finish it. What they would have printed is missing, a trap
they would have come to is not reported, and a breakpoint there is not reached. A program that needs their work waits
for them before it returns.

The component's exit status passes through: `exit(ok)` is 0, `exit(err)` 1, `exit-with-code(n)` n, `run`
returning `ok` 0 and `err` 1, unchanged even in the tool's band of 125 to 127 (see [Exit status](#exit-status)). A
trap is 134 on every OS, and a failure of the host (not the guest) 125 with an `isoline: host failure: …` line.
Standard output and error are written through, never buffered by the tool, and a write to a closed pipe
(`isoline run app.wasm | head -c1`) is the component's `pipe` error, not the tool's death by SIGPIPE: the tool
ignores SIGPIPE. Components' core modules are compiled on every run: they do not go through the cache yet.

### Network grants

A component reaches the network only as its command line allows, row by row; with no flag, every connect, bind,
listen and name lookup is denied (wasi:sockets answers `access-denied`, wasi:http `destination-IP-prohibited` or a
`DNS-error`). The same flags apply to `run` and to the guest side of `serve`:

| Option | Allows |
| --- | --- |
| `--allow-connect ADDRESS[/PREFIX]:PORT[-PORT]` | TCP and UDP connects, UDP sends and HTTP requests to those addresses and ports; repeatable |
| `--allow-bind ADDRESS[/PREFIX]:PORT[-PORT]` | binding a socket there (the implicit bind of an unbound listen too); repeatable |
| `--allow-listen ADDRESS[/PREFIX]:PORT[-PORT]` | listening there, on the address the socket is bound to; repeatable |
| `--allow-lookup NAME\|*.SUFFIX\|*` | looking up the name, every name below the suffix, or every name; repeatable |
| `--inherit-network` | everything, as the tool itself could |
| `--tls-trust system\|FILE` | what `https` trusts: the system's store (the default) or a PEM file; never nothing |

An address is an IPv4 address, an IPv6 one in brackets (`[::1]`, `[2001:db8::]/32`) or `*`; a port is a number, a
range or `*`. Rules are checked on the resolved address at the moment of the operation, never on a name. A build
without TLS (`ISOLINE_WITH_TLS` off, the default) answers an `https` request with `configuration-error`. With TLS,
every `https` connection is TLS 1.2 or later and verified for the host the request named (an IP literal by its
certificate's IP address); a `--tls-trust` file that cannot be read or holds no certificate ends the run or serve
with exit 125, naming the file: trust never falls back to nothing.

## `serve <input> [options]`

`isoline serve app.wasm --listen 127.0.0.1:8080` serves a `wasi:http/service` component: it loads the component
once, listens, and answers each request with a store of its own (a fresh instance, its grants opened anew), calling
its `wasi:http/handler@0.3.2#handle` (or a semver-compatible release's) and streaming the response as the component writes it. The first line on
standard error is `isoline: serving http://ADDRESS:PORT/`, with the port the system picked for `:0`. The guest side
takes `run`'s grants (`--dir`, `--read-only-dir`, `--env`, `--cwd`), its network grants and `--wasi-call-log`, and
its standard input is at its end. A component without a `wasi:http/handler` export is refused (126, "not a
wasi:http/service component"); an address that cannot be listened on is 125. A trap before the response head is a
500 for that request alone; one after it aborts the connection.

| Option | Default | Meaning |
| --- | --- | --- |
| `--listen ADDRESS:PORT` | `127.0.0.1:8080` | where to accept connections; port 0 picks a free one |
| `--max-connections COUNT` | 1024 | connections held at once; a further one waits, unaccepted |
| `--drain-timeout DURATION` | `10s` | how long requests in flight may finish once asked to stop (`ms`, `s`, `m`) |
| `--max-concurrent-requests COUNT` | 256 | requests that hold a store at once; a further one waits in the queue |
| `--max-queued-requests COUNT` | 1024 | requests that may wait for a store, each at most the head timeout (10 s); a further one is answered 503 |
| `--request-timeout DURATION` | `30s` | a request's deadline: its store is interrupted past it (a 500 before the head, an aborted connection after) |
| `--post-response-grace DURATION` | `1s` | how long a store runs on after its response's body ended, for the guest's tasks that outlive `handle` |
| `--memory-budget BYTES` | `4GiB` | what the live stores may take together, each counted at its worst case (`B`, `KiB`, `MiB`, `GiB`) |

Every request's store is held to serve's own limits: 16 fibers, 64 MiB of memory over all its memories (whatever they
declare), 1,000,000 table elements and 262,144 stack values (`maxStackValues`), which the calls in progress of all its
threads share. A call costs its function's parameters, locals and most operands, and one or a few more; the one past
the limit traps, and the request is answered 500. A guest that needs more than its store may have of the other parts
of a request ([below](#the-memory-of-a-request)) ends the same way. That is room for the 10,000 nested calls a store
allows (`maxCallDepth`) of functions of up to about 20 locals; compiled code in the default mode reaches the end of
its 1 MiB native stack first. A request is admitted while fewer than `--max-concurrent-requests` hold a store and the
worst cases fit `--memory-budget` ([below](#the-memory-of-a-request)), and holds its slot until its store is
destroyed. The request deadline and the grace are kept by a thread of the tool's own, because a guest spinning on the
serve's one loop thread stops everything else that runs there: past either, the store is interrupted. A deadline
counts only the time its store could run: while one store holds the loop's thread for 10 ms or more, the other stores'
deadlines stand still.

SIGINT or SIGTERM (Ctrl-C, Ctrl-Break or a closed console on Windows) stops the serve: it stops accepting, closes
idle keep-alive connections at once and gives what is in flight `--drain-timeout` to finish: the requests, those that
still wait for a store among them, and the stores that run on after their response. A connection closes once its
response is written. At the timeout the serve closes the connections left, refuses the requests that still wait and
interrupts the stores left, whatever deadline or grace they had. Only a guest that holds the serve's one thread at that
moment is interrupted first, as nothing else can run until it is. A response that a proxy forwards ends with its store:
the serve does not wait for the server it comes from, and closes that connection. Once all are gone it writes the call
log and exits 0, saying so on standard error.

The stop is heard on the serve's one loop thread. A guest that is spinning when it comes delays it until that guest's own
request deadline or grace interrupts it, and the drain timeout counts from there.

### The memory of a request

What `--memory-budget` counts for each request is the most its store may take. The second line on standard error says
how much that is and how many requests fit. It is the sum of:

| Part | Bytes |
| --- | --- |
| Memories | 64 MiB |
| Tables | 1,000,000 elements of 16 bytes: 15.3 MiB |
| The stacks of 16 fibers, whole | the host's part, 1 MiB each (more in a debug build's deterministic mode); with `--engine compiled` also the guest's: 1 MiB each, or what the deterministic mode needs for the limits above |
| Calls in progress, with `--engine interpreter` or `reference` | their most, on the heap ([interpreter.md](interpreter.md#calls-frames-and-the-slot-stack)) |
| Live component values: the strings, lists, streams and futures the host holds for the guest, and the arguments of its calls to the host until each is done, also where it was cancelled | 16 MiB (`maxLiveValueBytes`) |
| Handles, and what the host keeps for each | 16,384 handles (`maxHandles`) in at most 1,000 component instances (`maxComponentInstances`): 8 MiB |
| wasi:http fields, requests and responses, those a client or a server sent among them | 4 MiB (`maxHttpHostBytes`) |
| What the host holds of the guest's streams: the chunks it took from the guest or read for it, and what moves them | 1 MiB (`maxStreamHostBytes`): 128 streams at once in any case, or 64 HTTP bodies, seven of them with a whole chunk of 64 KiB, the others with smaller ones |
| Output that WASI 0.2.9's interfaces queue on standard output and error | 64 KiB each (`maxOutputBacklog`): 0.3 MiB with what the queue takes |
| The component's own instances: their functions, globals, types, exports and element segments, and what the component model keeps of them | what they take, at most 64 MiB (`maxInstanceBytes`) |
| The room the store's lists of all these have to grow | 0.2 MiB, whatever the component |
| The GC heap, for a component with a core module that has a struct or an array type | 64 MiB (`maxGcHeapBytes`), of which a guest can use half: a collection copies what lives |
| Exceptions, for a component with a core module that has a tag | 65,536 exceptions with as many values together (`maxExceptionValues`): 10.7 MiB |

The last two are known once the component is loaded, so a service that uses neither does not pay for them. What the
instances take is measured before the serve listens, in a first store that is made and dropped: every request's store
instantiates the same and so takes the same. It is an upper bound made of fixed figures for each item
([embedding.md](embedding.md#limits)), far below 1 MiB for a small service. Mostly it follows the size of the
component, but a component may instantiate one core module many times, and then it is many times that. A component whose
instances would take more than 64 MiB is refused (exit 126), and one that takes a request past `--memory-budget` is
refused as any budget below one request is (exit 125), both before the serve listens.

A chunk may outlive its request, when a peer or the reader of the serve's standard output stands still, and so may the
arguments of a call to the host that waits for a file. Such a rest holds no place among the requests then, and the serve
does not wait for it when it stops, but it counts against the budget by its own size until it is gone.

In a release build on x86-64 that is, with the default budget of 4 GiB:

| Engine and mode | A plain service | One with GC | One with exceptions |
| --- | --- | --- | --- |
| `compiled` | 141 MiB, 29 at once | 205 MiB, 20 | 151 MiB, 27 |
| `compiled`, `--mode deterministic` | 392 MiB, 10 | 456 MiB, 8 | 402 MiB, 10 |
| `interpreter`, either mode | 210 MiB, 19 | 274 MiB, 14 | 220 MiB, 18 |
| `reference` | 197 MiB, 20 | 261 MiB, 15 | 207 MiB, 19 |

Not in the count is what a memory or a table takes while it grows: the old storage beside the new until it is copied,
up to 64 MiB, for one request at a time, and address space reserved ahead of use, up to as much again. Nor are the
shadow stacks of the fibers where the system enforces them (Intel CET), as much address space as their stacks. With
`--allow-connect`, the connections of the client are not in it either: at most 256 for all requests together, each
with a read buffer of 64 KiB, the head it sends, up to 64 KiB more, and the trailers of its body, as much again. With
`--allow-bind`, a UDP socket that has received keeps a buffer of 64 KiB, and a request may have 1,024 sockets
(`maxSockets`): up to 64 MiB. Left out too are the trailers of the response while they are sent, up to 64 KiB, the
objects of the store itself and of its WASI context, and one for each function the component imports: small, and nothing
a guest can add to. The component itself, its code and its data, is held once for the whole serve.

Two more parts are not in the count, and have a bound of their own:

- **What is behind a guest's handles**: the host's object for a field list, a descriptor or a socket, and the frame and
  the timer of an asynchronous host call in progress. There is at most one for each of the request's 16,384 handles
  (`maxHandles`); by estimate, not by measurement, that is some tens of MiB at most, without the buffers of UDP
  sockets above. The handles' row counts the handles themselves, and the bytes of wasi:http's objects have their own
  row.
- **The server's side**: each connection has a read buffer of 64 KiB and the head of its request, up to 64 KiB, also
  while the request waits in the queue. With the 1,024 connections of `--max-connections` that is 128 MiB at most, for
  the whole serve; a lower `--max-connections` lowers it.

### Threads in a service

A service's component may start threads of its own (`thread.new-indirect`). They belong to the request that started
them:

- **How many.** A request has at most 16 threads at once, the one its `handle` runs on among them: a handler may have
  15 others, whether they run, wait or were never started. A thread that ended makes room for another. One more traps,
  and the request is answered 500 (or its connection aborted, after the response head).
- **After the response.** Threads may go on for `--post-response-grace` once the response's body has ended. The store
  goes as soon as the last of them ends, or else when the grace is over: whatever a thread is doing or waiting for
  then is cut off, without a word. A service that needs a thread's work waits for it before it ends the response. An
  answer without a body of the guest's (an error, a 500) has no grace.
- **A thread that spins** without yielding is ended by `--request-timeout` before the response has ended, and by the
  grace after it. Until then no other request is served, as the serve has one thread for them all.
- **A trap** in any thread is the request's: a 500 before the response head, an aborted connection after it.
- **Between requests** nothing is shared: each has a store and an instance of its own.

How the request arrives differs per OS (core-cpp's `core::net::makeTerminationRequests`, set up before anything
else, so a request that arrives while the component loads is kept):

| OS | Requests | How |
| --- | --- | --- |
| Linux, macOS, FreeBSD | SIGINT, SIGTERM | a `sigaction` handler writing to a self-pipe the loop watches: correct whichever thread the kernel picks. A serve that cannot claim both signals (something else handles them) exits 125 |
| Windows | Ctrl-C, Ctrl-Break, closing the console, logging off, shutting down | a console control handler; for a close, the handler holds Windows' thread until the serve has drained (within the few seconds Windows grants) |

Windows has no SIGTERM to send another process: `TerminateProcess` ends the serve at once, with no drain, exit 1.
To stop a serve gracefully from a script there, start it in a process group of its own and send it Ctrl-Break
(`GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid)`); Ctrl-C would reach every process on the console.

## `debug [--log FILE]`

An editor starts `isoline debug` and talks to it over its standard input and output. It takes no file: the program comes
with the editor's `launch` request. It writes nothing but the protocol to standard output; what it says of itself goes
to standard error, or to `--log`. [debugging.md](debugging.md) says how to set up an editor, and lists the launch keys.

## Inputs, outputs and diagnostics

`-` names standard input as the input and standard output as the output; `compile` refuses to write a binary to a
terminal, and both verbs refuse an output that names their input. Options may come before or after the input.
`--features wasm3` accepts WebAssembly 3.0 alone; the default, `--features all`, also accepts every proposal
Isoline implements.

Diagnostics go to standard error, one line each, as `app.wat:3:7: error: …` for text, `app.wasm: error at offset
0x1f: …` for a binary, and `app.wat: error: function 0, instruction 2: …` for a module that does not validate.

An option's name is an option even without its dashes (`o`, `output`, `features`), so an input of that name
follows `--`: `isoline compile -o out.wasm -- output`. A `--` ends the options, so nothing but `run`'s arguments
may follow the input after it. On Windows the tool takes its command line in UTF-16 and reads it as UTF-8, so a
path of any characters can be named, whatever the ANSI code page.

The output is written atomically: to a new file beside it, which replaces it only once it is whole and on the
disk, so a run that fails leaves an existing output as it was. The new file keeps the mode of the file it
replaces. A device such as `/dev/null` is written in place. A symbolic link is replaced itself, by a file of the
mode of the file it named, which is left untouched.

An input is opened as you named it, every symbolic link on its path followed, and read only when what it opens is
a regular file, decided on the opened file itself: a directory, a FIFO or a device named as the input is refused
at once. Standard input, `-`, may be a pipe.

## Every option

Every option, the values it accepts, its default and the verbs that take it, from the tool's option rows
(`cli::VerbOptions`). An option a verb does not take is a command-line error (exit 125):

<!-- cli-options:begin -->
| Option | Values | Default | Verbs | What it does |
| --- | --- | --- | --- | --- |
| `-o FILE`, `--output FILE` | any | none | `compile`, `disassemble`, `aot` | Where to write the result; - is standard output. Required. |
| `--features SET` | `all`, `wasm3` | `all` | `compile`, `disassemble`, `run`, `aot`, `serve` | The proposals the input may use: all (the default) or wasm3. |
| `--engine ENGINE` | `compiled`, `interpreter`, `reference` | none | `run`, `aot`, `serve` | The engine: compiled (the default where the host has a code generator), interpreter or reference. |
| `--bounds BOUNDS` | `explicit`, `guard-pages` | `explicit` | `run`, `aot`, `serve` | How memory accesses are checked: explicit (the default) or guard-pages. |
| `--mode MODE` | `production`, `deterministic` | `production` | `run`, `aot`, `serve` | How the input runs: production (the default) or deterministic. |
| `--cpu-features CPU` | `native`, `baseline` | `native` | `run`, `aot`, `serve` | The CPU features compiled code may use: native (the default, this host's) or baseline. |
| `--invoke EXPORT` | any | `_start` | `run` | The export to call: _start by default. |
| `--no-cache` | none: a flag | none | `run` | Neither reads nor writes the cache. |
| `--cache-dir DIRECTORY` | any | none | `run` | The cache's directory, instead of the user's cache directory. |
| `--cache-max-bytes BYTES` | any | `268435456` | `run` | The most bytes the cache holds: 268435456 (256 MiB) by default; at least 1, --no-cache turns the cache off. |
| `--dir HOST[::GUEST]` | any | none | `run`, `serve` | Grants a component the directory HOST, read-write, as GUEST (by default, the same path). Repeatable. |
| `--read-only-dir HOST[::GUEST]` | any | none | `run`, `serve` | Grants a component the directory HOST, read-only, as GUEST. Repeatable. |
| `--env NAME[=VALUE]` | any | none | `run`, `serve` | Passes a component the variable NAME, with VALUE, or the tool's own value. Repeatable. |
| `--cwd GUEST` | any | none | `run`, `serve` | A component's initial working directory, by its guest path: none by default. |
| `--wasi-call-log FILE` | any | none | `run`, `serve` | Writes every WASI function a component reached to FILE, one per line (diagnostics). |
| `--prepare-only` | none: a flag | none | `run` | Loads a component and exits, running nothing. |
| `--allow-connect ADDRESS[/PREFIX]:PORT[-PORT]` | any | none | `run`, `serve` | Lets a component connect to the addresses and ports given (* for any): TCP, UDP and HTTP. Repeatable. |
| `--allow-bind ADDRESS[/PREFIX]:PORT[-PORT]` | any | none | `run`, `serve` | Lets a component bind a socket to the addresses and ports given. Repeatable. |
| `--allow-listen ADDRESS[/PREFIX]:PORT[-PORT]` | any | none | `run`, `serve` | Lets a component listen on the addresses and ports given. Repeatable. |
| `--allow-lookup NAME\|*.SUFFIX\|*` | any | none | `run`, `serve` | Lets a component look up the name, every name below the suffix, or every name. Repeatable. |
| `--inherit-network` | none: a flag | none | `run`, `serve` | Lets a component connect, bind, listen and look up anything, as the tool could. |
| `--tls-trust system\|FILE` | any | `system` | `run`, `serve` | What a component's TLS connections trust: the system's store (the default) or the certificates of a PEM file. Never nothing. |
| `--listen ADDRESS:PORT` | any | `127.0.0.1:8080` | `serve` | Where serve accepts connections: 127.0.0.1:8080 by default; port 0 picks a free one. |
| `--max-connections COUNT` | any | `1024` | `serve` | The connections serve holds at once: 1024 by default; a further one waits to be accepted. |
| `--drain-timeout DURATION` | any | `10s` | `serve` | How long serve lets its requests finish once asked to stop: 10s by default (ms, s or m). |
| `--max-concurrent-requests COUNT` | any | `256` | `serve` | The requests serve gives a store at once: 256 by default; a further one waits in the queue. |
| `--max-queued-requests COUNT` | any | `1024` | `serve` | The requests that may wait for a store: 1024 by default; a further one is answered 503. |
| `--request-timeout DURATION` | any | `30s` | `serve` | A request's deadline: 30s by default; its store is interrupted past it. |
| `--post-response-grace DURATION` | any | `1s` | `serve` | How long a store runs on after its response ended: 1s by default; then it goes. |
| `--memory-budget BYTES` | any | `4GiB` | `serve` | The memory serve's stores may take together, each counted at its worst case: 4GiB by default (B, KiB, MiB or GiB). |
| `--log FILE` | any | none | `debug` | Where debug writes how its session ended, once it has: standard error by default, and then only what went wrong. Not standard output, which is the client's. |
<!-- cli-options:end -->

## Where the key and the cache live

| OS | Key (`cache.key`) | Cache |
| --- | --- | --- |
| Linux, FreeBSD | `$XDG_CONFIG_HOME/isoline`, else `~/.config/isoline` | `$XDG_CACHE_HOME/isoline`, else `~/.cache/isoline` |
| macOS | as Linux | `$XDG_CACHE_HOME/isoline` if set, else `~/Library/Caches/isoline` |
| Windows | `%LOCALAPPDATA%\isoline\key` | `%LOCALAPPDATA%\isoline\cache` |

A key that others can read or write, or that another user owns, is refused with its path and the reason; it
is never repaired. Deleting the key rotates it: the next use creates a new one, the entries made with the old
one are never looked up again (they stay until the size limit evicts them), and old objects are refused and
must be made again. [cache.md](cache.md#key-custody) has the details and the threat model.

## Exit status

The tool's own failures live in a band of their own, 125 to 127 (docker's convention), so that the codes
below the band are free for a component's own exit status. A guest that traps ends `run` with status 134 on
every OS (wasmtime's Unix value; wasmtime exits 3 on Windows, Isoline does not). A component's own exit status
passes through unchanged, 125 to 127 included: so a status in the band is not proof of a tool failure, and
neither is an `isoline:` line on standard error, which a guest can write as well; the exit code together with
the table below decides. A failure of the cache inside `run` never changes the exit status: it is one warning
and the run goes on uncached.

The table is generated from the tool's own refusal rows (`cli::Refusals`) and checked against them by the
lint `cache-doc-current`:

<!-- cli-exit-codes:begin -->
| Status | Refusal |
| --- | --- |
| 0 | none: the verb did what was asked |
| 125 | the command line is wrong |
| 125 | the output names the input |
| 125 | a binary would be written to a terminal |
| 125 | the input cannot be read |
| 125 | the output cannot be written |
| 125 | the host ran out of memory |
| 125 | the tool failed unexpectedly |
| 125 | the export cannot be called as asked |
| 126 | the input is too large |
| 126 | the text is malformed |
| 126 | the binary is malformed |
| 126 | the module is invalid |
| 126 | the module's text would be too large |
| 126 | a page size the text format cannot say |
| 126 | the engine cannot run the module |
| 126 | the input is a component, which aot does not take and run does not --invoke |
| 126 | the module or component imports what run does not provide |
| 127 | the input does not exist |
| 134 | the guest trapped |
| 126 | the input is an object, which aot does not take |
| 125 | the per-user key cannot be opened or is exposed |
| 126 | the module compiles to an object larger than an object may be |
| 126 | the component is not a wasi:cli/command component |
| 125 | a granted directory cannot be opened or holds the key |
| 125 | the WASI host failed |
| 126 | the component is not a wasi:http/service component, which serve runs |
| 125 | serve cannot listen on the address given |
<!-- cli-exit-codes:end -->

The tool used to exit with 1 for a rejected input and 2 for a usage or I/O error; those are 126 and 125 now,
and a missing input file is 127.
