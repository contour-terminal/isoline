# Isoline P14b: WASI 0.3 networking — sockets, HTTP, TLS, `isoline serve` and the 100 % claim — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

> **2026-11-27 amendment (from the P15 plan review, I12; paths only):** fuzz harnesses are `tests/fuzz/<Name>Fuzzer.cpp` (built as `isoline_<name>_fuzzer`, registered by `tests/fuzz/CMakeLists.txt`), seeds go in `tests/fuzz/seeds/<target>/`, minimized findings in `tests/fuzz/regressions/<target>/`, and benchmarks under `benchmarks/`. Nothing else in this plan changed.

**Goal:** Complete Isoline's WASI 0.3 host: the network allow-list, `wasi:sockets` (name lookup, TCP,
UDP), `wasi:http` (fields, requests, responses, bodies with trailers, the client, the `service` and
`middleware` worlds), TLS through each OS's trust store, `isoline serve`, the wasi-testsuite green
without skips for all six packages on every OS, and the mechanical 100 % check closed — the spec §15a
claim.

**Architecture:** Builds on P14a (`…/plans/2026-11-26-isoline-p14a-wit-and-wasi-local.md`): the
generated bindings (already checked in for all six packages, one union world), `WasiServices`/
`WasiContext`/`WasiHost`, the pumps, store-owned host objects (P14a D6) over shared core-cpp objects
(P14a D7), P12's `spawn`, the runner, the suite groups and the coverage script. core-cpp v0.25.0 comes
first (Tasks 1–4: Unicode property tables, IDNA, termination requests, TLS trust rows), released and
re-vendored into Isoline. `wasi::policy::NetworkPolicy` (rows, one per `WasiHost`) decorates core-cpp's
resolver, connector and socket factories, so every guest-reachable network operation passes one
checked seam. `isoline_wasi` gains `wasi::sockets`; a new target `isoline_wasi_http` (`wasi::http`)
adapts `core::http` and is the only WASI target that may link `core::net_tls`/OpenSSL.

**Tech Stack:** C++23, CMake ≥ 3.25 + Ninja, Catch2 v3, core-cpp v0.25.0 (Tasks 1–4; P13's v0.24.0
plus IDNA, termination requests and trust rows), OpenSSL (system, `ISOLINE_WITH_TLS`),
Security.framework and CryptoAPI through core-cpp's verifiers, Python 3 (the upstream wasi-testsuite
runner). Test data: as P14a, plus the pinned Unicode data files.

**Spec:** `/home/christianparpart/projects/contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`
— §4 (host OOM and guest-triggered stalls are anti-goals), §5 (WASI: `wasi:sockets`, `wasi:http` client
and server), §6 (TLS: system OpenSSL, off by default; the WASI conformance build turns it on, uses each
OS's trust store, and "100 %" is claimed for that configuration; core-cpp coroutine-first; lockstep
releases), §7 (caps), §9 (injected interfaces, coroutines), §11 (WASI suite per OS), §13 (`serve`;
network policy: an allow-list of address/port for connect, bind, listen and name lookup; `wasi:http`
obeys the same policy), §15a ("100 %"; `serve` hosts `wasi:http` server worlds).
**WASI map:** `…/plans/2026-11-26-isoline-p13-wasi-0.3-map.md` — every sockets and http row, the error
tables, and the Task 8 review notes (`ENOTCONN` → `invalid-state`; flow info by RFC 3493; one receive
and one send in flight per datagram socket).
**Review:** `…/plans/2026-11-26-isoline-p14-review.md` (resolved below).
**Predecessors (their landed code wins over this plan's spelling):** P14a (everything named there);
P13 (`net::ExecutorAddressResolver`, `IAsyncAddressResolver::resolveClassified`,
`net::toIpSocketAddress`/`IpSocketAddress`, `net::openTcpSocket` → `ITcpSocket` (`bind`, `connect` →
`ISocket`, `listen` → `IListener`, `option`/`setOption(SocketOption, …)`), `net::openAsyncDatagramSocket`
→ `IAsyncDatagramSocket` (one receive and one send in flight), `ISocket::{read, write, shutdownWrite,
localEndpoint, remoteEndpoint, tlsSession}`, `IConnector`, `ITlsContext::wrapClient(…, TlsPeer)`,
`makeSystemTlsClientContext`, `makeTlsClientContext`, `makePemTrustStore`, `http::{Fields, Method,
RequestTarget, RequestHead, ResponseHead, HttpLimits, IBodyReader, IBodySource, BufferBodySource,
HttpClient, HttpClientOptions, OutgoingRequest, IncomingResponse, HttpTimeouts, Origin, Scheme,
IncomingRequest, OutgoingResponse, IHttpHandler, serveHttp, serveHttpConnection, HttpServerOptions,
HttpErrorCode, witName, HttpError, isFramingField}`, `platform::SignalHandler`), P12 (`callAsync`,
`quiescent`, `spawn`, async host functions, host streams/futures, `ComponentLimits`, the store's
`Interrupter`), P8 (`ExitCodes`, the tool cache).

**Upstream pins:** P14a's (WASI v0.3.2 `bdadbbb8…`; wasi-testsuite `a7b7e2a6…` and prebuilt
`de056c60…`), plus Unicode Character Database **17.0.0** (`IdnaMappingTable.txt`, `IdnaTestV2.txt`,
`UnicodeData.txt`, `DerivedNormalizationProps.txt`, `DerivedBidiClass.txt`,
`DerivedJoiningType.txt`, `CompositionExclusions.txt`), each file's SHA-256 in core-cpp's
`scripts/unicode.lock`; if the 17.0.0 IDNA files differ in version from the rest, Task 1 stops and
reports (one Unicode version for all tables).

## Decisions

- **D1 What P14 needs from core-cpp beyond P13 → core-cpp v0.25.0 (Tasks 1–4).**
  - **IDNA.** `resolve-addresses` must convert Unicode names to ASCII (WIT) — the P13 map's GAP. UTS #46
    needs more than `IdnaMappingTable.txt`: NFC (decomposition, composition, exclusions, CCC), Bidi_Class
    (CheckBidi), Joining_Type and General_Category=Mark (CheckJoiners, leading combining marks). Task 1
    generates those tables (the approach of libunicode's UCD generator, re-implemented as a core-cpp
    script; no new dependency); Task 2 adds `core::text::toAsciiDomainName(name, DomainNameOptions)`.
    The flags are an **options row**, never hard-wired: `DomainNameProfiles` — `whatwg` (non-strict:
    non-transitional, CheckBidi, CheckJoiners; no CheckHyphens, no UseSTD3ASCIIRules, no
    VerifyDnsLength — what wasmtime's url crate does), `wasi` (= `whatwg` + an explicit DNS length
    check: total ≤ 253 bytes without a trailing dot, labels 1–63), and `conformance` (the flags
    `IdnaTestV2.txt` states, used only by its test). `_dmarc.x` and `r3---sn-….googlevideo.com` pass
    under `wasi`. IDNA is **not** applied to the `wasi:http` authority: an RFC 3986 reg-name is ASCII,
    and a Unicode authority is refused, as wasmtime does.
  - **Termination requests.** `isoline serve` stops on SIGINT/SIGTERM (POSIX) and Ctrl-C/Ctrl-Break/
    close (Windows console). core-cpp gains `net::ITerminationRequests` with `waitForRequest()` and
    `makeTerminationRequests(EventLoop&)`: on POSIX a **self-pipe written by a `sigaction` handler**
    (async-signal-safe `write`, `SA_RESTART`), read by the loop — correct whichever thread the kernel
    picks, so the order in which the CLI creates threads does not matter (a `signalfd` would need the
    signals blocked in every thread); on Windows `SetConsoleCtrlHandler` + loop wake. It coexists with
    `platform::SignalHandler` by partition: termination requests own SIGINT/SIGTERM while alive, the
    SignalHandler keeps job-control signals; asking both for one signal is refused (`AlreadyHandled`),
    and the previous dispositions are restored on destruction. On Windows the runner kills `serve` with
    `TerminateProcess` and accepts exit 1, so the console handler is UX; its CI test runs a child in its
    own process group (`CREATE_NEW_PROCESS_GROUP`) and sends `CTRL_BREAK_EVENT` (a `CTRL_C_EVENT` would
    reach every process on the console, ctest included).
  - **TLS trust rows.** FreeBSD without `ca_root_nss` has no `/etc/ssl/cert.pem`: the file-store table
    gains the hashed `/etc/ssl/certs` directory and `/usr/local/share/certs/ca-root-nss.crt` rows. An
    `https` authority that is an IP literal is verified against the certificate's IP SANs
    (`X509_VERIFY_PARAM_set1_ip_asc`, and the platform verifiers' equivalents) and sends **no SNI**
    (`TlsPeer` gains the literal case).
  - Released (owner's core-cpp release authorisation) and re-vendored into Isoline in Task 4.
    Contour's lockstep re-vendor waits for P9, which is the first Contour change that needs v0.25.0.
- **D2 The network policy is an allow-list of rows, default deny, one per `WasiHost`.** `NetworkRule {
  NetworkOperation operation; AddressPattern address; PortRange ports; }` for `Connect`, `Bind`,
  `Listen`; `LookupRule { NamePattern name; }` (exact name, `*.suffix`, or `*`; stored ASCII via the
  `wasi` profile). Addresses are CIDR prefixes or `*`. Checks are on **resolved** addresses at the moment
  of the operation, never on names (DNS rebinding closed). The policy is fixed when the factories,
  resolver and connector are built and belongs to the `WasiHost` — `Grants` has no network field — so
  `HttpClient`'s shared pool can never carry a connection for a store with a narrower policy.
  **IPv4-mapped IPv6 (`::ffff:a.b.c.d`) at sockets `bind`/`connect`/UDP `send` is `invalid-argument`**,
  validated before the policy (WIT and the suite's tcp-bind, tcp-connect, udp-bind, udp-connect); lookup
  never returns one; only HTTP literals and the connector check a mapped address as its IPv4 address.
  Wildcard and port-0 binds are checked as written. **Implicit binds** are rows (`ImplicitBindRows
  {operation, checkedAs}`): `listen` on an unbound socket binds explicitly (the host does it, as
  Windows requires anyway) and is checked as a `Bind` of the family's wildcard address port 0 and then
  as `Listen` of the bound address — so `--allow-listen 127.0.0.1:8080` alone refuses an unbound listen;
  TCP `connect` and UDP `connect`/`send` on an unbound socket take the kernel's ephemeral source and are
  governed by their `Connect` check only (documented). UDP `send` to an explicit remote is a `Connect`
  check per datagram (no per-destination cache: it would grow per destination). Accepted connections
  are not filtered by peer (the `Listen` rule admitted the socket; as wasmtime). Refusal:
  `access-denied` (sockets), `destination-IP-prohibited` (http, a denied resolved address),
  `DNS-error { rcode: none, info-code: none }` (http, a denied lookup name).
- **D3 One seam per network operation.** `policy::PolicedResolver` (decorates `IAsyncAddressResolver`;
  in-flight lookups **process-wide** capped at `maxInFlightLookups` (8, below the blocking pool's size),
  further ones wait FIFO, bounded per context by `maxPendingLookups`, so a stalled `getaddrinfo` never
  starves file I/O on `WasiServices::blocking`), `policy::PolicedSocketFactory` (owns the
  `openTcpSocket`/`openAsyncDatagramSocket` calls and checks bind/connect/listen/send on the returned
  objects), `policy::PolicedConnector` (decorates `IConnector` for `HttpClient`: resolves through
  `PolicedResolver`, checks each candidate, dials the literal; TLS still verifies the original host).
  `WasiServices` gains `core::net::IAsyncAddressResolver& resolver` and `ISocketFactory& sockets`;
  `isoline_wasi_http` takes the policed `IConnector` in `WasiHttpServices` — the host never calls a
  core-cpp network factory directly (grep-checked).
- **D4 One WIT socket resource, a state machine inside, shared objects below.** `HostTcpSocket` holds a
  `TcpState` (`Unbound, Bound, Connecting, Connected, Listening, Closed`) and the core-cpp object by
  `shared_ptr` (`ITcpSocket`, `ISocket` or `IListener`); `send`/`receive` pumps and the `listen` accept
  pump keep their own shares, so the streams **remain functional after the socket handle is dropped**
  and the OS socket closes only after its last share (WIT). `send` and `receive` may each be called
  **at most once per socket, ever** (WIT): a second call returns a closed stream and
  `err(invalid-state)`. A failed or denied `connect` leaves the socket `Closed`. `invalid-state` rows
  from `TcpTransitionRows` (P13 map, plus `set-listen-backlog-size` while `Connecting`/`Connected`).
  Error rows: the P13 map's tables, plus `ENOTCONN|WSAENOTCONN` → `invalid-state`,
  `EPIPE`/`WSAESHUTDOWN` → `connection-broken`, `ECONNABORTED` → `connection-aborted` (per-OS row files).
  Flow info follows RFC 3493 (`htonl`), documented as differing from wasmtime for non-zero flow labels.
  UDP serialises its operations: core-cpp allows one receive and one send in flight, so `HostUdpSocket`
  keeps one bounded FIFO per direction (`maxQueuedDatagramOperations`, 64; beyond → `out-of-memory`);
  an unconnected `send(none)` is `invalid-argument`; reconnecting a connected UDP socket disconnects
  first (Linux needs it).
- **D5 HTTP messages: shared data, explicit mutability.** `HostFields` is a handle over
  `shared_ptr<FieldsData>` with `FieldsMutability { Mutable, Immutable }`; `get-headers`, `get-options`
  and incoming messages hand out immutable children that **share the data, not the parent object**, so
  they stay valid after `consume-body` moves the message or the guest drops it (WIT). Every mutation
  validates first, then applies. `forbidden` = WASI's set only, a row each (`ForbiddenFieldRows`, the
  suite's list): `connection`, `keep-alive`, `proxy-authenticate`, `proxy-authorization`,
  `proxy-connection`, `transfer-encoding`, `upgrade`, `http2-settings`, `host`. `content-length` stays
  settable in guest fields (http-service, http-service-echo and http-client `append` it); at send it is
  stripped from the head and becomes `IBodySource::knownLength`; any other `isFramingField` name the
  guest set (`te`) is stripped from the head and documented. `size-exceeded` past
  `HttpLimits::maxHeadBytes`/`maxFieldBytes`.
- **D6 Bodies: streams in, body sources out, trailers by future.** `request.new`/`response.new` adapt the
  guest's `contents` stream and `trailers` future into an `IBodySource` (`GuestBodySource`:
  `knownLength` from D5, otherwise chunked, `TrailerIntent::Possible`) and resolve the returned future
  with the `writeBody` result. `consume-body` adapts an `IBodyReader` into a guest stream + trailers
  future (`pumpToGuest`, chunks of `HttpLimits::maxReadChunk`), the reader held by `shared_ptr`. At most
  one chunk per body in host memory.
- **D7 The client.** `wasi:http/client#send` → one `http::HttpClient` per `WasiHost`, dialing through
  `PolicedConnector`; `path-with-query` `none` → `/`; `request-options` timeouts map to
  `OutgoingRequest::timeouts`, with `some(0)` → 1 ns ("expires at once"), because core-cpp's zero means
  none; `https` uses `ITlsContext::wrapClient` with `TlsPeer{host}` (an IP literal per D1); an
  `other(…)` scheme is `HTTP-protocol-error`; the authority is ASCII as given. Errors map by `witName`
  rows one to one (P13 Task 14).
- **D8 TLS configuration.** `ISOLINE_WITH_TLS` (default **OFF** as core-cpp's; **ON** in every CI preset
  that runs `wasi-suite` and in release packages). Built without it, `https` → `configuration-error`;
  the 100 % claim is for the TLS build (spec §6). Trust: `--tls-trust system` (default) or
  `--tls-trust <file.pem>`; no flag disables verification; minimum TLS 1.2, ALPN `http/1.1`.
- **D9 The server worlds.** `isoline serve app.wasm --listen <addr>:<port>` loads the component once,
  listens (host-side; not subject to the guest's policy), and per request creates a fresh
  `ComponentStore` + `WasiContext` + instance, calls the exported `wasi:http/handler#handle` through the
  generated binder, and streams the response. The guest side defines `wasi:cli` imports too (the suite's
  `http-test` world reads `HTTP_SERVER_*` through `wasi:cli/environment`) and accepts P14a's
  `GrantOptionRows` (`--env`, `--dir`, `--wasi-call-log`); its stdin is EOF (the WIT of the service
  world). The first stderr line is `isoline: serving http://<host>:<port>/`: warnings produced while
  loading (P8 D15's cache warning) are held and printed after it. **Bounds** (spec §4, §7):
  `--max-connections` (1 024), `--max-concurrent-requests` (256) — a request holds its slot until its
  store is destroyed; beyond it, requests wait in a FIFO of `--max-queued-requests` (1 024) within the
  head timeout, and beyond that get 503; `ServeLimitRows` (serve-specific `ComponentLimits`: 16 fibers,
  smaller memory and table caps) and **admission by memory budget** (`--memory-budget`, 4 GiB: a
  request is admitted when its store's worst case — memories' declared maxima within the limits plus
  fiber stacks — fits); a **per-request deadline** (`--request-timeout`, 30 s) enforced by the store's
  `interrupt()` from a CLI-owned watchdog thread (`std::thread`, explicit stop and `join()`; a CPU-bound
  handler on the one loop thread cannot be stopped by stop tokens); a **post-response grace** period
  (`--post-response-grace`, 1 s) after the response body ends, then lockdown and destruction, so a guest
  task that never ends cannot keep its store. A trap before the response head → 500 and that store only;
  a trap after the head was sent aborts the connection (no terminating chunk), never a 500. SIGINT/
  SIGTERM stop accepting, close idle keep-alive connections at once, drain in-flight requests within
  `--drain-timeout` (10 s), interrupt what remains, exit 0. *Rejected for now:* instance reuse across
  requests (a later `--reuse-instances` once measured; Task 16's perf row is the measurement).
  **middleware:** the imported `wasi:http/handler#handle` is served by the host as a forward to
  `client#send` under the same policy (`WasiHttp::defineForwardingHandler`). `run` of a component
  exporting only `wasi:http/handler` exits 126 "use `isoline serve`".
- **D10 CLI network flags (rows, default deny):** `--allow-connect ADDR[/PREFIX]:PORT[-PORT]`,
  `--allow-bind …`, `--allow-listen …`, `--allow-lookup NAME|*.SUFFIX|*`, `--inherit-network` (all four
  `*`, as wasmtime's flag), `--tls-trust system|FILE`. They apply to `run` and to the guest side of
  `serve`.
- **D11 Closing 100 %.** The adapter declares `wasi:http/service`, the `sockets` and `http` groups join
  `wasi-suite`, `--scope all` in `wasi-coverage.py` (128 obligations), and the CI `wasi-coverage` job is
  required. The claim in `docs/conformance.md` names: WASI v0.3.2, 127 functions (130 − 3 `@unstable`)
  as 128 (path, direction) obligations, the testsuite pins, the TLS configuration, and the OS list with
  their native CI jobs.

## Global Constraints

P14a's Global Constraints apply unchanged (repository, C++ rules, names spelled out, DI,
coroutine-first, `std::thread` with explicit join and never `std::jthread`, bounded input with no
recursion on input, data-driven, P17/P18 mappability, build commands, capped memory tests, portability,
bounded waits, mutation per check, security seams, shared ownership below handles, docs, commits), with
these differences:

- Worktree `~/projects/isoline-p14b`, branch `feature/wasi-0.3-network`, cut from `origin/master`
  **once P14a's PR has merged**. Tasks 1–4 work in core-cpp: worktree `~/projects/core-cpp-p14`,
  branch `feature/idna-termination-trust` from core-cpp `origin/master` (≥ v0.24.0), following
  core-cpp's `AGENT.md`, its pinned clang-tidy (`.clang-tidy-version`), `clang-debug` +
  `clang-asan-ubsan` gates, and its own commit rules; Windows code in core-cpp is cross-built with
  clang-cl and run under wine. A defect found in core-cpp later is a core-cpp release, never a vendored
  edit (P13 D8). Tasks 1–4 may start while P14a is in review.
- **Modularity.** `isoline_wasi` links core-cpp `net` but **not** `http` or `net_tls`.
  `isoline_wasi_http` links `isoline_wasi`, core-cpp `http`, and `net_tls` only under
  `ISOLINE_WITH_TLS`. The tool links both.
- **Gates.** GCC + coverage on **Tasks 3, 6, 9, 12, 15, 18** and the last (**20**), and before merge
  (core-cpp tasks: core-cpp's own `gcc-release` + coverage job). `clangcl-cross-debug` (wine) and
  `clang-aarch64-cross` (qemu) locally on those and on every task touching sockets, byte order (flow
  info, address encodings), signals or the CLI (Tasks 3, 5–10, 15–17). **Wine's socket, signal and
  console semantics are not Windows'**: Windows socket error rows, `SO_EXCLUSIVEADDRUSE`, console
  termination and the CryptoAPI verifier are decided by native Windows CI, named in each task.
- **Network tests stay on loopback** (`127.0.0.1`, `::1`) with servers the test owns, bounded by
  deadlines; nothing reaches the internet. IPv6 tests `SKIP` with the reason only where the host has no
  `::1` (and then cannot be a substitute on that OS, P14a D11). Tests needing TLS carry the `tls` label
  and are built only with `ISOLINE_WITH_TLS`.
- **Isolation (owner):** tests and the testsuite run with `CONTOUR_*` unset; spawned `isoline serve`
  processes are killed by their recorded PID only.

## Review Focus

1. **Allow-list bypasses:** IPv4-mapped IPv6 at bind/connect, an allowed name resolving to a denied
   address (rebinding), wildcard binds, port 0, an unbound `listen`, UDP `send` to an explicit remote, an
   HTTP authority given as an IP literal or with a trailing dot, a pooled connection reused under another
   policy. Expected: `invalid-argument` / `access-denied` / `destination-IP-prohibited` at the operation.
   Tests: Tasks 5, 10, 13 (`Policy.*`, `NetworkEscape.*`, `Client.*`).
2. **Handles dropped under live streams:** a guest dropping a TCP socket while its send/receive or
   accept stream lives, a request after `consume-body` with its headers still held. Expected: streams
   keep working (WIT), no use-after-free (ASan), the OS socket closes after its last share. Tests: Tasks
   7, 8, 11, 12 (`Tcp.socketDroppedStreamsContinue`, `Tcp.listenStreamKeepsListener`,
   `Messages.headersSurviveConsumeBody`).
3. **HTTP amplification:** an endless guest body to a slow server, a 1 GiB response body the guest never
   reads, 100 000 headers, a trailers bomb, a `content-length` that lies. Expected: one chunk of host
   memory per body, `HttpLimits` refusals, never host OOM. Tests: Tasks 12, 19.
4. **`serve` under load or abuse:** slowloris, 10 000 connections, a CPU-spinning handler, a handler
   that never answers, a guest task that never ends after the response, a trap mid-response, SIGINT with
   requests in flight, 256 requests whose worst case exceeds the budget. Expected: caps and the memory
   budget hold, the deadline interrupts the spinner, the grace period ends lingering stores, a trap before
   the head is a 500 and after it an aborted connection, drain within the timeout, exit 0. Tests: Tasks
   15–16 (`Serve.*`).
5. **Socket exhaustion:** sockets, pending accepts, queued datagram operations or lookups until refused;
   a listen backlog of 2^32 − 1; a receive of 2^64 − 1 bytes; lookups stalling the blocking pool.
   Expected: caps → `out-of-memory` values, clamped sizes, file I/O still progresses. Tests: Tasks 5–9, 19.
6. **TLS fails closed:** a wrong host name, a wrong IP SAN, a self-signed certificate, an expired one, no
   trust configuration, a server alert. Expected: `TLS-certificate-error` / `TLS-alert-received`, never a
   plaintext retry, never a request byte before verification. Tests: Tasks 4, 13 (`Tls.*`).

---

## File structure

```
core-cpp (Tasks 1–4): scripts/{generate-unicode-tables.py, generate-idna-table.py, unicode.lock}, tests/data/unicode/*.txt (pinned),
                      src/core/text/{UnicodeTables.hpp, UnicodeTables.cpp (generated), Normalization.hpp/.cpp, DomainName.hpp, DomainName.cpp,
                                     IdnaTable.cpp (generated), Punycode.hpp/.cpp, *_test.cpp, IdnaConformance_test.cpp},
                      src/core/net/{TerminationRequests.hpp, posix/TerminationRequests.cpp, windows/TerminationRequests.cpp, TerminationRequests_test.cpp},
                      src/core/net/tls/{FileTrustStoreRows*.cpp, TlsPeer.hpp} (trust rows, IP-literal peers)
src/isoline/wasi/policy/            NetworkPolicy.hpp/.cpp, ImplicitBindRows.hpp, PolicedResolver.*, PolicedSocketFactory.*, PolicedConnector.* (in isoline_wasi_http), *_test.cpp
src/isoline/wasi/sockets/           HostNameLookup.*, HostTcpSocket.*, HostUdpSocket.*, ErrorMapping.* (+ posix/windows row files), *_test.cpp
src/isoline/wasi/http/              isoline_wasi_http: WasiHttp.hpp/.cpp, HostFields.*, HostMessages.*, Bodies.*, HostClient.*, HostService.*, ErrorMapping.*, *_test.cpp
src/isoline/cli/                    ServeVerb.cpp/_test.cpp, ServeBounds.hpp/.cpp/_test.cpp, RequestWatchdog.hpp/.cpp/_test.cpp, NetworkOptions.hpp/.cpp/_test.cpp, TlsOptions.hpp/.cpp
tests/wasi/                         isoline_adapter.py (http world, network flags, serve), SuiteGroups.py rows, Substitutes.hpp rows
benchmarks/ServeInstantiationBenchmark.cpp   the per-request cost row
docs/wasi.md, docs/cli.md, docs/embedding.md, docs/conformance.md, docs/wasi-coverage.md, docs/performance.md
tests/fuzz/WasiHttpFieldsFuzzer.cpp
```

---

### Task 1: core-cpp — Unicode property tables for IDNA (core-cpp repository)

**Files (core-cpp):** Create `scripts/generate-unicode-tables.py`, `scripts/unicode.lock`,
`tests/data/unicode/{UnicodeData.txt, DerivedNormalizationProps.txt, CompositionExclusions.txt,
DerivedBidiClass.txt, DerivedJoiningType.txt}`, `src/core/text/{UnicodeTables.hpp, UnicodeTables.cpp
(generated, checked in), Normalization.hpp, Normalization.cpp, UnicodeTables_test.cpp,
Normalization_test.cpp}`; modify `src/core/CMakeLists.txt`, the `hygiene` label (a regeneration diff).

**Interfaces (core-cpp):**
```cpp
namespace core::text {
enum class BidiClass : std::uint8_t { L, R, AL, EN, ES, ET, AN, CS, NSM, BN, B, S, WS, ON, LRE, LRO, RLE, RLO, PDF, LRI, RLI, FSI, PDI };
enum class JoiningType : std::uint8_t { NonJoining, Causing, Dual, Left, Right, Transparent };
[[nodiscard]] CORE_BASE_API BidiClass bidiClassOf(char32_t codePoint) noexcept;
[[nodiscard]] CORE_BASE_API JoiningType joiningTypeOf(char32_t codePoint) noexcept;
[[nodiscard]] CORE_BASE_API std::uint8_t canonicalCombiningClassOf(char32_t codePoint) noexcept;
[[nodiscard]] CORE_BASE_API bool isMark(char32_t codePoint) noexcept;   // General_Category M*; the name asks
/// NFC of @p utf32, iterative (decompose, reorder by CCC, compose with exclusions); refuses past @p maxOutput code points.
[[nodiscard]] CORE_BASE_API std::expected<std::u32string, TextError> toNfc(std::u32string_view utf32, std::size_t maxOutput);
}
```
Tables are sorted `constexpr` ranges of `{first, last, value}`, looked up by binary search; Hangul
composition is algorithmic. The generator reads only the pinned files (SHA-256 checked), emits
deterministic output, and the `hygiene` test regenerates and diffs.

- [ ] **Step 1: Failing tests:** property spot rows per table (`U+05D0` R, `U+0627` AL/Dual,
  `U+200D` Causing, `U+0301` CCC 230 and a mark); `toNfc` over `NormalizationTest.txt`'s NFC column
  (pinned, part 1–3); `maxOutput` refusal on a 1 MiB input of decomposing code points before allocation
  beyond 2× input; regeneration diff empty.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS under core-cpp's gates;
  wine. Mutation: skip the CCC reordering → `NormalizationTest` rows fail.
- [ ] **Step 5: Commit** `feat(text): Unicode property tables and NFC for IDNA`.

---

### Task 2: core-cpp — UTS #46 ToASCII, Punycode and the domain-name profiles

**Files (core-cpp):** Create `scripts/generate-idna-table.py`, `tests/data/unicode/{IdnaMappingTable.txt, IdnaTestV2.txt}`, `src/core/text/{DomainName.hpp, DomainName.cpp, IdnaTable.cpp (generated), Punycode.hpp, Punycode.cpp, DomainName_test.cpp, Punycode_test.cpp, IdnaConformance_test.cpp}`.

**Interfaces (core-cpp):**
```cpp
namespace core::text {
enum class DomainNameError : std::uint8_t { Empty, TooLong, LabelTooLong, EmptyLabel, DisallowedCodePoint, InvalidPunycode, BidiRule, ContextJ, HyphenRule, LeadingMark, InvalidUtf8 };
enum class Processing : std::uint8_t { NonTransitional, Transitional };
enum class Check : std::uint8_t { Off, On };
struct DomainNameOptions { Processing processing = Processing::NonTransitional; Check hyphens = Check::Off; Check bidi = Check::On; Check joiners = Check::On;
    Check std3Rules = Check::Off; Check dnsLength = Check::Off; std::size_t maxInputBytes = 4'096; };
struct DomainNameProfileRow { std::string_view name; DomainNameOptions options; };
/// whatwg (non-strict, as the url crate), wasi (whatwg + DNS length: ≤ 253 bytes without a trailing dot, labels 1–63), conformance (IdnaTestV2's flags).
inline constexpr auto DomainNameProfiles = std::to_array<DomainNameProfileRow>({ /* … */ });
[[nodiscard]] CORE_BASE_API DomainNameOptions const& domainNameProfile(std::string_view name);   // Require on an unknown name
/// UTS #46 ToASCII (Unicode version of the pinned tables) under @p options; iterative; refuses past maxInputBytes before allocating.
[[nodiscard]] CORE_BASE_API std::expected<std::string, DomainNameError> toAsciiDomainName(std::string_view utf8Name, DomainNameOptions const& options);
}
```
- [ ] **Step 1: Failing tests:** every `IdnaTestV2.txt` row under the `conformance` profile
  (non-transitional columns); `"bücher.example"` → `"xn--bcher-kva.example"` (wasi); `"_dmarc.x"` and
  `"r3---sn-abc.googlevideo.com"` pass under `wasi` and `whatwg`, fail under `conformance`; 254-byte
  result → `TooLong` under `wasi` only; a 64-byte label → `LabelTooLong` under `wasi`; an ASCII name
  passes through lowercased; Punycode RFC 3492 sample strings and overflow inputs; a 1 MiB input refused
  without allocating beyond 2× `maxInputBytes`.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** (mapping table as sorted ranges; Punycode with
  overflow checks). **Step 4: Run** → PASS under core-cpp's gates; wine. Mutation: hard-wire
  UseSTD3ASCIIRules → `_dmarc.x` under `wasi` fails.
- [ ] **Step 5: Commit** `feat(text): IDNA domain names to ASCII (UTS #46) with named profiles`.

---

### Task 3: core-cpp — termination requests — GCC + coverage gate

**Files (core-cpp):** Create `src/core/net/{TerminationRequests.hpp, posix/TerminationRequests.cpp, windows/TerminationRequests.cpp, TerminationRequests_test.cpp, TerminationRequestsChild.cpp (test helper)}`; modify `src/core/platform/SignalHandler.*` (the partition check), `src/core/net/CMakeLists.txt`.

**Interfaces (core-cpp):**
```cpp
namespace core::net {
enum class TerminationRequest : std::uint8_t { Interrupt, Terminate, ConsoleClose };
enum class TerminationSetupError : std::uint8_t { AlreadyHandled, SystemError };
class ITerminationRequests { public: virtual ~ITerminationRequests() = default;
    /// Completes at the next request after the call; a stop request ends it with OperationCancelled.
    [[nodiscard]] virtual async::Task<std::expected<TerminationRequest, NetError>> waitForRequest() = 0; };
/// At most one per process; refuses signals platform::SignalHandler holds (AlreadyHandled). POSIX: sigaction + self-pipe, async-signal-safe;
/// Windows: SetConsoleCtrlHandler + loop wake. Restores the previous dispositions on destruction.
[[nodiscard]] CORE_NET_API std::expected<std::unique_ptr<ITerminationRequests>, TerminationSetupError> makeTerminationRequests(EventLoop& loop);
}
```
- [ ] **Step 1: Failing tests:** POSIX: `raise(SIGINT)` from the main thread and `pthread_kill` of a
  thread created **before** the factory both complete the wait with `Interrupt` within a deadline
  (`[threading]`); SIGTERM → `Terminate`; a second factory → `AlreadyHandled`; a SignalHandler holding
  SIGINT → `AlreadyHandled`; stop cancels; dispositions restored after destruction. Windows CI
  (`[windows-native]`): a child started with `CREATE_NEW_PROCESS_GROUP` receives `CTRL_BREAK_EVENT` →
  `Interrupt`, the test process itself unaffected.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; core-cpp's `gcc-release` +
  coverage; wine (indicative; the console row is native CI's). Mutation: use `signalfd` with the mask set
  in the calling thread only → the pre-existing-thread row fails.
- [ ] **Step 5: Commit** `feat(net): termination requests as an awaitable`.

---

### Task 4: core-cpp — TLS trust rows and IP-literal peers; release v0.25.0; re-vendor into Isoline

**Files (core-cpp):** modify the file-store trust table (`FileTrustStoreRows*.cpp`), `TlsPeer` (an
`IpLiteral` case), the OpenSSL peer setup (`X509_VERIFY_PARAM_set1_ip_asc`, no SNI) and the platform
verifiers (IP SAN), `Tls_test.cpp`, `CHANGELOG.md`, `docs/` pages for Tasks 1–4. **(Isoline):**
`vendor/core-cpp/**` re-vendored, `vendor/core-cpp/MANIFEST`, `docs/conformance.md` (core-cpp pin).

- [ ] **Step 1: Failing tests (core-cpp):** `FreeBSD trust rows` (table order: `/etc/ssl/cert.pem`, the
  hashed `/etc/ssl/certs` directory, `/usr/local/share/certs/ca-root-nss.crt`; a fake root with only the
  directory → loaded); `Tls.ipLiteralAuthority` (loopback server, certificate with IP SAN 127.0.0.1 →
  verified, ClientHello carries no SNI; a certificate with only a DNS SAN → `TLS-certificate-error`).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.**
- [ ] **Step 4: Run** → PASS under core-cpp's gates; macOS, Windows (CryptoAPI) and FreeBSD rows in
  core-cpp CI. Open the core-cpp PR, self-merge when green with a merge commit, release **v0.25.0**
  (core-cpp's release procedure; owner-authorised), then in the Isoline worktree re-vendor with
  core-cpp's one command (`fs;http` and `text` modules as before) and commit. Contour's re-vendor of
  v0.25.0 is part of P9, not of P14 (no Contour code needs it before then).
- [ ] **Step 5: Commits** core-cpp: `feat(net): FreeBSD trust stores and IP-literal TLS peers`, the
  release commit; Isoline: `build: re-vendor core-cpp v0.25.0`.

---

### Task 5: The network policy and its seams

**Files:** Create `src/isoline/wasi/policy/{NetworkPolicy.hpp, NetworkPolicy.cpp, NetworkPolicy_test.cpp, ImplicitBindRows.hpp, PolicedResolver.hpp, PolicedResolver.cpp, PolicedSocketFactory.hpp, PolicedSocketFactory.cpp, Policed_test.cpp}`; modify `WasiServices.hpp`, `NativeWasiServices.*`, `WasiLimits.hpp`, `tests/wasi/lint-ambient-io.cmake` (no direct `openTcpSocket`/`openAsyncDatagramSocket`/resolver construction in `wasi/`).

**Interfaces:**
```cpp
namespace isoline::wasi::policy {
enum class NetworkOperation : uint8_t { Connect, Bind, Listen };
struct AddressPattern { std::optional<core::net::IpSocketAddress> network; uint8_t prefixLength = 0; };   // nullopt network = any
struct PortRange { uint16_t first = 0; uint16_t last = 65'535; };
struct NetworkRule { NetworkOperation operation; AddressPattern address; PortRange ports; };
struct LookupRule { std::string name; };                                      // "example.com", "*.example.com", "*"; stored ASCII (wasi profile)
class NetworkPolicy { public: NetworkPolicy(std::vector<NetworkRule> rules, std::vector<LookupRule> lookups);
    [[nodiscard]] static NetworkPolicy denyAll(); [[nodiscard]] static NetworkPolicy allowAll();
    [[nodiscard]] bool permits(NetworkOperation operation, core::net::IpSocketAddress const& address) const noexcept;   // a bool because it asks; a mapped address checked as IPv4 (HTTP and connector only)
    [[nodiscard]] bool permitsLookup(std::string_view asciiName) const noexcept; };
[[nodiscard]] std::expected<NetworkRule, std::string> parseNetworkRule(NetworkOperation operation, std::string_view text);   // "10.0.0.0/8:80-443", "[::1]:8080", "*:*"
enum class ImplicitBindCheck : uint8_t { NotChecked, BindWildcardThenListen };
struct ImplicitBindRow { std::string_view operation; ImplicitBindCheck check; };   // listen → BindWildcardThenListen; tcp connect, udp connect, udp send → NotChecked (Connect governs)
inline constexpr auto ImplicitBindRows = std::to_array<ImplicitBindRow>({ /* D2 */ });
class ISocketFactory { public: virtual ~ISocketFactory() = default;
    [[nodiscard]] virtual std::expected<std::shared_ptr<core::net::ITcpSocket>, core::net::NetError> openTcp(core::net::AddressFamily family) = 0;
    [[nodiscard]] virtual std::expected<std::shared_ptr<core::net::IAsyncDatagramSocket>, core::net::NetError> openUdp(core::net::AddressFamily family) = 0; };
/// Real sockets on @p loop; bind/connect/listen/send checked against @p policy on the returned objects (refusal: NetErrorCode::PermissionDenied).
[[nodiscard]] std::unique_ptr<ISocketFactory> makePolicedSocketFactory(core::net::EventLoop& loop, NetworkPolicy policy);
/// Refuses names the lookup rules deny, drops IPv4-mapped results, and caps in-flight lookups process-wide (FIFO beyond).
[[nodiscard]] std::unique_ptr<core::net::IAsyncAddressResolver> makePolicedResolver(core::net::IAsyncAddressResolver& inner, NetworkPolicy policy, uint32_t maxInFlightLookups);
}
// WasiServices gains: core::net::IAsyncAddressResolver& resolver; policy::ISocketFactory& sockets;   (the policy lives in these, per WasiHost; Grants has none)
// makeNativeWasiServices gains: policy::NetworkPolicy network = policy::NetworkPolicy::denyAll()
// WasiLimits gains: uint32_t maxSockets = 1'024; uint32_t maxPendingLookups = 64; uint32_t maxInFlightLookups = 8; uint32_t maxListenBacklog = 4'096; uint32_t maxQueuedDatagramOperations = 64;
```
- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Policy.defaultDeniesEverything")      // denyAll: connect/bind/listen 127.0.0.1:80 and lookup "localhost" → false
TEST_CASE("Policy.cidrAndPortRows")              // rule 10.0.0.0/8:80-443 → 10.1.2.3:443 true, 10.1.2.3:444 false, 11.0.0.1:80 false
TEST_CASE("Policy.ipv4MappedCheckedAsIpv4")      // (HTTP/connector use) rule 127.0.0.1:* → [::ffff:127.0.0.1]:80 true; deny 10/8 → [::ffff:10.0.0.1] false
TEST_CASE("Policy.wildcardBindAsWritten")        // rule bind 127.0.0.1:* → bind 0.0.0.0:0 false
TEST_CASE("Policy.lookupPatterns")               // "*.example.com" → "a.example.com" true, "example.com" false, "aexample.com" false; Unicode rule stored as xn--
TEST_CASE("Policy.parseRows")                    // "[::1]:8080", "*:*" ok; "10.0.0.0/33:1", "1.2.3.4:70000" → error
TEST_CASE("Policy.implicitBindRowsComplete")     // every operation that may bind implicitly has one row
TEST_CASE("Policed.socketFactoryRefusesBind")    // denyAll factory → openTcp ok, bind 127.0.0.1:0 → PermissionDenied, no OS bind (loopback probe)
TEST_CASE("Policed.resolverDropsMapped")         // fake inner returns [::ffff:1.2.3.4, 1.2.3.4] → [1.2.3.4]
TEST_CASE("Policed.lookupsCappedProcessWide")    // [threading] maxInFlightLookups 2, 5 parked lookups from 2 contexts → inner sees 2 at a time; a file read on the blocking pool completes meanwhile
TEST_CASE("Lint.noDirectNetworkFactories")       // grep (mutation: call openTcpSocket in wasi/sockets)
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine; qemu. Mutation:
  compare mapped addresses as IPv6 → `ipv4MappedCheckedAsIpv4` fails; drop the cap →
  `lookupsCappedProcessWide` fails.
- [ ] **Step 5: Commit** `feat(wasi): add the network allow-list and its policed seams`.

---

### Task 6: `wasi:sockets/ip-name-lookup` — GCC + coverage gate

**Files:** Create `src/isoline/wasi/sockets/{HostNameLookup.hpp, HostNameLookup.cpp, ErrorMapping.hpp, ErrorMapping.cpp, posix/SocketSystemRows.cpp, windows/SocketSystemRows.cpp, NameLookup_test.cpp}`; modify `WasiHost.cpp` (sockets now defined).

**Interfaces:**
- Produces: `HostNameLookup` (`resolve-addresses`, an async coroutine): IP literal → returned as-is
  (no lookup, policy-free as WIT requires); otherwise `toAsciiDomainName(name, domainNameProfile("wasi"))`
  (failure → `invalid-argument`) → `permitsLookup` (no → `access-denied`) → the policed resolver →
  `toIpSocketAddress` addresses, IPv4-mapped dropped, deduplicated in order, empty →
  `name-unresolvable`. Pending lookups per `WasiContext` capped by `maxPendingLookups`
  (`other(some("too many lookups"))` — WIT has no out-of-memory case here; documented).
- `ErrorMapping.cpp`: `LookupErrorRows` and `SocketErrorRows` — the P13 map's two tables plus D4's
  `systemCode` rows (per-OS files).

- [ ] **Step 1: Failing tests** (fake resolver; one loopback test with the real `ExecutorAddressResolver`)
```cpp
TEST_CASE("NameLookup.literalWithoutLookup")     // "127.0.0.1", "::1" → as-is; resolver call count 0; denied policy still answers literals
TEST_CASE("NameLookup.idnaApplied")              // "bücher.example" allowed by "*.example" → resolver saw "xn--bcher-kva.example"
TEST_CASE("NameLookup.nonStrictNamesPass")       // "_dmarc.example", "r3---sn-abc.example" allowed → resolver called (wasi profile)
TEST_CASE("NameLookup.invalidNameIsInvalidArgument") // "a..b", a 64-byte label, a 254-byte name → invalid-argument
TEST_CASE("NameLookup.deniedIsAccessDenied")     // lookup rule absent → access-denied; resolver not called
TEST_CASE("NameLookup.errorRows")                // NameNotFound → name-unresolvable; ResolverTemporaryFailure → temporary-resolver-failure; AddressError → permanent-resolver-failure
TEST_CASE("NameLookup.pendingCap")               // 65 parked lookups → 65th other("too many lookups")
TEST_CASE("NameLookup.cancelStopsLookup")        // subtask.cancel → resolver stop token stopped
TEST_CASE("NameLookup.localhostLoopback")        // real resolver, "localhost" allowed → contains 127.0.0.1 or ::1 (deadline)
TEST_CASE("SocketErrorRows.complete")            // every NetErrorCode → exactly one row; every WIT case reachable or listed as P14 policy
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage;
  wine; qemu. Mutation: use the `conformance` profile → `nonStrictNamesPass` fails.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:sockets name lookup with IDNA and the lookup policy`.

---

### Task 7: `wasi:sockets` TCP — lifecycle, addresses and shared ownership

**Files:** Create `src/isoline/wasi/sockets/{HostTcpSocket.hpp, HostTcpSocket.cpp, TcpLifecycle_test.cpp}`.

**Interfaces:**
```cpp
namespace isoline::wasi::sockets {
enum class TcpState : uint8_t { Unbound, Bound, Connecting, Connected, Listening, Closed };
class HostTcpSocket final : public generated::sockets::types::ITcpSocket {
  public: HostTcpSocket(core::net::AddressFamily family, std::shared_ptr<core::net::ITcpSocket> socket, WasiLimits const& limits);
          HostTcpSocket(core::net::AddressFamily family, std::shared_ptr<core::net::ISocket> accepted, WasiLimits const& limits);   // Connected
          [[nodiscard]] TcpState state() const noexcept; };
}
```
- Rows: `create` (static; `maxSockets` per context → `out-of-memory`), `bind` and `connect` (family
  mismatch, IPv4-mapped address, port 0, unspecified address → `invalid-argument` before any policy or
  OS call; a failed or denied connect → `Closed`), `listen` (unbound → implicit bind per
  `ImplicitBindRows`; result `stream<tcp-socket>`: a P12-`spawn`ed accept pump holding a
  `shared_ptr<IListener>`, each accepted connection adopted through the generated `HandleCodec`),
  `get-local-address`, `get-remote-address` (`ENOTCONN` → `invalid-state`), `get-is-listening`,
  `get-address-family`, `set-listen-backlog-size` (0 → `invalid-argument`; `Connecting`/`Connected` →
  `invalid-state`; before listen: stored, clamped to `maxListenBacklog`; after: `not-supported`).
- `invalid-state` rows from `TcpTransitionRows {operation, allowedStates}`.

- [ ] **Step 1: Failing tests** (loopback, deadlines; policy allows 127.0.0.1/::1)
```cpp
TEST_CASE("Tcp.bindConnectListenAccept")        // A listens on 127.0.0.1:0; B connects → A's stream yields one tcp-socket; addresses reported
TEST_CASE("Tcp.transitionRows")                 // connect twice, listen after connect, bind after bind, backlog while connected → invalid-state (table-driven)
TEST_CASE("Tcp.invalidArguments")               // IPv6 on an IPv4 socket, [::ffff:127.0.0.1] bind and connect, port 0, 0.0.0.0 → invalid-argument; no policy or OS call (spies)
TEST_CASE("Tcp.failedConnectCloses")            // connect refused, and denied by policy → state Closed; a later connect → invalid-state
TEST_CASE("Tcp.unboundListenIsCheckedBind")     // --allow-listen 127.0.0.1:8080 only, listen unbound → access-denied, no OS listen
TEST_CASE("Tcp.remoteAfterResetIsInvalidState") // peer RSTs (SO_LINGER 0), then get-remote-address → invalid-state
TEST_CASE("Tcp.backlogRules")                   // 0 → invalid-argument; 2^32 − 1 → clamped (listen spy); after listen → not-supported
TEST_CASE("Tcp.socketCap")                      // maxSockets 4 → fifth create → out-of-memory
TEST_CASE("Tcp.deniedConnect")                  // policy denies 127.0.0.1:port → access-denied, no SYN (listener sees no accept within 200 ms)
TEST_CASE("Tcp.listenStreamKeepsListener")      // [ASan] guest drops the socket handle, keeps the accept stream → still accepts connections
TEST_CASE("Tcp.listenerClosesAfterLastHandle")  // guest drops the stream, keeps the socket → OS listener still open; then drops the socket → closed (connect refused)
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine; qemu (native Windows
  CI decides the error rows). Mutation: hold the listener in the host object only →
  `listenStreamKeepsListener` fails under ASan.
- [ ] **Step 5: Commit** `feat(wasi): implement the wasi:sockets TCP lifecycle`.

---

### Task 8: `wasi:sockets` TCP — data and options

**Files:** Modify `src/isoline/wasi/sockets/HostTcpSocket.*`; create `TcpData_test.cpp`, `TcpOptions_test.cpp`.

**Interfaces:**
- Rows: `send` (`pumpFromGuest` into a sink holding `shared_ptr<ISocket>`, then `shutdownWrite` at the
  stream's end; future → result), `receive` (`pumpToGuest` of a source holding its share, `Eof` ends and
  resolves `ok`); each callable **once per socket, ever** — a second call returns a closed stream and
  `err(invalid-state)`. The 14 option getters/setters by `TcpOptionRows { witFunction, SocketOption,
  scale }`: keep-alive enabled / idle time / interval / count, hop limit, receive / send buffer size.
  Durations ns ↔ seconds, setters round up, 0 → `invalid-argument`; buffer sizes clamped by core-cpp.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("TcpData.echoOneMiB")                // guest sends 1 MiB, peer echoes → exact bytes; send future ok after shutdownWrite
TEST_CASE("TcpData.neverReadIsBounded")        // peer sends 64 MiB, guest never reads → host memory ≤ 2 × maxReadChunk; peer write blocks
TEST_CASE("TcpData.sendOnceEver")              // send, finish, send again → closed stream + invalid-state; same for receive
TEST_CASE("Tcp.socketDroppedStreamsContinue")  // [ASan] guest drops the socket handle mid-transfer → send and receive streams complete; OS socket closed after both
TEST_CASE("TcpData.resetIsConnectionReset")    // peer RST mid-receive → future err(connection-reset)
TEST_CASE("TcpOptions.rowsComplete")           // every option function of the WIT has one TcpOptionRows entry
TEST_CASE("TcpOptions.roundTrips")             // keep-alive on, idle 1.5 s → reads 2 s; receive buffer 65'536 → get ≥ 65'536
TEST_CASE("TcpOptions.zeroRefused")            // idle 0, hop limit 0 → invalid-argument
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine; qemu. Mutation:
  forget `shutdownWrite` → `echoOneMiB` fails at its deadline.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:sockets TCP send, receive and options`.

---

### Task 9: `wasi:sockets` UDP — GCC + coverage gate

**Files:** Create `src/isoline/wasi/sockets/{HostUdpSocket.hpp, HostUdpSocket.cpp, Udp_test.cpp}`.

**Interfaces:**
- Rows: `create` (static; cap shared with TCP), `bind`, `connect` (sync; a connected socket is
  disconnected first; mapped address → `invalid-argument`), `disconnect` (unconnected →
  `invalid-state`), `send` (async; `none` on an unconnected socket → `invalid-argument`; `some(remote)` on
  a connected socket to another address → `invalid-argument`; a `Connect` check per datagram),
  `receive` (async; `receive(65'535)`, unbound → `invalid-state`), `get-local-address`,
  `get-remote-address`, `get-address-family`, unicast hop limit, receive/send buffer sizes. Sends and
  receives each go through a FIFO of at most `maxQueuedDatagramOperations` (beyond → `out-of-memory`),
  so core-cpp sees one of each in flight; cancelling a queued operation removes it.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Udp.sendReceiveLoopback")           // two sockets on 127.0.0.1:0 → datagram "x" arrives with the sender's address
TEST_CASE("Udp.concurrentSendsQueued")         // 10 async sends at once → all 10 delivered in order; core-cpp never sees two in flight (spy)
TEST_CASE("Udp.queueCap")                      // maxQueuedDatagramOperations 2, 3 parked receives → third out-of-memory
TEST_CASE("Udp.unconnectedSendNone")           // → invalid-argument
TEST_CASE("Udp.connectedSendToOtherRemote")    // connected to A, send to B → invalid-argument
TEST_CASE("Udp.reconnect")                     // connect A, connect B → sends go to B (Linux disconnect-first path)
TEST_CASE("Udp.disconnectUnconnected")         // → invalid-state
TEST_CASE("Udp.receiveUnbound")                // → invalid-state
TEST_CASE("Udp.datagramTooLarge")              // 70'000-byte send → datagram-too-large
TEST_CASE("Udp.deniedDestination")             // policy allows 127.0.0.1:5000 only → send to :5001 access-denied; :5000 ok; repeated sends to 100 ports → no per-destination state (memory flat)
TEST_CASE("Udp.optionRows")                    // hop limit and buffer rows round-trip; 0 hop limit → invalid-argument
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage;
  wine; qemu. Mutation: send without the queue → `concurrentSendsQueued` fails.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:sockets UDP`.

---

### Task 10: Network permission tests per OS

**Files:** Create `src/isoline/wasi/sockets/NetworkEscape_test.cpp`; modify `docs/wasi.md` (network policy section).

**Interfaces:** none new; the tests drive `HostNameLookup`, `HostTcpSocket`, `HostUdpSocket` through
`WasiFixture` with real loopback sockets and a fake resolver that returns attacker-chosen addresses.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("NetworkEscape.rebinding")           // lookup "a.test" allowed, fake resolver → 10.0.0.1; connect rule 127.0.0.1 only → access-denied
TEST_CASE("NetworkEscape.mappedAddresses")     // tcp/udp bind and connect to [::ffff:127.0.0.1] → invalid-argument whatever the policy (WIT; suite tcp-bind, tcp-connect, udp-bind, udp-connect)
TEST_CASE("NetworkEscape.implicitBindRows")    // unbound connect on a deny-bind policy → allowed (row NotChecked); unbound listen → checked as bind 0.0.0.0:0 (row)
TEST_CASE("NetworkEscape.listenNeedsListenRule") // bind allowed, listen rule absent → access-denied
TEST_CASE("NetworkEscape.everyRefusalBeforeTheOs") // for each denied row: the OS saw no bind/connect/send (probe listeners count accepts/datagrams)
TEST_CASE("NetworkEscape.defaultRunGrants")    // makeNativeWasiServices' default policy → every network operation access-denied
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** fixes at their cause. **Step 4: Run** → PASS on
  Linux, wine, qemu; native macOS, Windows, FreeBSD CI decide. Mutation: check names instead of
  addresses at connect → `rebinding` fails.
- [ ] **Step 5: Commit** `test(wasi): pin the network policy invariants on every OS`.

---

### Task 11: `wasi:http` fields, requests, responses and options

**Files:** Create `src/isoline/wasi/http/{CMakeLists.txt, WasiHttp.hpp, WasiHttp.cpp, HostFields.hpp, HostFields.cpp, HostMessages.hpp, HostMessages.cpp, ErrorMapping.hpp, ErrorMapping.cpp, Fields_test.cpp, Messages_test.cpp}`.

**Interfaces:**
```cpp
namespace isoline::wasi::http {
enum class FieldsMutability : uint8_t { Immutable, Mutable };
struct FieldsData;                                     // the entries, shared by every handle onto them (D5)
struct ForbiddenFieldRow { std::string_view name; };
inline constexpr auto ForbiddenFieldRows = std::to_array<ForbiddenFieldRow>({ {"connection"}, {"keep-alive"}, {"proxy-authenticate"}, {"proxy-authorization"},
    {"proxy-connection"}, {"transfer-encoding"}, {"upgrade"}, {"http2-settings"}, {"host"} });
struct WasiHttpServices { core::net::IConnector& connector; core::net::ITlsContext* tls; core::http::HttpClientOptions client; core::http::HttpLimits limits; };
class WasiHttp { public: WasiHttp(WasiServices const& services, WasiHttpServices http);
    void define(component::api::Linker& linker) const;                                        // wasi:http/types, wasi:http/client
    void defineForwardingHandler(component::api::Linker& linker) const;                       // middleware import → client#send (D9)
    void defineHandler(component::api::Linker& linker, std::shared_ptr<generated::http::handler::IHost> handler) const; };
}
```
- Rows: all 10 `fields.*`, `request.{get,set}-{method, path-with-query, scheme, authority}`,
  `request.get-options`, `request.get-headers`, `request-options.*` (8), `response.{get,set}-status-code`,
  `response.get-headers` — 31 of the 37 http rows; `request.new`, `response.new` and both `consume-body`
  are Task 12's, `client#send` Task 13's, `handler#handle` Task 14's. Methods map through
  `http::Method::parse`/`text` and `MethodRows`; `set-authority` accepts an RFC 3986 authority of ASCII
  only (a Unicode authority → `false`; no IDNA, D1); status 100–999 else `false`; `HeaderErrorRows` and
  `RequestOptionsErrorRows` from the P13 map; `some(0)` timeouts are stored as given and become 1 ns at
  send (D7).

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Fields.caseInsensitiveKeepsCasing")   // append "Content-Type" → get "content-type" → value; copy-all shows "Content-Type"
TEST_CASE("Fields.setValidatesBeforeErasing")    // set "x" to ["ok", "bad\r\n"] → invalid-syntax; old "x" values intact
TEST_CASE("Fields.forbiddenRows")                // each ForbiddenFieldRows name → forbidden; "content-length" and "te" → allowed in guest fields
TEST_CASE("Fields.immutableChildren")            // request.get-headers → append → immutable; clone → mutable copy
TEST_CASE("Fields.sizeExceeded")                 // values summing past maxHeadBytes → size-exceeded; peak memory ≤ limit × 2
TEST_CASE("Messages.methodVariantRows")          // get → "GET"; other("PURGE") round-trips; "GE T" → set-method false
TEST_CASE("Messages.otherSchemeKept")            // set-scheme other("ftp") → true; get-scheme → other("ftp")
TEST_CASE("Messages.asciiAuthorityOnly")         // set-authority "bücher.example" → false; "xn--bcher-kva.example:80" → true
TEST_CASE("Messages.statusRange")                // 99 and 1000 → false; 404 → true
TEST_CASE("Messages.childOutlivesParent")        // drop the request while its get-options and get-headers children live → children still readable (shared data)
TEST_CASE("Options.timeoutsRoundTrip")           // set-connect-timeout 5 s → get 5 s; some(0) → get 0; immutable child → immutable error
TEST_CASE("HttpErrorRows.oneToOne")              // every HttpErrorCode below Last ↔ exactly one generated error-code case, by witName
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: erase before
  validating in `set` → `setValidatesBeforeErasing` fails; forbid `content-length` → `forbiddenRows` fails.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:http fields, messages and request options`.

---

### Task 12: `wasi:http` bodies and trailers — GCC + coverage gate

**Files:** Create `src/isoline/wasi/http/{Bodies.hpp, Bodies.cpp, Bodies_test.cpp}`; modify `HostMessages.*`.

**Interfaces:**
```cpp
namespace isoline::wasi::http {
using ErrorCode = generated::http::types::ErrorCode;
using TrailersHandle = std::unique_ptr<generated::http::types::IFields>;   // WIT `trailers` is an alias of `fields`
/// The guest's contents stream and trailers future as a core::http body source (D6).
class GuestBodySource final : public core::http::IBodySource { public:
    GuestBodySource(typed::StreamReader<uint8_t> contents, typed::FutureReader<std::expected<std::optional<TrailersHandle>, ErrorCode>> trailers,
                    std::optional<uint64_t> knownLength, std::size_t maxChunk); };
/// A core::http body reader as the guest's stream plus trailers future, pumped by a P12-spawned task holding the reader's share.
[[nodiscard]] HostResult<std::tuple<typed::Stream<uint8_t>, typed::Future<std::expected<std::optional<TrailersHandle>, ErrorCode>>>>
    consumeBody(typed::HostCall& call, std::shared_ptr<core::http::IBodyReader> body, typed::Future<std::expected<void, ErrorCode>> producerResult);
}
```
- Rows: `request.new(headers, contents, trailers, options)` and `response.new` (the `own` headers and
  options are `release`d to the host, P14a D6; returned future = the `writeBody` result, or for a message
  never sent, resolved when the guest drops it), `request.consume-body`, `response.consume-body`
  (static; consume the `own` message via `release`). `knownLength` comes from the guest's
  `content-length` (D5); a stream that does not match it → `HTTP-request-body-size` /
  `HTTP-response-body-size` with the actual size; trailers on a length-framed body → sent chunked.

- [ ] **Step 1: Failing tests** (core-cpp `InMemorySocketPair` + `ScriptedServer` from `HttpTestSupport.hpp`)
```cpp
TEST_CASE("Bodies.guestBodyWithTrailers")       // guest streams "abc", trailers {x: 1} → wire chunked with trailer x: 1
TEST_CASE("Bodies.declaredLengthHonoured")      // guest field content-length 3 and "abc" → wire Content-Length: 3 (from knownLength), not chunked, field not duplicated
TEST_CASE("Bodies.lyingLengthIsBodySize")       // content-length 5 and "abc" → future err(HTTP-request-body-size(3))
TEST_CASE("Bodies.consumeIncomingWithTrailers") // response "hello" + trailers → guest reads "hello", trailers future some({…})
TEST_CASE("Messages.headersSurviveConsumeBody") // [ASan] get-headers, then consume-body moves the request → the headers handle still reads every field
TEST_CASE("Bodies.neverReadIsBounded")          // 1 GiB response, guest never reads → host memory ≤ 2 × maxReadChunk; dropping the stream closes the connection (not re-pooled)
TEST_CASE("Bodies.endlessGuestBodyToSlowServer")// guest writes forever, server reads 1 byte/s → host memory ≤ one chunk; guest write pending (rendezvous)
TEST_CASE("Bodies.consumeTwiceTraps")           // second use of the consumed own<request> → UnknownHandle trap
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage.
  Mutation: let the headers child borrow the request object → `headersSurviveConsumeBody` fails under ASan.
- [ ] **Step 5: Commit** `feat(wasi): stream wasi:http bodies and trailers through core::http`.

---

### Task 13: `wasi:http/client#send`, TLS and policy

**Files:** Create `src/isoline/wasi/http/{HostClient.hpp, HostClient.cpp, Client_test.cpp, Tls_test.cpp}`, `src/isoline/wasi/policy/{PolicedConnector.hpp, PolicedConnector.cpp, PolicedConnector_test.cpp}`; modify `CMakeLists.txt` (`ISOLINE_WITH_TLS`, `tls` label), `CMakePresets.json` (TLS on in the presets that run `wasi-suite`).

**Interfaces:**
```cpp
namespace isoline::wasi::policy {
/// Resolves through @p resolver (policed), checks Connect for each candidate (a mapped address as IPv4), dials literals through @p inner; a denied-only result is PermissionDenied.
[[nodiscard]] std::unique_ptr<core::net::IConnector> makePolicedConnector(core::net::IConnector& inner, core::net::IAsyncAddressResolver& resolver, NetworkPolicy policy);
}
namespace isoline::wasi::http {
enum class TrustSource : uint8_t { System, PemFile };
struct TlsSettings { TrustSource trust = TrustSource::System; std::filesystem::path pemFile; };
/// The client TLS context for @p settings; built without ISOLINE_WITH_TLS it returns nullptr (https → configuration-error).
[[nodiscard]] core::async::Task<std::expected<std::shared_ptr<core::net::ITlsContext>, std::string>> makeClientTls(TlsSettings const& settings, WasiServices const& services);
}
```
- `send` (async): `request` released (`own`) → `http::OutgoingRequest` (origin from scheme + ASCII
  authority, target from `path-with-query` or `/` when `none`, head fields minus `content-length` and
  core-cpp's other framing fields, `GuestBodySource`, options' timeouts with `some(0)` → 1 ns) →
  `HttpClient::send` → `response` host object (immutable headers, `consumeBody` source). Error mapping
  by `witName`; every resolved address refused → `destination-IP-prohibited`; a lookup name refusal →
  `DNS-error { rcode: none, info-code: none }`. The pool is per `WasiHost`, whose policy is fixed (D2).

- [ ] **Step 1: Failing tests** (loopback `ScriptedServer`; TLS with `TlsLoopback` from core-cpp test support)
```cpp
TEST_CASE("Client.getRoundTrip")               // GET http://127.0.0.1:<port>/a?b → server saw "GET /a?b", Host header; guest reads status 200 and body
TEST_CASE("Client.pathNoneIsSlash")            // path-with-query none → server saw "GET /" (suite http-client-path-none)
TEST_CASE("Client.forbiddenHeadersNotSent")    // guest fields cannot hold "connection" → wire has core-cpp's framing only; guest "te" stripped
TEST_CASE("Client.timeoutsFromOptions")        // first-byte timeout 100 ms, silent server, manual clock → err(HTTP-response-timeout); some(0) → times out at once
TEST_CASE("Client.authorityLiteralAndTrailingDot") // authority "10.0.0.1:80" and "a.test.:80" (→ 10.0.0.1) with rule 127/8 → destination-IP-prohibited; no dial
TEST_CASE("Client.refusedIsConnectionRefused") // nothing listening → connection-refused
TEST_CASE("Client.policyDeniedDestination")    // name resolves to 10.0.0.1 (fake), rule 127/8 only → destination-IP-prohibited; no dial
TEST_CASE("Client.otherSchemeIsProtocolError") // scheme other("ftp") → HTTP-protocol-error
TEST_CASE("Client.keepAliveAcrossRequests")    // two sends to one origin → connector connects once
TEST_CASE("Tls.verifiesHostName")              // [tls] PEM trust of the loopback CA; "localhost" ok; certificate for other.test → TLS-certificate-error, server got 0 application bytes
TEST_CASE("Tls.ipLiteralAuthority")            // [tls] https://127.0.0.1:<port> with an IP-SAN certificate → ok, no SNI sent; DNS-SAN-only certificate → TLS-certificate-error
TEST_CASE("Tls.alertPayload")                  // [tls] server sends alert 40 → TLS-alert-received{alert-id some(40)}
TEST_CASE("Tls.selfSignedAndExpiredRefused")   // [tls] → TLS-certificate-error; no request byte sent
TEST_CASE("Tls.noTrustFailsClosed")            // [tls] --tls-trust <missing.pem> → setup error naming the file (run: 125); never an unverified context
TEST_CASE("Tls.withoutTlsBuildIsConfigurationError") // ISOLINE_WITH_TLS off → https → configuration-error
TEST_CASE("PolicedConnector.dialsLiteral")     // inner connector saw "127.0.0.1", TlsPeer still "localhost"
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS (with and without
  `ISOLINE_WITH_TLS`); wine (indicative; the CryptoAPI verifier is native-Windows-CI-only). Mutation:
  dial the name instead of the checked literal → `policyDeniedDestination` fails.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:http client send with TLS and the network policy`.

---

### Task 14: The `wasi:http` service and middleware worlds

**Files:** Create `src/isoline/wasi/http/{HostService.hpp, HostService.cpp, Service_test.cpp}`.

**Interfaces:**
```cpp
namespace isoline::wasi::http {
struct RequestStore { std::unique_ptr<component::api::ComponentStore> store; component::api::ComponentInstance instance; };
/// Everything one request's store needs, built per request (D9).
class IRequestStoreFactory { public: virtual ~IRequestStoreFactory() = default;
    [[nodiscard]] virtual core::async::Task<std::expected<RequestStore, std::string>> create() = 0; };
enum class ResponseProgress : uint8_t { HeadNotSent, HeadSent };
/// core::http handler serving each request with a fresh store and the guest's wasi:http/handler export.
class ComponentHttpHandler final : public core::http::IHttpHandler { public:
    ComponentHttpHandler(IRequestStoreFactory& stores, core::http::HttpLimits limits, typed::ICallObserver* observer);
    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::OutgoingResponse>> handle(core::http::IncomingRequest request) override; };
}
```
- Incoming request → immutable guest `request` with scheme `http` and authority from `Host` set (suite
  `http-service-uri`), path from the target, body via `consumeBody` → `handler::Exports::bind(instance,
  observer)` (the recorder sees `(handle, Export)`) → `handle` → `response` → `OutgoingResponse`
  (`GuestBodySource`). A guest `error-code` → 500 (502 for `destination-*`/`connection-*`, 504 for
  timeouts: `ResponseStatusRows`); a trap with `HeadNotSent` → 500 and that store only; with `HeadSent`
  → the connection is aborted (no terminating chunk). The store's end of life (grace, lockdown) is
  `serve`'s (Task 16). Middleware: `defineForwardingHandler` (D9).

- [ ] **Step 1: Failing tests** (fixtures from the pinned suite's `http-service*.wasm`)
```cpp
TEST_CASE("Service.staticAndNotFound")          // http-service: GET / → 200 "hey\n" text/plain; GET /whatever → 404; POST → 405
TEST_CASE("Service.echoStreamsBody")            // http-service-echo: 1 MiB POST with content-length → identical body, peak host memory ≤ 4 × chunk
TEST_CASE("Service.schemeAndAuthoritySet")      // guest reads scheme http and authority "127.0.0.1:<port>"
TEST_CASE("Service.trapIsolated")               // a guest trapping on /boom before the head → 500; next request 200 (fresh store)
TEST_CASE("Service.trapAfterHeadAborts")        // guest sends the head, then traps mid-body → client sees a truncated chunked body (connection closed), never a 500
TEST_CASE("Service.errorStatusRows")            // err(connection-timeout) → 504; err(internal-error) → 500
TEST_CASE("Service.exportReachedIsRecorded")    // recorder → (wasi:http/handler#handle, Export) once per request
TEST_CASE("Middleware.forwardsThroughClient")   // middleware fixture imports handler → host forwards to a loopback upstream; denied → 502; recorder → (handle, Import)
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: answer 500 after
  the head → `trapAfterHeadAborts` fails.
- [ ] **Step 5: Commit** `feat(wasi): serve wasi:http service and middleware components`.

---

### Task 15: `isoline serve` — lifecycle, termination and drain; network flags of `run` — GCC + coverage gate

**Files:** Create `src/isoline/cli/{ServeVerb.cpp, ServeVerb_test.cpp, NetworkOptions.hpp, NetworkOptions.cpp, NetworkOptions_test.cpp, TlsOptions.hpp, TlsOptions.cpp}`; modify `Verbs.cpp` (row), `ComponentRun.cpp` (network policy into `makeNativeWasiServices`, sockets/http defined, `run` of a handler-only component → 126 "use isoline serve"), `docs/cli.md`.

**Interfaces:**
```cpp
namespace isoline::tool {
struct NetworkOptionRow { std::string_view flag; std::optional<wasi::policy::NetworkOperation> operation; std::string_view help; };   // D10; --allow-lookup and --inherit-network have no operation
inline constexpr auto NetworkOptionRows = std::to_array<NetworkOptionRow>({ /* --allow-connect, --allow-bind, --allow-listen, --allow-lookup, --inherit-network */ });
[[nodiscard]] std::expected<wasi::policy::NetworkPolicy, std::string> networkPolicyFrom(VerbArguments const& arguments);
struct ServeOptionRow { std::string_view flag; std::string_view valueName; std::string_view defaultValue; };
// --listen 127.0.0.1:8080, --max-connections 1024, --max-concurrent-requests 256, --max-queued-requests 1024, --drain-timeout 10s,
// --request-timeout 30s, --post-response-grace 1s, --memory-budget 4GiB; serve also takes P14a's GrantOptionRows (--env, --dir, --wasi-call-log), NetworkOptionRows and --tls-trust
[[nodiscard]] core::async::Task<ProcessExitCode> serveVerb(VerbContext& context, VerbArguments const& arguments);
}
```
- `serve`: create termination requests first (`makeTerminationRequests`; refusal → 125) → load once
  (cache as `run`; warnings held) → refuse a component without the `wasi:http/handler` export (126) →
  listen (failure → 125 naming the address) → print `isoline: serving http://<addr>:<port>/` as the
  first stderr line (actual port for `:0`), then the held warnings → `serveHttp` with
  `ComponentHttpHandler` (guest stdin EOF, `wasi:cli` defined, grants from the rows), racing
  `waitForRequest()` → close the listener, close idle keep-alive connections at once, drain until
  `--drain-timeout`, interrupt (Task 16's watchdog) what remains, exit 0, saying so on stderr.

- [ ] **Step 1: Failing tests** (spawned `isoline` processes killed by recorded PID; deadlines)
```cpp
TEST_CASE("Serve.firstLineIsTheUrl")            // --listen 127.0.0.1:0 with a cache warning provoked → first stderr line matches "http://127.0.0.1:<n>/", the warning after; GET → 200
TEST_CASE("Serve.sigintDrainsAndExitsZero")     // [threading][posix] request in flight (slow guest), SIGINT → response completes, exit 0 within the drain timeout
TEST_CASE("Serve.idleKeepAliveClosedAtOnce")    // an idle keep-alive client, SIGINT → connection closed < 100 ms, exit 0 < 1 s (runner's 5 s)
TEST_CASE("Serve.ctrlBreakStops")               // [windows-native] child in its own process group, CTRL_BREAK_EVENT → exit 0
TEST_CASE("Serve.connectionCap")                // --max-connections 2 → third connection waits until one closes
TEST_CASE("Serve.slowlorisClosed")              // 1 byte per 11 s head → closed with 408 by headTimeout (manual clock in-process variant)
TEST_CASE("Serve.envAndCliImports")             // --env HTTP_SERVER_X=1 → the guest's wasi:cli/environment sees it; stdin reads EOF
TEST_CASE("Serve.callLogWritten")               // --wasi-call-log → (handle, Export) and every reached import logged
TEST_CASE("Serve.notAServiceIs126")             // a command component → 126 "not a wasi:http/service component"
TEST_CASE("NetworkOptions.parse")               // "--allow-connect 127.0.0.1:80", "--allow-lookup *.example.com", "--inherit-network" → policy rows; bad CIDR → message
TEST_CASE("RunComponent.handlerOnlyIs126")      // run of a service component → 126 "use isoline serve"
TEST_CASE("RunComponent.defaultDeniesNetwork")  // sockets guest without flags → access-denied seen by the guest
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage;
  wine; qemu; native Windows CI decides `ctrlBreakStops`. Mutation: print the URL after loading →
  `firstLineIsTheUrl` fails.
- [ ] **Step 5: Commit** `feat(tool): add isoline serve and network grants for run`.

---

### Task 16: `isoline serve` — resource bounds

**Files:** Create `src/isoline/cli/{ServeBounds.hpp, ServeBounds.cpp, ServeBounds_test.cpp, RequestWatchdog.hpp, RequestWatchdog.cpp, RequestWatchdog_test.cpp}`, `benchmarks/ServeInstantiationBenchmark.cpp`; modify `ServeVerb.cpp`, `docs/cli.md`, `docs/performance.md`.

**Interfaces:**
```cpp
namespace isoline::tool {
struct ServeLimitRow { std::string_view limit; uint64_t value; };   // serve-specific ComponentLimits: maxFibers 16, memory/table caps, …
inline constexpr auto ServeLimitRows = std::to_array<ServeLimitRow>({ /* D9 */ });
/// Worst-case bytes of one request's store under the serve limits: declared memory maxima (clamped) + fiber stacks + concurrency state.
[[nodiscard]] uint64_t worstCaseStoreBytes(component::api::Component const& component, component::api::ComponentLimits const& limits);
enum class Admission : uint8_t { Queued, Admitted, Refused /* 503 */ };
class ServeAdmission { public: ServeAdmission(uint32_t maxConcurrent, uint32_t maxQueued, uint64_t memoryBudget, uint64_t perStoreBytes);
    [[nodiscard]] core::async::Task<Admission> admit(); void release() noexcept; };   // a slot is held until the store is destroyed
/// A CLI-owned std::thread (explicit stop and join) that calls a store's interrupt() at its deadline; thread-safe registration.
class RequestWatchdog { public: explicit RequestWatchdog(core::platform::IClock& clock); ~RequestWatchdog();   // stops and joins
    [[nodiscard]] uint64_t arm(std::chrono::nanoseconds deadline, std::shared_ptr<isoline::api::Interrupter> interrupter); void disarm(uint64_t ticket) noexcept; };
}
```
- Per request: `admit()` → store with `ServeLimitRows` → watchdog armed for `--request-timeout` → handle
  → after the response body ends, `--post-response-grace`, then lockdown, `quiescent()` (bounded by the
  watchdog), destruction, `release()`. Drain overrun arms every live store's deadline at once.
- Perf row: `benchmarks/ServeInstantiationBenchmark` measures per-request store creation (memories mapped, data
  segments copied, start functions, preopens reopened) for `http-service.wasm`, recorded in
  `docs/performance.md`; P8's cache removes compilation only (no pooling, no copy-on-write).

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Serve.cpuSpinnerInterrupted")        // [threading] handler loops forever; --request-timeout 1s → that request gets 500 within 2 s; a concurrent GET / still answered
TEST_CASE("Serve.lingeringTaskEnded")           // guest spawn_local task that never ends after the response → store destroyed after the grace (live stores 0)
TEST_CASE("Serve.storesFreedAfterResponse")     // 100 sequential requests → live stores 0 after each (factory counter)
TEST_CASE("Serve.queueThen503")                 // --max-concurrent-requests 1, --max-queued-requests 1, three slow requests → one served, one queued then served, one 503
TEST_CASE("Serve.memoryBudgetAdmits")           // --memory-budget = 2.5 × worst case → at most 2 stores live; others queued
TEST_CASE("Serve.drainOverrunInterrupts")       // handler never answers; SIGINT, --drain-timeout 1s → interrupted, stderr says so, exit 0
TEST_CASE("RequestWatchdog.joinsOnDestruction") // [threading] armed tickets pending, watchdog destroyed → thread joined, no interrupt after destruction
TEST_CASE("ServeBounds.worstCaseFromLimits")    // a component declaring 4 GiB memory max under a 64 MiB serve cap → counted as 64 MiB + fibers
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `clang-tsan`; wine; qemu;
  the perf row recorded. Mutation: skip the deadline → `cpuSpinnerInterrupted` fails at its deadline;
  release the slot at response end → `memoryBudgetAdmits` fails.
- [ ] **Step 5: Commit** `feat(tool): bound isoline serve by deadline, grace, admission and memory budget`.

---

### Task 17: The wasi-testsuite for sockets and http

**Files:** Modify `tests/wasi/{isoline_adapter.py, SuiteGroups.py, run-wasi-testsuite.py, CMakeLists.txt, README.md}`, `docs/conformance.md`.

**Interfaces:** the adapter declares `wasi:http/service`; `sockets` group rows add `--inherit-network`
(the reference adapter's `inherit-network`); `http` rows add `--allow-connect 127.0.0.1:*` and
`--allow-lookup localhost`, pass the runner's `HTTP_SERVER_*` environment through `--env`, and run
`needsServe` guests as `isoline serve --listen 127.0.0.1:0 [--env …] [--wasi-call-log …] <guest>`
(every http test is in the `wasi:http/service` world, client tests included); CTest
`wasi-suite-sockets`, `wasi-suite-http`; the zero-skip check covers all six groups.

- [ ] **Step 1: Failing tests:** the two new CTest entries, red.
- [ ] **Step 2: Run** `ctest --preset clang-asan -L wasi-suite` → FAIL.
- [ ] **Step 3: Implement**; fix every red test at its cause in the owning task's code, each with a
  reproducing unit test first, listed in the commit body (expected among them: `http-client-path-none`,
  `http-service-uri`, which wasmtime xfails and Isoline must pass).
- [ ] **Step 4: Run** → PASS on Linux (TLS preset); wine and qemu runs reported; CI macOS, Windows,
  FreeBSD natively.
- [ ] **Step 5: Commit** `test(wasi): run the pinned wasi-testsuite for sockets and http`.

---

### Task 18: Closing the 100 % check across all six packages — GCC + coverage gate

**Files:** Modify `tests/wasi/{Substitutes.hpp, Coverage_test.cpp}` (`ServiceRequirementRows` gain `wasi:sockets/`, `wasi:http/`), `scripts/wasi-coverage.py` (`--scope all` default), `.github/workflows/*` (the `wasi-coverage` job required; each OS uploads its call log and JUnit report from the TLS build), `docs/conformance.md`, `docs/wasi-coverage.md` (generated).

- [ ] **Step 1: Failing tests:** `Coverage.witEqualsBound` and `Coverage.linkerSatisfiesEveryImport`
  with `ScopeRow::NotYetImplemented` removed (all 128 obligations bound, all dummy worlds satisfied);
  `wasi-coverage --scope all` over the Linux log and report.
- [ ] **Step 2: Run** → FAIL (sockets/http substitutes missing). **Step 3: Implement:** substitute rows
  only for obligations the suite cannot reach, each with its test, `Native` services and reason (e.g.
  option setters the suite does not call; `(handler#handle, Import)` reached only by
  `Middleware.forwardsThroughClient`).
- [ ] **Step 4: Run** → PASS; `gcc-debug`; coverage; CI's `wasi-coverage` green with all four OS logs and
  reports. Mutation: unbind one function → `witEqualsBound` names it.
- [ ] **Step 5: Commit** `test(wasi): close the mechanical WASI 0.3 coverage check over every package`.

---

### Task 19: Hostile inputs and fuzzing at the network boundary

**Files:** Create `tests/fuzz/WasiHttpFieldsFuzzer.cpp`, `tests/memory/WasiNetworkMemory_test.cpp`; modify `tests/fuzz/CMakeLists.txt`.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("HttpMemory.headerBomb")             // incoming response with 100'000 small headers → HTTP-response-header-section-size; peak ≤ 2 × maxHeadBytes
TEST_CASE("HttpMemory.trailerBomb")            // 1 MiB of trailers → HTTP-response-trailer-section-size
TEST_CASE("HttpMemory.manyRequestsInFlight")   // guest starts sends until refused → connection-limit-reached / caps; host memory ≤ budget
TEST_CASE("SocketMemory.receiveHugeLength")    // guest posts 2^28 − 1 for receive → chunks ≤ maxReadChunk
TEST_CASE("SocketMemory.pendingAcceptsBounded")// 10'000 connects to a never-reading guest listener → backlog-bound, host memory ≤ budget
TEST_CASE("SocketMemory.droppedHandlesUnderStreams") // [ASan] 500 sockets each with live send/receive streams, handles dropped first → streams complete, LSan clean
```
  `wasi_http_fields`: arbitrary `fields` operations (decoded from fuzz bytes) against a model;
  invariants: no CR/LF/NUL accepted, immutability holds, size cap holds, children outlive parents.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** fixes at their cause; run the fuzzer 30 minutes
  (`-rss_limit_mb=4096`), commit seeds to `tests/fuzz/seeds/isoline_wasi_http_fields_fuzzer/` and findings to `tests/fuzz/regressions/isoline_wasi_http_fields_fuzzer/`.
- [ ] **Step 4: Run** → PASS. Mutation: drop the fields size check → `headerBomb`'s guest-side variant fails.
- [ ] **Step 5: Commit** `test(wasi): bound host memory at the sockets and http boundary`.

---

### Task 20: Documentation, final verification, PR — GCC + coverage gate

**Files:** Modify `docs/wasi.md` (sockets, http, the policy per `WasiHost`, mapped addresses and
implicit binds, TLS settings and the non-TLS build, error-mapping tables, the flow-info and `ENOTCONN`
notes, `content-length` and framing fields, middleware forwarding, `@unstable` exclusion),
`docs/cli.md` (`serve`, its bounds and termination per OS, network and TLS flags), `docs/embedding.md`
(`WasiHttp`, `NetworkPolicy`, `ISocketFactory`, the policed seams), `docs/performance.md` (the serve
row), `docs/conformance.md` (**the 100 % WASI 0.3 claim** per D11), `README.md`.

- [ ] **Step 1:** Full gate: `clang-asan` + `clang-tsan`, `gcc-debug`, `gcc-release`, coverage,
  clang-tidy, clang-format, `clangcl-cross-debug` (wine), `clang-aarch64-cross` (qemu, both CPUs),
  `ctest -L wasi-suite` and `-L tls` on the TLS preset, `ctest -L lint`.
- [ ] **Step 2:** `/simplify`, then `/code-review` on the branch (in the worktree); fix every finding.
- [ ] **Step 3:** Rebase onto `origin/master`, push, open the PR with `docs/wasi-coverage.md`, drive CI
  green on every tier-1/tier-2 job; the claim lands only with native macOS, Windows and FreeBSD green.
- [ ] **Step 4: Commit** `docs(wasi): claim 100 % WASI 0.3 for the TLS build on every tier-1 OS`.

## Plan review resolution

Review `2026-11-26-isoline-p14-review.md` (2 Critical, 6 Important, 19 Minor): 27 fixed, 0 declined.

- **C1** P14a (D9, Tasks 11, 16–17) over P13 Task 18b; nothing here.
- **C2** Fixed: sockets, listeners, body readers and fields data held by `shared_ptr`, pumps keep a share (D4, D5, D6); `Tcp.acceptStreamDroppedClosesListener` replaced by `Tcp.listenerClosesAfterLastHandle` per the WIT; `Tcp.socketDroppedStreamsContinue`, `Tcp.listenStreamKeepsListener`, `Messages.headersSurviveConsumeBody` (Tasks 7, 8, 12); `Pump.descriptorDroppedWhileReading` in P14a.
- **I1** P14a (D6) and P12 (`createConcurrent`); this plan uses P12's `spawn`.
- **I2** P14a (Tasks 8–10); here the accept stream and trailers use its `HandleCodec`.
- **I3** P14a (Tasks 2–4).
- **I4** Fixed: WASI's forbidden set only, `content-length` → `knownLength` (D5, Tasks 11–13); mapped addresses `invalid-argument` before the policy (D2, Tasks 7, 9, 10); UDP FIFOs, no per-destination cache (D4, Task 9); TCP send/receive once ever (Task 8); implicit-bind rows (D2, Tasks 5, 7, 10); policy per `WasiHost` (D2); IDNA profiles row, honest task sizing, no IDNA on the authority (D1, Tasks 1–2, 11).
- **I5** Fixed here for http: `serve` takes `--wasi-call-log`, `--env` and defines `wasi:cli`; the handle binder records `(handle, Export)` (D9, Tasks 14–15, 17); the rest in P14a.
- **I6** Fixed (ruling 4): watchdog deadline via `interrupt()` on a joined `std::thread`, post-response grace, serve limits and memory admission, perf row, process-wide lookup cap (D3, D9, Tasks 5, 16); self-pipe `sigaction`, partition with `SignalHandler`, own process group + CTRL_BREAK, idle keep-alives closed at once (D1, Tasks 3, 15).
- **M1** Fixed: 31 rows and `request-options.*` 8 (Task 11); P14a's counts there.
- **M2** P14a (D10) and P8.
- **M3** P14a (Task 17).
- **M4** P14a (Task 13).
- **M5** P14a (Task 17).
- **M6** Fixed here for `serve`: guest stdin is EOF (D9, Task 15); remainder in P14a.
- **M7** Fixed: URL first, load warnings held (D9, Task 15).
- **M8** Fixed: `path-with-query none` → `/`, scheme and authority set, `some(0)` → 1 ns, abort after the head, queue then 503 (D7, D9, Tasks 11, 13, 14, 16).
- **M9** Fixed: `send(none)` unconnected, backlog while connecting/connected, failed connect closes, UDP reconnect (D4, Tasks 7, 9).
- **M10** P14a (Task 16).
- **M11** Fixed: FreeBSD trust rows and IP-literal verification without SNI in core-cpp v0.25.0 (D1, Task 4), `Tls.ipLiteralAuthority` (Tasks 4, 13).
- **M12** P14a (Tasks 5, 19).
- **M13** P14a (Task 1).
- **M14** P14a (Task 1).
- **M15** P14a (Task 4).
- **M16** P14a (renames).
- **M17** Fixed: the old Task 1 split into Tasks 1–4; `serve` split into Tasks 15–16; Contour's re-vendor moved to P9 (D1, Task 4).
- **M18** P14a; `serve`'s watchdog and services stay CLI-side.
- **M19** P14a; IDNA and NFC here are iterative with input caps (Tasks 1–2).
