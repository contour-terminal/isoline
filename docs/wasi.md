# WASI

Isoline's WASI host (`isoline::wasi`, `src/isoline/wasi/`) implements WASI 0.3, pinned to the WIT of the `v0.3.2`
tag (pins and the suite's results: [conformance.md](conformance.md#wasi)). `isoline run` serves it to a
`wasi:cli/command` component ([cli.md](cli.md#components-wasiclicommand)), `isoline serve` a `wasi:http/service`
one ([cli.md](cli.md#serve-input-options)); an application serves it to its own
stores through `WasiHost` ([embedding.md](embedding.md#the-wasi-host)). This page says what the host implements, what
a guest is allowed, and what it is told when something fails.

## What is implemented

The packages, the interfaces of each that have functions, and how many functions each binds, from the bound-function
manifest (`src/isoline/wasi/generated/BoundFunctions.cpp`; every function by name:
[`scripts/wasi-functions.py functions`](../scripts/wasi-functions.py)):

<!-- wasi-packages:begin -->
| Package | Interfaces with functions | Functions |
| --- | --- | --- |
| `wasi:cli@0.3.2` | `environment`, `exit`, `run` (export), `stderr`, `stdin`, `stdout`, `terminal-stderr`, `terminal-stdin`, `terminal-stdout` | 12 |
| `wasi:clocks@0.3.2` | `monotonic-clock`, `system-clock` | 6 |
| `wasi:filesystem@0.3.2` | `preopens`, `types` | 26 |
| `wasi:http@0.3.2` | `client`, `handler` (export and import), `types` | 38 |
| `wasi:random@0.3.2` | `insecure`, `insecure-seed`, `random` | 5 |
| `wasi:sockets@0.3.2` | `ip-name-lookup`, `types` | 41 |
| all |  | 128 |
<!-- wasi-packages:end -->

What each package does beyond its WIT:

- `wasi:cli`: standard output and error are written through, never buffered by the host; `types` declares only the
  error code.
- `wasi:clocks`: the monotonic clock is the event loop's; `timezone` is excluded (below).
- `wasi:random`: both sources are the system's secure source; the seed is drawn once per store.
- `wasi:filesystem`: every path beneath a granted directory (below).
- `wasi:sockets`: every operation checked by the network policy (below).
- `wasi:http`: over core-cpp's `core::http`, HTTP/1.1; `https` in a TLS build (below). `handler` is the export a
  service serves by, and an import only a middleware has.

All six packages are served, every function of them but the `@unstable` ones (below): 128 obligations, counting
`wasi:http/handler#handle` as an export and, for a middleware, an import. WASI 0.1 (preview 1) and WASI 0.2 are not
supported, with one exception: the
fourteen WASI 0.2.9 interfaces that `wasm32-wasip3` toolchains still link, served from the 0.3 host
([D13's exception](conformance.md#d13s-exception-the-wasi-02-interfaces-wasip3-toolchains-still-link): the list, how
each is served, and why `wasi:cli/run@0.2.0` is never called). The exception is no general WASI 0.2 support: any
other 0.2 import is refused, and a component exporting only `wasi:cli/run@0.2.x` is no command.

Every function the host binds is listed by the generator's `BoundFunctions` manifest, and each is reached by the
pinned wasi-testsuite or covered by a named unit test on every OS: the mechanical 100 % check
([conformance.md](conformance.md#the-mechanical-100-check-d11)).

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
| no network: every socket operation and lookup is `access-denied`, every HTTP request `destination-IP-prohibited` or a `DNS-error` | the WasiHost's network policy ([below](#the-network-policy)); `isoline run`'s and `serve`'s `--allow-*` flags ([cli.md](cli.md#network-grants)) |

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
- **HTTP goes through the same rows.** `wasi:http/client#send` dials through the policed connector
  (`policy::makePolicedConnector`): it resolves the authority's name through the policed resolver (so the lookup
  rules apply), checks `Connect` on each address (an IPv4-mapped one as its IPv4 address), and dials only admitted
  literals, one after another within the dial's one budget, so no second lookup can answer otherwise; TLS still
  verifies the name the request gave. A denied destination is `destination-IP-prohibited`, a denied lookup a
  `DNS-error` without `rcode` or `info-code`. The client and its connection pool are one per WasiHost, so a pooled
  connection never crosses policies.
- **Lookups are bounded process-wide.** At most `WasiLimits::maxInFlightLookups` lookups run at once, first in,
  first out, below the blocking pool's size, so stalled lookups never take every thread file I/O needs; a context
  holds at most `maxPendingLookups` lookups waiting or running.

`src/isoline/wasi/sockets/NetworkEscape_test.cpp` holds each of these to the operating system with probes the test
owns (a listener counting accepts, a datagram socket counting datagrams, a held port that a bind reaching the OS
would find in use), and `NetworkEscape.defaultRunGrants` holds the native services' default to refusing every
operation. One row needs a second loopback address, 127.0.0.2, which only Linux and Windows configure; macOS and
FreeBSD skip it.

## `wasi:sockets`

**Name lookup.** `resolve-addresses` answers an IP literal (plain, or IPv6 in brackets) as it is, without a lookup
and without the policy, as the WIT requires. A name is made ASCII first (core-cpp's UTS #46 ToASCII under its `wasi`
profile: nontransitional, the DNS length limits and the URL Standard's forbidden domain code points, so `_dmarc.x`
passes and a Unicode name reaches the resolver as Punycode; `invalid-argument` when it has none), then looked up
through the policed resolver. The answer is deduplicated in order and holds no IPv4-mapped address; an empty one is
`name-unresolvable`. A cancelled subtask stops its lookup.

**TCP** (`HostTcpSocket`) is one resource over a state machine, `TcpTransitionRows` (unbound, bound, connecting,
connected, listening, closed), each row quoting the WIT's error it answers:

- `bind`, `connect` and `listen` check their arguments before the policy and the OS (`AddressCheckRows`: the wrong
  family, an IPv4-mapped address, not unicast; as a remote also the unspecified address and port 0:
  `invalid-argument`). A failed, denied or cancelled connect leaves the socket `closed`.
- `listen` hands out a stream of `tcp-socket`s, one accept per guest read, so a listener whose guest never reads
  holds no accepted connection; a connection's failure before it is accepted is skipped (core-cpp's
  `AcceptErrorTable`). `set-listen-backlog-size` is clamped to `maxListenBacklog`, and is `invalid-state` while
  connecting or connected and `not-supported` once listening.
- `send` and `receive` are each callable **once per socket, ever** (WIT): a second `send`, or one on a socket not
  connected, gets a future of `invalid-state`; a second `receive` a closed stream and `invalid-state`. `receive`
  reads one chunk of at most `maxReadChunk` per guest read; the peer's FIN ends the stream and resolves its future
  `ok`, a reset `connection-reset`. A receive stream the guest drops retires its pending read at once.
- The fourteen option functions are `TcpOptionRows`, one row per WIT option pair over core-cpp's `SocketOption`:
  durations are the WIT's nanoseconds and the kernel's whole seconds (a setter rounds up), `0` is
  `invalid-argument` where the WIT says so, and a getter saturates to the WIT's type.

**UDP** (`HostUdpSocket`): `connect` on a connected socket disconnects first (Linux needs it; WIT);
`disconnect` while unconnected and `receive` on an unbound socket are `invalid-state`; `send(none)` unconnected,
and a send to another address than the connected one, are `invalid-argument`. Each datagram to an explicit remote
is a `Connect` check of its own: the host keeps no state per destination. core-cpp takes one send and one receive
in flight, so each direction is a first-in-first-out lane of at most `maxQueuedDatagramOperations`; one more is
`out-of-memory`, and a cancelled operation leaves its lane. TCP and UDP sockets count together against
`maxSockets` per context.

**Addresses.** An IPv6 address's flow info passes unchanged, in host order as core-cpp holds it (RFC 3493);
Wasmtime passes `sin6_flowinfo` raw, so a non-zero flow label reads differently there.

## `wasi:http`

The host (`isoline::wasi::http`, library `isoline::wasi_http`) is built over core-cpp's `core::http` (HTTP/1.1),
whose limits (`HttpLimits`: a 64 KiB head, 16 KiB per field, 100 fields, 16 KiB of trailers) bound a guest's own
fields as much as what a peer sends.

**Fields.** Names are case-insensitive and keep the case they were first given: a later `append` or `set` of the
same name takes the first entry's spelling. A name is an RFC 9110 token; a value is RFC 9110's field-value bytes
(SP, HTAB, VCHAR and obs-text), leading and trailing whitespace kept, and a head carries it trimmed. Every mutation
is validated before it applies. The forbidden names are WASI's, `ForbiddenFieldRows`: `connection`, `keep-alive`,
`proxy-authenticate`, `proxy-authorization`, `proxy-connection`, `transfer-encoding`, `upgrade`, `http2-settings`
and `host` (`forbidden`). A fields past `maxHeadBytes`, `maxFieldBytes` or `maxFields` is `size-exceeded`, the last
because each entry is a host object its bytes do not count. An immutable child (`get-headers`, trailers) shares the
data, not its parent, so it outlives the parent (and `consume-body`).

**`content-length` and framing.** `content-length` and `te` stay settable (the pinned suite's services set
`content-length`). A declared `content-length` becomes the body's known length and frames it by length, without
trailers then; a body short of it or past it fails with `HTTP-request-body-size` or `HTTP-response-body-size` and
the actual size. Every framing field and every forbidden one is left out of the head the host writes: a guest
cannot set the forbidden ones, so only an incoming message a middleware forwards carries them.

**Requests and responses.** `other("http")` and `other("https")` are the schemes HTTP and HTTPS, `other(<token>)`
of a method in `MethodRows` that method (wasi-http#194); a request without a scheme goes as `http`. The authority is
RFC 3986 ASCII (no IDNA on it), userinfo is never sent, and an IPv6 one is dialled without its brackets. A
`path-with-query` is RFC 3986's, sent percent-encoded where it must be; none, or an empty one, is `/`. A status is
100 to 599. Request options keep the timeouts as given, `some(0)` included; core-cpp's deadlines are milliseconds,
so a timeout rounds up and `some(0)` is 1 ms (zero means none there).

**Bodies.** A guest's body is pumped one chunk at a time: its write completes only once the connection took the
chunk, and an incoming body is read on the guest's demand only, so neither direction holds more than a read chunk
per message. `consume-body` hands a guest body back as it is.

**Client** (`wasi:http/client#send`): through one `core::http::HttpClient` per WasiHost and the policed connector
(above): the origin from scheme and authority, the target from `path-with-query`, the guest's fields without
framing ones, its body and trailers streamed, and the options' deadlines. Its pool's caps (16 connections per
origin, 256 in all) answer `connection-limit-reached` beyond them.

**TLS.** `https` needs a build with `ISOLINE_WITH_TLS` (core-cpp's `core::net_tls` over the system's OpenSSL; off by
default, as core-cpp's). `makeClientTls` trusts the system's store or one PEM file (`--tls-trust`), requires
TLS 1.2 at least, offers ALPN `http/1.1`, verifies every connection for the host its request named (an IP literal
by its IP SAN, without SNI), and fails closed naming the file. A build without TLS answers every `https` request
`configuration-error`.

**Service and middleware** (`ComponentHttpHandler`): each request gets a fresh store from an
`IRequestStoreFactory`, and is handed to the guest's `wasi:http/handler#handle` export as an immutable request
(scheme `http`, authority from `Host`, path from the target, its body read on demand). The response is streamed back
as the guest writes it. A guest `error-code` is answered by `ResponseStatusRows` (502 for a destination or a
connection, 504 for a timeout, else 500); a trap, a stuck guest or a refused start before the head is a 500 for
that request alone, and one after the head cuts the body off, so the connection aborts. A middleware's imported
`handler#handle` is the client's `send` under the WasiHost's policy (`WasiHttp::defineForwardingHandler`); the
response it receives is forwarded with its incoming body; an embedder defines it, `isoline serve` does not yet, so it
refuses a middleware component at its probe store, naming the import. `isoline serve` bounds the stores (deadline, grace,
admission, memory budget): [cli.md](cli.md#serve-input-options).

## Shared ownership below the handle

A guest's handle is only a handle (P14a D7). A `descriptor` holds a share of the core-cpp descriptor it stands
for, and every stream made from it (`read-via-stream`, `write-via-stream`, `append-via-stream`, `read-directory`)
holds its own share, never the guest's handle or a pointer to it. Dropping a descriptor while one of its streams
is still being read is legal WIT: the stream goes on, and the file closes with its last share. Standard input is
claimed by one stream at a time; bytes a stream read but its guest never took (it dropped the stream) go to the
next stream first, up to `WasiLimits::maxStdinRemainder`. Standard output and error are each one ordered queue,
which `wasi:cli/stdout@0.3.2`'s streams and the 0.2.9 layer's `output-stream` share.

A chunk the host took from a guest's stream, or read for it, may so outlive the stream, and the store: a log whose
reader stands still holds it as long. It counts against the store's `maxStreamHostBytes` from before it is copied until
it is written or taken, and every stream counts for 4 KiB of its own, and an HTTP body for 8 KiB, until the last of it
is done. The chunks share half of that budget: as it fills they get smaller, down to the 512 bytes that are part of what
each stream counts for. The other half is for the streams; one there is no room for ends at once, and its future fails
(`io`, `insufficient-memory`, `out-of-memory`, `internal-error`). No stream waits for another one's bytes, which may
wait for a peer or for the guest itself.

The network is held the same way (P14b D4, D5): a TCP socket, its connection or its listener is held by share, and
`send`'s and `receive`'s pumps and the accept stream each hold one, so the streams complete after the guest dropped
the socket and the OS socket closes after the last share (WIT). An incoming body's reader and a fields' data are
shared the same way.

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
| `maxOutputBacklog` | 1 MiB | a 0.2.9 `check-write` permits no more; a write past the permit traps, and a blocking write waits |
| `maxSockets` | 1,024 | a context's TCP and UDP sockets together; `create` is `out-of-memory` |
| `maxPendingLookups` | 64 | a context's lookups waiting or running; one more is `other("too many lookups")` |
| `maxInFlightLookups` | 8 | the process's lookups running at once (the native services'); the rest wait their turn |
| `maxListenBacklog` | 4,096 | a guest's larger backlog is clamped to it |
| `maxQueuedDatagramOperations` | 64 | a UDP socket's sends or receives queued per direction; one more is `out-of-memory` |
| `maxHttpHostBytes` | 4 MiB | a store's wasi:http fields, requests and responses together, a peer's as the guest's own; past it a constructor or `clone` traps, a mutation or `from-list` is `size-exceeded`, a request setter is refused, and a `send` answers `internal-error` in place of the response |
| `maxStreamHostBytes` | 64 MiB | what the host holds of a store's streams: chunks get smaller, and one stream more than fit fails ([above](#shared-ownership-below-the-handle)) |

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
`cross-device`). A path of more than 98,301 bytes, longer than any system takes (Windows' 32,767 UTF-16 units), is
`name-too-long` before it waits for a thread. The one without a case of its own:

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

**`wasi:sockets`' `error-code`** (`sockets::SocketErrorRows`, `sockets/ErrorMapping.hpp`): one row per core-cpp
`NetErrorCode` (`Timeout` `timeout`, `BadHandle` `invalid-state`, `ConnReset` `connection-reset`, `ConnRefused`
`connection-refused`, `AddressInUse` `address-in-use`, `AddressNotAvail` `address-not-bindable`, `HostUnreach`
`remote-unreachable`, `PermissionDenied` `access-denied`, `Unsupported` `not-supported`, `MessageTooLarge`
`datagram-too-large`, which a datagram of more than 65,527 bytes is before it is queued, `ResourceExhausted`
`out-of-memory`, every other `other` with its words), and for a
`SystemError` this OS's rows (`SocketSystemRows<OS>.cpp`):

| System code | WIT |
| --- | --- |
| `EPIPE`; `WSAESHUTDOWN` | `connection-broken` |
| `ECONNABORTED`; `WSAECONNABORTED` | `connection-aborted` |
| `ENOTCONN`; `WSAENOTCONN` (a peer address asked after a reset or a full close) | `invalid-state` |
| `EINVAL` (POSIX) | `invalid-state` |

`EINVAL` is `invalid-state` because every `EINVAL` the WIT calls `invalid-argument` is checked by the host before
the OS sees the call; what reaches the OS is about the socket's state (macOS's `getpeername` answers it after a
reset). `invalid-argument` is the host's own checks'.

**`ip-name-lookup`'s `error-code`** (`sockets::LookupErrorRows`): `PermissionDenied` (the lookup rules) is
`access-denied`, `NameNotFound` `name-unresolvable`, `Timeout` and `ResolverTemporaryFailure`
`temporary-resolver-failure`, `AddressError` `permanent-resolver-failure`, every other `other`; a name without an
ASCII form is `invalid-argument`.

**`wasi:http`'s `error-code`** (`http::HttpErrorRows`, `http/ErrorMapping.hpp`): each `core::http::HttpErrorCode` is
the case of the same name, both ways, with its payload (`DNS-error`'s, `TLS-alert-received`'s, the field and body
sizes). Among them, a connector's refusal is `destination-IP-prohibited`: core::http maps a dial that failed with
`PermissionDenied` to that case by its code (kept as `HttpError::transport`), never by its words, so no record is
shared between requests or stores. The policed connector fails so when the network policy denies every address of
the destination, and an OS refusal (`EACCES`) of an address the policy admitted gets the same case. A name with
several addresses reports one failure, ranked as core::net's own dial ranks its candidates: one that reached the
network or the peer (refused, reset, unreachable, timed out) over a denial over one of this machine's own (no IPv6,
no descriptors), and the last one within a tier; a dial whose budget runs out between candidates is
`connection-timeout`, and an answer without an IP address `DNS-error`. Beside them: a response body the connection
dropped before its end resolves the response's future `connection-terminated`, and `header-error`
(`HeaderErrorRows`: `immutable`, `invalid-syntax`, `forbidden`, `size-exceeded`) and `request-options-error`
(`RequestOptionsErrorRows`) are the P13 map's.

How `isoline run` turns a guest's exit, a trap and a host failure into its exit status:
[cli.md](cli.md#exit-status).
