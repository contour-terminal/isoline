# Isoline P14a / P14b plan review

Reviewed 2026-11-26 against: spec rev. 3, roadmap, P13 WASI map (incl. the UDP notes), the P13 code in
`core-cpp-p13` (HEAD `35de2ca`), P12 as revised (22:57) and its review, P11, P10, P8, the checklist, WASI
`v0.3.2` (`bdadbbb8`), wasi-testsuite `a7b7e2a6` / prebuilt `de056c60`, `WIT.md` at CM `f78ac03c`, and
wasm-tools `v1.263.0` (`7a2fa422`) sources.

**Counts:** 2 Critical, 6 Important, 19 Minor.

**Verified:** WASI tag `v0.3.2` = `bdadbbb8`; the testsuite has no tags, `a7b7e2a6` = 2026-11-20T08:05:56Z,
`de056c60` merges it, 55 wasip3 guests, `wkg.lock` pins `=0.3.2`. Function count: 91 `func` + 30 `async func` +
7 `static func` + 2 constructors = 130; per package cli 12, clocks 9, filesystem 26, http 37, random 5,
sockets 41; every gate is `@since(version = 0.3.0)` except `wasi:clocks/timezone` (`@unstable`, 3 functions)
→ **127**.

## Critical

### C1. The key-directory guard cannot be built as specified, and the fallback is bypassable (P14a D8, Tasks 15–16)

- **No real ancestors.** `checkGrantAgainstKeyDirectory(IDescriptorFileSystem&, grant, keyDirectory)` has only
  `openPreopen` + `isSameObject`. core-cpp's beneath resolution refuses `..` above a root by design, so no real
  ancestor chain is reachable. What remains is opening the *lexical* ancestors of two path strings. That is
  path logic the plan bans (and its `std::filesystem` grep flags), and it is wrong under symlinked components.
- **The bypass.** P8 puts the key in `<configHome>/isoline`. With `~/.config → /data/dotfiles/.config`
  (stow/yadm/home-manager), `--dir /data/dotfiles` contains the key directory, but no lexical ancestor of
  `~/.config/isoline` opens to `/data/dotfiles`. The grant is accepted, the guest reads `cache.key`, and it
  forges MAC'd cache entries that a later `run` executes (spec §14 rules 3/8, §4 "a tampered cache entry that
  executes"). `KeyDirectoryGuard.symlinkedGrant` covers a symlinked *grant* only, not a symlinked component of
  the key path.
- **TOCTOU.** The guard opens the grant by path, then `WasiContext::create` opens it again by path. That
  violates the plan's own rule "decide on the opened handle".
- **Fix.**
  - Add a core-cpp primitive to **P13 now** (still open, before v0.24.0):
    `IDescriptorFileSystem::relation(IDescriptor const&, IDescriptor const&) → Task<FsResult<{Same,
    FirstContainsSecond, SecondContainsFirst, Unrelated}>>`. It walks real parents: `openat(fd, "..")` to the
    root on POSIX; on Windows, `GetFinalPathNameByHandleW(FILE_NAME_NORMALIZED)` + `FILE_ID_INFO` per ancestor,
    because NtCreateFile has no relative `..`.
  - Apply the guard to the **opened preopen descriptors** (a hook in `WasiContext::create`, or pre-opened
    descriptors passed in), against the key-directory handle P8's `ToolCache` already holds.
  - Fail closed when identity is unavailable (FAT/SMB zero or unstable file IDs).
  - Guard `--read-only-dir` too.
  - Tests: a key path through a symlinked component; a swap between check and open.
- **Same root cause.** WIT 0.3.2 `readlink-at` must fail `not-permitted` when the target is absolute or rooted.
  core-cpp returns the target "as stored" (`posix/PosixDescriptor.cpp:654`), and "rooted" per OS is path logic
  P14 may not add. Add it to core-cpp (PathPolicy already has `volumeSeparators`) plus a test in Task 15.

### C2. Pumps outlive the handle they read from: a guest-triggered use-after-free (P14a D6 W2, Tasks 10/13/14; P14b D4/D5, Tasks 4/5/9)

- **The bug.** W2 destroys the host object when its last `own` drops. `HostDescriptor` owns
  `unique_ptr<core::fs::IDescriptor>`, and `HostTcpSocket` keeps `ISocket`/`IListener` in a variant. The pumps
  spawned by `read-via-stream`, `write-via-stream`, `append-via-stream`, `read-directory`, TCP
  `send`/`receive` and `listen` keep calling those objects after the sync call returned.
- **Why the guest can do it.** Dropping the descriptor or socket while its stream lives is legal. For TCP the WIT
  is explicit: "Send/receive streams remain functional after the original tcp-socket handle is dropped … The OS
  socket is closed only after the last handle is dropped." A guest that drops the handle makes the parked pump
  resume into a destroyed object.
- **A test asserts the opposite of the WIT.** `Tcp.acceptStreamDroppedClosesListener` expects the listener to
  close while the socket handle is still held.
- **HTTP has the same shape.** `consume-body` "will move the request, but references to headers or request
  options acquired from it previously will remain valid". Children must share the data, not borrow the parent
  object.
- **Fix.**
  - Hold the core-cpp objects (descriptor, socket, listener, fields storage) by `shared_ptr`; pumps keep a share;
    the host object is only the handle.
  - Tests (ASan): `Pump.descriptorDroppedWhileReading`, `Tcp.socketDroppedStreamsContinue`,
    `Tcp.listenStreamKeepsListener`, `Messages.headersSurviveConsumeBody`.

## Important

### I1. P12 now builds W1; W3 targets a constructor P12 removed (P14a D6/Task 6 vs P12 Tasks 16, 17, 19)

- **W1 is duplicated.** P12 Task 19 adds `spawn(Task<void>)` on `ComponentStore` and
  `AsyncHostComponentContext`. It is counted in its own `maxBackgroundHostTasks`, stopped at lockdown and
  awaited by `quiescent()` (`BackgroundTasks.*`). Task 17 adds the production `PumpedExecutor`. P14a's W1
  builds the same seam with a different cap (`HostTasks.countedAsPendingCalls` contradicts P12) and a different
  error type (`canonical::Trap` vs `ComponentCallError`).
- **W3 has the wrong target.** It adds a constructor parameter, but P12 replaced the constructor with
  `createConcurrent(engine, allocator, config, services, observer) → expected`. `ConcurrencyServices{loop,
  LoopInterruptWake}` (Task 16) is also P12's old shape: it is now `{IExecutor&, shared_ptr<IInterruptWake>,
  ISynchronousDrive*}`, and `LoopInterruptWake::create` returns a wake plus a listener.
- **Who owns what.**
  - **W1 → P12** (already done). P14a drops W1 and its four `HostTasks.*` tests. Sync WIT functions reach
    `spawn`/`newStream` via P11's `HostComponentContext::store()`.
  - **W3 → P12, now**: add `std::unique_ptr<IEmbedderState>` to `createConcurrent` while that signature is
    being revised, rather than breaking it later.
  - **W2 → P14a.** P12 has nothing, and P11's `IHostResourceDestructor::destroy(rep)` has no store. Add
    `release(type, rep) → unique_ptr<IHostObject>` for `own` parameters that move to the host
    (`consume-body(this)`, `client#send(request)`, `request.new(headers, options)`); Task 6 lacks it.

### I2. Generator shape gaps (P14a D4/D5, Tasks 7–9)

- **(a) Handles inside other types.** WASI returns `list<tuple<descriptor, string>>`, `option<terminal-input>`,
  `result<stream<tcp-socket>, …>`, `tuple<request, future<…>>` and `future<result<option<trailers>, …>>`, and
  takes `own` parameters. D4 adopts only top-level returns, and P11's `TypeOf` rows are context-free. The
  generator needs store-aware lift/lower for handles at any depth, including stream elements a pump writes.
- **(b) Resource identity.** `define(Linker&, shared_ptr<IHost>)` runs per interface, and `objectBacked(name)`
  mints a new identity per call. preopens' `descriptor` then differs from types' `descriptor` (P11: identity is
  the shared token). The builder would reach for a static, which is a global (DI rule). Fix: a generated
  per-world `ResourceTypes` struct, built once by `WasiHost` and passed to every `define`.
- **(c) Three worlds in one output directory.** One `BoundFunctions.cpp` per world breaks the one-definition
  rule; shared interfaces are emitted three times; middleware both imports and exports `handler`. Fix: generate
  one synthetic union world (`include wasi:cli/command; include wasi:http/middleware;`). It is valid because no
  plain names clash.
- **(d) MSVC.**
  - The UCRT defines `stdin`/`stdout`/`stderr` as object-like macros (`(__acrt_iob_func(n))`), so the namespaces
    `generated::cli::stdout` etc. fail to compile on MSVC. Apple/BSD libc map them to `__stdoutp`.
    `<combaseapi.h>` defines `interface`, which also hits `wit::Resolve::interface()`.
  - Add C-library and Windows-SDK macro rows to `ReservedWordRows`.
  - Use `/bigobj` for the http TU.
  - Run `WasiBindings.compileClean` with native cl.exe: clang-cl under wine checks the STL, not MSVC's front end
    or its C4xxx warnings.
- **Lint.** Checking in the bindings and diffing a regeneration is sound. Add `.gitattributes eol=lf` for
  generated and golden files (CRLF checkouts fail the diff). Use `DisableFormat` in those directories instead
  of making the emitter a clang-format-22 fixed point (22 vs 23 drift).

### I3. WIT reader correctness (P14a D1/D2, Tasks 2–5)

- **Versions don't lex.** There is no version token. After `@`, `0.3.0-rc-2025-09-16` fails at `-`
  (InvalidCharacter) or at `2025` (a word may not start with a digit). Scan versions contextually after `@` and
  after `version =`.
- **Worlds are incomplete.** WIT.md at the pin allows `use` and type definitions in worlds, plus named imports
  (`import name: path`). `ast::WorldItem` has no `use`, and `World` keys imports by `InterfaceId` only. Add
  wit-parser's key {plain name | interface}: interface names de-duplicate, plain names conflict.
- **A test expects the wrong result.** `with` cannot rename interface names (WIT.md "Name Conflicts and
  `with`"). `Resolver.includeRenames` (`include wasi:cli/imports with { stdin as input }`) must be *refused*;
  test renaming with `import a: func()` instead.
- **Gates.**
  - WASI's own http WIT has ungated members inside gated items (`resource fields { constructor(); … }`, the
    `service` world items). WIT.md's "contained items must be compatibly gated" rule would refuse them. State
    that ungated items inherit their container's gate and that the rule is not enforced (as wit-parser).
  - Add a test that an included world with a gated-out import resolves cleanly. The suite enables
    `clocks-timezone` to work around wasm-tools#2285.
- **Version matching.** "A semver-compatible version among the supplied ones" should be an exact match, as in
  wit-parser. Semver is P11 D8's link-time concern; otherwise `@1.0.0` silently binds to 1.2.0's types.

### I4. P14b semantics conflict with the WIT and the pinned suite (D2, D4, D5, D1; Tasks 1–10)

- **HTTP fields.**
  - D5 forbids `isFramingField` plus its rows, and P13 D7's framing set includes `Content-Length` and `TE`.
    http-service, http-service-echo and http-client all `append("content-length", …).unwrap()`, so they fail.
    D6 and `lyingLengthIsBodySize` also rely on a guest-set content-length.
  - Fix: forbid only WASI's set. Keep `content-length` in guest fields, strip it from the head and pass it as
    `knownLength`.
  - The suite's forbidden list is connection, keep-alive, proxy-authenticate, proxy-authorization,
    proxy-connection, transfer-encoding, upgrade, http2-settings, host. `ForbiddenFieldRows` lacks three of
    them, so "as wasmtime's default" is wrong.
- **IPv4-mapped addresses.** The WIT and four suite tests (tcp-bind, tcp-connect, udp-bind, udp-connect)
  require `invalid-argument` for mapped addresses at bind/connect. D2's "checked as IPv4" and
  `NetworkEscape.mappedAddresses` "[::ffff:127.0.0.1] → allowed" contradict that. Validate arguments before the
  policy; keep mapped-as-IPv4 for HTTP literals and the connector only.
- **UDP.** The map's note "P14 serialises one receive/send at a time" is not in Task 6: no FIFO queue, no test.
  Concurrent async `send`s will hit core-cpp's one-in-flight refusal. The per-destination "cached per remote"
  table is unbounded (a guest grows it per destination); drop or cap it.
- **TCP.** "One each at a time": the WIT says at most once per socket, ever. A second `receive` gets a closed
  stream and `err(invalid-state)`.
- **Policy holes.**
  - Implicit binds are unspecified: `listen` without `bind` (the suite's `test_without_bind`), `connect`, UDP
    `connect`/`send`. A guest allowed `--allow-listen 127.0.0.1:8080` that listens unbound gets
    `0.0.0.0:random`. Windows has to emulate the implicit bind anyway.
  - `Grants.network` is per context, but the factories and connector take one policy at construction, and
    `HttpClient`'s pool is shared across stores. A pooled connection then skips the connect-time check for a
    store with a narrower policy. Either make the policy per `WasiHost` (and drop it from `Grants`), or check
    per call and key the pool by policy.
- **IDNA (Task 1).** It is needed (the WIT requires it), and core-cpp is the right home. But:
  - `UseSTD3ASCIIRules + CheckHyphens + VerifyDnsLength` refuse `_dmarc.x` and `r3---sn-….googlevideo.com`,
    which wasmtime accepts (url crate = WHATWG, beStrict=false). Make the flags an options row; test
    IdnaTestV2 under its own flags; use WHATWG non-strict flags plus an explicit DNS length check for WASI.
  - UTS #46 also needs NFC, Bidi_Class, Joining_Type and CCC/General_Category tables, not just
    `IdnaMappingTable.txt`. Task 1 is undersized; libunicode already has a normalization generator.
  - Don't apply IDNA to the http authority: an RFC 3986 reg-name is ASCII, and wasmtime refuses a Unicode
    authority.

### I5. The 100 % mechanism and the runner adapter (P14a D10/D11, Tasks 17–18; P14b Tasks 13–14)

- **Substitutes prove nothing per OS.** The script only checks that `testName` appears in `--list-tests`. A
  substitute that SKIPs (symlink privilege, no `::1`) or runs on `InMemoryDescriptorFileSystem` still "covers"
  the function on Windows. Require each OS's JUnit result (passed, not skipped), and native services for
  functions that touch the OS.
- **`serve` writes no call log.** `ServeOptionRow` has no `--wasi-call-log`, yet every http test runs under
  `serve`: all of them are in the `wasi:http/service` world, client tests included. All 37 http rows would
  become substitutes. The recorder must also fire in the export binders (`run`, `handle`).
- **Key the table by (path, direction).** `handler#handle` is two obligations (export binder, forwarding
  import): 128 rows, not 127.
- **The runner can't select by proposal.** Its CLI is `-t` dirs, `-r` adapter and `--expectations` (a skip
  counts as SKIP). Only the sockets/http tests carry `"proposals"`; cli/clocks/random/filesystem tests carry no
  metadata, and random, monotonic-clock, wall-clock, multi-clock-wait, cli-stdio and cli-terminal have no JSON
  at all. The wrapper must stage per-group suite directories from an explicit name table. An adapter that
  raises in `compute_argv` crashes the whole run (nothing catches it).
- **Runner timeout.** The default per-test timeout is 5 s (`get_timeout_seconds`), too short for a first
  uncached compile under ASan, wine or qemu. Define it, scaled by an environment variable, and warm the cache.
- **http under `serve`.** The http tests import `wasi:cli/environment` (the `http-test` world) and read
  `HTTP_SERVER_*`. `serve` therefore needs `--env` (`GrantOptionRows`) and the wasi:cli imports (the wasmtime
  adapter passes `-Scli`).
- **Python packages.** The runner needs `requests` and `colorama`; fetch and pin them.

### I6. `serve` resource bounds and termination requests (P14b D1, D9; Tasks 1, 11, 12)

- **One thread for every request.** One loop thread drives every store (P12 affinity), and turns are bounded
  by resumes, not time. A CPU-spinning handler blocks every request and the SIGINT awaitable; stop tokens don't
  stop guest code. Add a per-request deadline enforced by `interrupt()` from a CLI-owned watchdog thread
  (`--request-timeout`). Drain overrun must interrupt, too.
- **Store lifetime is unbounded.** A store is destroyed after the response body and `quiescent()`, so a guest
  `spawn_local` task that never ends keeps it forever. If the concurrency counter drops at response end, stores
  leak per request (host OOM, §4). If it doesn't, 256 hung requests stop the server. Add a post-response grace
  period, then lockdown.
- **Total memory is unbounded.** Per-store caps × 256 requests, with `maxFibers` 256 × 1 MiB + 64 KiB of fiber
  stack per store. Add serve-specific `ComponentLimits` and admission by memory budget.
- **"P8's cache makes instantiation cheap" is unmeasured.** The cache removes compilation only; every request
  still maps memories, copies data segments, runs start functions and reopens preopens through the pool. There
  is no pooling and no copy-on-write. Add a perf row in Task 12. Resolver jobs share `WasiServices::blocking`
  with fs, so a stalled `getaddrinfo` starves file I/O across requests: cap lookups process-wide.
- **Termination requests.**
  - Needed on POSIX: the suite sends SIGINT and expects exit 0. On Windows the runner calls `TerminateProcess`
    and accepts exit 1, so the console handler is UX only.
  - A signalfd sees SIGINT/SIGTERM only if they are blocked in every thread. CLI threads created earlier take
    the default action → exit 130, flaky. Require creation before any thread, or use a self-pipe `sigaction`.
  - Define how it coexists with process-wide `platform::SignalHandler`, which also takes SIGINT.
  - `GenerateConsoleCtrlEvent(CTRL_C_EVENT)` signals every process on the console, ctest included. Use a child
    with its own process group and CTRL_BREAK.
- **Drain.** Close idle keep-alive connections at once; otherwise the 10 s drain exceeds the runner's 5 s.

## Minor

1. **Counts.** Task 14 "remaining 14" → 13; Task 8 "33 of the 37" → 31, and `request-options.*` is 8, not 7.
   `functionsOf` "over all imports" gives 126 (`run` is an export).
2. **Exit codes are consistent with P8.** 134 lies outside 125–127, and passing guest 125–127 through is P8
   D15's "document" option. Still to do: update P8's `Run.trapExitsThree` and the `tests/cli` expectations;
   choose the code for a `HostFailure` without an exit request; document that Windows differs from wasmtime
   (which exits 3); note that the `isoline:` prefix can be forged by a guest.
3. **SIGPIPE.** The CLI must ignore SIGPIPE, or `isoline run … | head` dies with 141. `Stdio.brokenPipeIsPipe`
   uses an in-memory stream; add a real-pipe test.
4. **cli-stdout-flush.** The test needs write-through while the stream is still open: the runner reads READY
   before it writes to stdin. D9's "flushed before exit" misreads it.
5. **argv[0].** cli-env asserts `["cli-env.wasm","a","b","42"]`: the component's basename comes first.
6. **stdin.** Read-ahead beyond what the guest took is lost on drop; keep the remainder in `WasiContext`.
   `serve`'s stdin must be EOF (the WIT of the service world says so).
7. **`serve` first stderr line.** A cache warning (P8 D15) printed earlier breaks the runner's URL discovery;
   print the URL first.
8. **HTTP details.**
   - `path-with-query none` → `/` (http-client-path-none), and incoming requests set scheme and authority
     (http-service-uri). wasmtime xfails both; Isoline must pass them.
   - `some(0)` timeouts collide with core-cpp's "zero = none".
   - A trap after the response head is sent must abort the connection, not answer 500.
   - Behaviour beyond `--max-concurrent-requests` (queue or 503) is unspecified.
9. **Sockets details.** An unconnected UDP `send(none)` → `invalid-argument`. `set-listen-backlog-size` while
   connecting or connected → `invalid-state`. A failed or denied `connect` leaves the socket `closed`. On Linux,
   UDP reconnect needs a disconnect first.
10. **Permission tests.** Add junction and mount-point rows: they need no privilege, so they always run on
    Windows CI. Specify the swap per OS (`RENAME_EXCHANGE`, `RENAME_SWAP`, two steps on FreeBSD/Windows). Run
    SwapStress until its deadline instead of a fixed 100 000 opens.
11. **TLS trust stores.** macOS, Windows and Linux are right as P13 designs them. FreeBSD without ca_root_nss
    has no `/etc/ssl/cert.pem`: add the hashed `/etc/ssl/certs` directory and
    `/usr/local/share/certs/ca-root-nss.crt` rows. https to an IP literal needs IP-SAN verification
    (`X509_VERIFY_PARAM_set1_ip_asc`) and no SNI; add `Tls.ipLiteralAuthority`.
12. **wasm-tools 1.263.0 (settled from source).**
    - `--dummy` equals `--dummy-names standard32`, which is sync-only: no `task.return` or stream intrinsics,
      and `task_return_import` is `todo!()` for that mangling.
    - Async needs `--dummy-names legacy --async-callback` (or `--async-stackful`).
    - The sync dummy is enough for the `Linker::resolve` checks, because types come from the WIT.
    - `component wit <package> --wasm` needs dependencies under `<package>/deps/`: build a temporary tree in
      `make-oracle.sh`.
    - The 1.263.0 corpus tracks CM `1a743de6`, not P11's `f78ac03c`, so expect drift rows in `SkipReasons`.
      Also compare resolved worlds with the corpus' `.wit.json`.
13. **Task 1 pre-flight.** Also fail if any guest in P14a's scope imports sockets, http or timezone. The guests
    are built with `features:["clocks-timezone"]` and `generate_all`; only import pruning keeps timezone out.
    State that "the pinned suite" means the wasm32-wasip3 directory only (the wasip1 suites are an anti-goal).
14. **Testsuite fetch.** Only the `.wasm` files are hashed; the runner and the JSON are not. Fetch by commit, or
    hash the archives.
15. **Modularity.** "`isoline_wit` links `isoline_text` only" contradicts
    `loadPackageDirectories(core::fs::IDescriptor&)`.
16. **Names.** `isoline-wit-bindgen` and `isoline_wit_bindgen()` abbreviate, which the plan itself bans as a
    namespace. Use `isoline-wit-generator` / `isoline_wit_generate()`.
17. **Task sizing and order.**
    - Split P14b Task 1 (IDNA / termination requests / release and re-vendor).
    - Split P14a Task 8 (functions and resources / streams, futures and binders).
    - Put C1's filesystem primitives and the readlink-at check into P13 now: that saves a core-cpp release in
      P14a.
    - The Contour lockstep re-vendor isn't needed before P9.
18. **Generator hygiene.** Reserve the generator's own parameter names (`call`, `context`) in `NameScope`.
    Generated headers must contain no internal-linkage entities (P18 `export using`). For P17, offer a
    `makeNativeWasiServices`, since `WasiServices` holds references to C++ interfaces.
19. **No recursion on input.** Type emission must be iterative too: the 100-level cap bounds recursion, but the
    rule is "no recursion on input".

## Answers to the dispatch questions

| Question | Answer |
|---|---|
| WIT reader correct and complete? | Not yet: I3 (versions, world `use`/types/plain names, `with` on interface names, gate inheritance, exact versions, included gated items) |
| Generator C++ shape, MSVC, checked-in + diff | Shape gaps and an MSVC macro break: I2. The lint is sound with eol/format fixes. |
| Permission model | Escape via `..`, symlinks and swaps is core-cpp's and is tested. The key-directory guard is broken (C1). Identity comparison (st_dev+st_ino; `FILE_ID_INFO`, FAT index) is correct; the ancestor walk is the defect. 8.3 names and case-insensitivity don't matter once decisions are on handles. Junction rows: M10. |
| Network allow-list | IP-based at connect, so DNS rebinding is closed; http goes through the same policy via `PolicedConnector`. Mapped-address, implicit-bind and per-store-policy problems: I4. |
| 127 count | Correct (130 − 3). Key the check by (path, direction): 128 rows (I5). |
| 100 % on every OS? | Not as specified: I5 |
| wasi-testsuite adapter feasible? | Yes, with a staged suite, timeouts, and `serve` `--env` + cli imports: I5 |
| `serve` cost and concurrency | I6 |
| TLS trust stores | Fine on macOS, Windows and Linux; FreeBSD and IP-literal gaps: M11 |
| Exit codes vs P8 | Consistent: M2 |
| Task order and size | M17, I1 |
| core-cpp additions | IDNA is needed but has the wrong flags and is undersized (I4). Termination requests are needed on POSIX; fix the signal masking (I6). Two fs primitives are missing entirely (C1). |
| wasm-tools 1.263.0 | Settled: M12 |
