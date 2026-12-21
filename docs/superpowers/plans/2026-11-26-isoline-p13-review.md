**P13 plan review (core-cpp prerequisites for Isoline's WASI 0.3 host)**

**Summary**
- **Verdict: not ready to execute.** 4 Critical and 17 Important findings. The layering, the module rows, the table-driven error vocabularies and the TDD shape are sound.
- **Names:** most are real. `ResumeOn`, `ManualExecutor` (`pending`/`drain`), `TestLoop`, `InMemorySocketPair::create(n)`, `allOf`, `withTimeout`, `ITlsContext::wrap`, `platform::FileSystem`, `core::Environment`/`LiveEnvironment`, the presets, the `ci-*` workflows and the `CoreCppVendor.cmake` modes all exist.
- **Wrong or invented names:** `MapEnvironment.set`, `fs::testing::TempDirectory`, `async::withStopToken`, `StopSource::token()`, `net::LingeringClose`, the `FileLinkInfo` handle class, a 128-bit `core/FNV.hpp`, and the `[no-tsan]` tag, which the testing rules forbid. Several test helpers are used but appear in no Files list.
- **Coverage:** the plan covers filesystem, ip-name-lookup, HTTP and TLS. The D8 exclusion of sockets is not justified: UDP is blocking-only, TCP has no address queries and lacks several options, and stdio over non-pollable handles has no path.
- **Security:** resolution beneath the preopen can escape through every `*At` operation except `openAt`. A descriptor's fd can be closed and reused while an offloaded call is still using it. `wrapClient` fails open. Nothing validates outgoing header fields. The request-smuggling test cases are incomplete.
- **Cross-platform:** the Windows walker is under-specified and names an API that does not exist. The trust-store test fails on macOS and Windows. CI's `consumer-smoke` job will fail to configure.
- **Release:** the owner gates are not written as stop points. The plan never says how the release commit reaches master. Contour stays at v0.21.0, which breaks the spec's lockstep rule (§6).

---

## Critical

**C1. Resolution escapes the preopen for every `*At` operation except `openAt` (Task 4, D4, Review Focus 1, spec §13).**
- **Problem.** Task 4 resolves only "the parent", and only says "`O_NOFOLLOW` under `NoFollow`".
  - Under `Follow`, the obvious final calls follow an outward or absolute last symlink by path: `fstatat(parent, name, 0)`, `utimensat(…, 0)`, `linkat(…, AT_SYMLINK_FOLLOW)`.
  - A trailing `..` splits into `(root, "..")`. `statAt`, `setTimesAt` and `metadataHashAt` then act on the preopen's *parent*.
  - `linkAt(Follow)` can create a persistent hard link to a file outside the preopen.
  - `planRelativePath` drops both `""` and `"."`, so the meaning of the final name is undefined.
  - The tests exercise only `openAt` and an absolute `symlinkAt`.
- **Fix.** Write the invariant into Task 4:
  - The kernel never resolves the final component. Every final call carries `AT_SYMLINK_NOFOLLOW`/`O_NOFOLLOW`, or acts on a held fd (`fstat`, `futimens`).
  - `Follow` is the walker's splice, for the last component too.
  - A final `.` or `..` resolves to a held directory handle and is operated on through that fd.
  - `linkAt(Follow)` returns `Invalid`, as wasmtime does.
  - `""` returns `NoEntry`; `"."` means the directory itself.
- **Test fix.** Replace the escape tests with one table: every `*At` op × {Follow, NoFollow} × {relative-outward link, absolute link, trailing `..`, `a/../..`, last component is a link to `..`} × {Best, ComponentWalk} × {InMemory, Native}. Each row asserts `NotPermitted`, and that an outside decoy's stat, mtime and link count are unchanged.

**C2. An fd can be reused while an offloaded call is still using it (Task 2 `detail::offload`, Task 3, D2/D3).**
- **Problem.** Nothing says an `IDescriptor` must outlive the Tasks it returned. The natural implementation captures the raw fd in `work`.
  - A descriptor closed on the loop while its `pread`/`pwrite`/`readdir` batch is queued on a pool then runs on a reused fd number. That could be a file the host just opened, such as the CLI's MAC key (spec §14 rule 3, where host and guest are one process).
  - Destroying `home` before `blocking` has drained makes `ResumeOn{home}` submit into a freed loop.
- **Fix.**
  - Hold the native handle in a `std::shared_ptr<OwnedHandle>` that every offloaded job captures; the last owner closes it.
  - Document the teardown order: `blocking` is drained before `home` dies.
  - Test: drop the descriptor while its read is parked on the `ManualExecutor`, open another file, then drain. The read must return `BadDescriptor` or the original file's bytes, never the new file's.

**C3. `ITlsContext::wrapClient` fails open (Task 8, D6).**
- **Problem.** The default `{ return wrap(std::move(inner), executor); }` silently discards `TlsPeer`: no SNI and no name check. That affects every context that does not override it: consumer implementations, decorators, `StrictTlsPeer`, and the legacy empty-CA context, which does not verify at all. `HttpClient` then reports success over an unverified peer.
- **Fix.**
  - When `peer.serverName` is non-empty, the default must refuse. Either return `std::expected<std::unique_ptr<ISocket>, NetError>` with `Unsupported`, or make the method pure and record it under **Breaking**.
  - Remove `PeerVerification::TrustOnFirstUse` from `TlsClientOptions`. A context built from a trust store that can be told not to verify is a trap, and trust-on-first-use already exists as the empty-CA factory.
  - Test: `HttpClient` over a context that does not override `wrapClient` fails with `TlsCertificateError` or `ConfigurationError`.

**C4. D8's sockets exclusion leaves P14 unable to reach 100 % `wasi:sockets` (D8, mapping table, spec §15).**
- **Problem.**
  - **UDP:** `IDatagramSocket` is blocking by design. Its header says "Blocking rather than reactor-driven, also deliberately", and `receive(timeout)` parks a thread. `wasi:sockets/udp` would therefore either block the loop or need a hidden thread; both violate the owner's rule.
  - **TCP:** `ISocket::peerAddress()` returns a host string without a port, and there is no local address. `IListener` has only `boundPort()`. There is no bind-before-connect, no hop-limit, no way to change buffer sizes after creation, and the implicit `SO_REUSEADDR` that WASI's `bind` requires is unchecked.
  - **stdio:** `wasi:cli` stdin redirected from a regular file or a console cannot be polled by epoll or IOCP.
  - **Cost of deferring:** every core-cpp release forces a lockstep re-vendor in Isoline and Contour. A "P13 follow-up" is a full extra cycle that blocks P14.
- **Fix.**
  - Add a Task 0: a checked-in table mapping every WIT function of the pinned 0.3.x (sockets tcp/udp/ip-name-lookup, cli stdio, filesystem, http) to a core-cpp API.
  - Add tasks for an EventLoop-driven `IAsyncDatagramSocket` (readiness on epoll/kqueue, overlapped `WSARecvFrom` on IOCP); for local and remote `ResolvedEndpoint` accessors; for bind-before-connect; for hop-limit and buffer-size options; and for a public offload helper for stdio.
  - Alternatively, ask the owner to add a P13b row to the roadmap now and narrow the §15 claim.

## Important

**I1. POSIX `append` and `readDirectory` share state through `dup` (Tasks 3, 5).**
- **Problem.** `dup` shares the open file description, including its status flags and its offset.
  - Setting `O_APPEND` on the dup sets it on the original too. On Linux, `pwrite` on an `O_APPEND` fd ignores its offset (pwrite(2), BUGS), so after one append every positional write appends.
  - `fdopendir(dup(fd))` shares the directory offset. A second stream starts at the end, and two interleaved streams split the entries between them.
- **Fix.**
  - Append: `pwritev2(…, RWF_APPEND)` on Linux. Elsewhere, a second fd opened at open time from the same held parent and checked by `(st_dev, st_ino)`. On Windows, a handle with `FILE_APPEND_DATA` only.
  - Streams: one `openat(fd, ".", O_RDONLY|O_DIRECTORY|O_CLOEXEC)` per stream; on Windows, a fresh handle per stream.
  - Tests: a write at offset 0 after an append lands at 0; two consecutive streams each yield 301 entries; two interleaved streams together yield 301.

**I2. `openat2` error handling (Task 4, D4).**
- **Problem.** `EAGAIN` from `RESOLVE_BENEATH` means a concurrent rename or mount race, which is exactly what the swap test provokes. It falls through the errno table and reaches the guest as `WouldBlock`. `EPERM` does not only come from seccomp. The process-wide `std::atomic` is a mutable static, which `design-principles.md` rules out.
- **Fix.** Retry `EAGAIN` a bounded number of times, then fall back to the walker. Probe availability once at construction. Cache the decision in the file-system instance, not in a global.

**I3. The swap stress test can pass without testing anything (Task 4, Review Focus 1).**
- **Problem.**
  - There is no outside decoy at the escape target, so a real escape returns `NoEntry` instead of a foreign descriptor.
  - Nothing counts how many swaps happened. On Windows, the walker's held handles can make every one of the swapper's renames fail with a sharing violation.
  - The `[no-tsan]` tag reintroduces a label that `.agent/rules/testing.md` forbids (core-cpp#32), and as a Catch2 tag it does nothing anyway.
- **Fix.** Plant `<outside>/inside.txt` with a distinct `metadataHash`. Assert `swapper.swaps() > N`, and that both outcomes occurred (opened inside, and refused). Drive `statAt` and `setTimesAt` through the same loop. Drop the tag.

**I4. The Windows walker is under-specified and partly wrong (Tasks 4, 1).**
- **Problem.**
  - Win32's `FILE_INFO_BY_HANDLE_CLASS` has no `FileLinkInfo`. A hard link relative to a handle is `NtSetInformationFile(FileLinkInformation)`.
  - `symlinkAt` and `readlinkAt` beneath a handle need `NtCreateFile(RootDirectory, FILE_CREATE | FILE_OPEN_REPARSE_POINT)` plus `FSCTL_SET/GET_REPARSE_POINT`, because `CreateSymbolicLinkW` is path-based. The plan also needs a rule for file versus directory links and for the unprivileged-create flag.
  - `NtCreateFile` returns `NTSTATUS`, but Task 1's table maps only Win32 errors. That needs its own table or `RtlNtStatusToDosError`, and linking ntdll belongs in the CHANGELOG and the consumer impact.
  - "Any other reparse tag is NotPermitted" makes OneDrive, dedup and AppExecLink files unreadable.
  - Windows symlink targets use `\`, which `planRelativePath` refuses.
- **Fix.** Spell out the NT calls above. Refuse only name-surrogate tags other than symlinks (junctions and mount points); splice `IO_REPARSE_TAG_SYMLINK`, honouring its relative flag; open non-surrogate tags normally. Give symlink targets a Windows separator set. Make Windows its own task, since it can only be iterated in CI or with the cross toolchain.

**I5. The path-name policy is left for the builder to guess (D4, `planRelativePath`).**
- **Problem.** D4 says only Windows rejects `\`, `:` and device names. But `planRelativePath` is shared, is used by the fake on every OS, and says "Windows-reserved refused". Does Linux refuse `a:b`? There is also no rule for encoding: non-UTF-8 POSIX names, NTFS names with unpaired surrogates, `IllegalByteSequence`, trailing dots or spaces, `CONIN$`, `COM¹`.
- **Fix.** A `PathPolicy` row table (separators, reserved names, forbidden characters, encoding). The per-OS default comes from a CMake-selected source and can be overridden in `NativeFileSystemOptions`. Run the contract tests over both policies on every OS.

**I6. Rights propagation is unspecified (Tasks 2/3, D8, §13).**
- **Problem.** `openPreopen(dir, DescriptorFlags)` takes flags, but nothing says a read-only preopen refuses `openAt(Write|Create|Truncate)`, `createDirectoryAt`, `unlinkFileAt` or `renameAt`. Nor does anything say a child cannot exceed its parent's flags, including `MutateDirectory`.
- **Fix.** Decide who enforces it: the core-cpp descriptor, or a P14 decorator (which collides with I7). Add contract tests either way.

**I7. Descriptor arguments of another implementation (`linkAt`, `renameAt`, `isSameObject(IDescriptor*)`).**
- **Problem.** The native implementation needs the other descriptor's handle. It cannot downcast a P14 decorator or a foreign implementation.
- **Fix.** Add a native-handle accessor to the interface, or document a `CrossDevice`/`BadDescriptor` answer for foreign descriptors, with a test.

**I8. The host allocates whatever the guest asks for (D3, `IBodyReader::read`).**
- **Problem.** `read(maxBytes, …)` allocates `maxBytes`. Spec §4's anti-goal is "a guest that exhausts host memory".
- **Fix.** Add a construction-time `maxReadChunk` to `NativeFileSystemOptions` and to `HttpLimits`, clamp to it, and test it.

**I9. `offload`'s cancellation discards completed work (Task 2, Step 3).**
- **Problem.** It throws after the system call has completed. A write's byte count, or a freshly opened fd, is lost while its side effect stays. That contradicts the "if a receive already completed with bytes, the data wins" rule in `async-and-net.md`.
- **Fix.** Check the stop token before hopping. Once `work` has run, return its result.

**I10. `ExecutorAddressResolver` lifetimes and its tests (Task 7, Review Focus 3).**
- **Problem.**
  - A blocking executor that drops queued work (`ManualExecutor`'s destructor, a stopping pool) strands the parked waiter forever. `ThreadedAddressResolver::stop()` settles such waiters with `Cancelled`; this class has no equivalent.
  - `inner` must outlive every job handed to `blocking`, not just the resolver.
  - The plan does not say when a cancelled lookup gives its `maxInFlight` slot back. It cannot be before `getaddrinfo` returns, which can be about 30 s.
  - Test code: `withStopToken` does not exist, and `StopSource` is `std::stop_source` (`get_token()`). The literal-address test's `ScriptedAddressResolver` has no answer for `127.0.0.1`.
- **Fix.**
  - Put an RAII guard in the detached frame that settles `Cancelled` if the frame is freed without having run.
  - Document `inner`'s lifetime, or hold it by `shared_ptr`.
  - State the slot-release rule and test it.
  - Write the cancel test with `spawn` plus `loop.rootStopSource().request_stop()`, as `ThreadedAddressResolver_test.cpp:314` does.
  - Add a `[threading]` test where a stop races a completion on a `ThreadPoolExecutor`.
  - Move `ThreadedAddressResolver` and `InlineAddressResolver` onto `resolveClassified`; otherwise `defaultAsyncResolver` never reports `NameNotFound`.

**I11. `core::http` reaches into `net_tls` (Task 12).**
- **Problem.** `net::tlsSessionOf` is `CORE_NET_TLS_API` and lives in `core::net_tls`, which exists only with `CORE_CPP_WITH_TLS`. D1 says http reaches TLS only through `ITlsContext*`.
- **Fix.** Put the seam in `core::net`: for example `ISocket::tlsSession()` defaulting to null, or a `TlsFailure` carried in the handshake's `NetError`. Call `handshakeIfNeeded()` right after `wrapClient`, so a TLS failure does not surface as a write error.

**I12. Request smuggling and response splitting (Tasks 10–13, Review Focus 4).**
- **Problem, inbound.**
  - Neither the request/response heads nor the framing table carry the HTTP version. HTTP/1.0 with `Transfer-Encoding` must be treated as faulty and the connection closed, and 1.0 is not persistent by default.
  - Missing cases:
    - whitespace before the colon (RFC 9112 §5.1: MUST answer 400)
    - multiple `Host` fields (MUST answer 400)
    - `Content-Length` with a sign, whitespace or overflow, and an identical duplicate
    - chunk-size overflow (more than 16 hex digits)
    - `chunked, chunked`
    - a bare CR or NUL
  - The head-parser test's name promises a bare LF but never feeds one.
  - A response with both `Transfer-Encoding` and `Content-Length` must force `Reuse::No`.
- **Problem, outbound.**
  - `Fields::append` and `writeHead(std::string startLine, …)` validate nothing. A guest's method, target, fields or reason phrase can inject CRLF.
  - The plan does not say who owns `Transfer-Encoding`, `Content-Length`, `Connection`, `Host` and `Upgrade`, nor that a body longer than a caller-supplied `Content-Length` is refused. Without that, the surplus bytes become a second request on a pooled connection.
- **Fix.** Add the version to the heads and to the framing table. Give fields, method and target validating factories that return `std::expected`. Make `Connection` own the framing headers. Share one table-driven smuggling corpus between `Framing_test` and `HttpServer_test`.

**I13. HTTP client retry and lifetimes (Tasks 12/13).**
- **Problem.**
  - The retry-once rule for idempotent methods re-sends a streaming body that is already partly consumed (PUT).
  - The response body's decorator returns its connection to the client's pool, which is a use-after-free if the client dies first.
  - The server's "drain the unread body" step can race a handler that is still reading the request body: two readers on one socket.
  - There is no per-origin connection cap (WASI's `connection-limit-reached`), and the server has no body or between-bytes read timeout (slowloris).
- **Fix.** Retry only when the body is empty or replayable. Keep the pool behind shared ownership. Drain only after the handler has released the request reader. Add the cap and the timeout, and test each.

**I14. Trust store (Task 9).**
- **Problem.**
  - Test 1 calls `makeSystemTrustStore` with an `InMemoryFileSystem`. On macOS and Windows CI that selects the Keychain or CryptoAPI store and fails.
  - `core::testing::MapEnvironment` with `set()` does not exist. The real type is `core::testing::FakeEnvironment(std::map)`, and it is immutable.
  - Exporting Windows' `ROOT` store misses roots that Automatic Root Update installs on demand, and ignores the `Disallowed` store. On macOS, an admin or user Deny setting on a system anchor has to be subtracted.
  - `ITrustStore::anchors()` is synchronous I/O, against the owner's rule that every new I/O API is a Task.
  - "SOURCES_POSIX minus Apple" is not a keyword the build understands.
- **Fix.**
  - Expose a portable `makeFileTrustStore(files, env)` and test it on every OS, using two `FakeEnvironment`s.
  - Either add a platform-verifier seam, or have the owner accept the root-store limitation against §3's "uses each OS's trust store".
  - Make loading a Task, or record an owner-approved exception in D6.
  - Choose the source with an `if(APPLE)/elseif(WIN32)/else` chain that selects exactly one file, as net does for `DefaultBackend.cpp`.

**I15. CI's `consumer-smoke` job will fail to configure (Files of Tasks 1 and 10).**
- **Problem.** `fs` and `http` default ON. `tests/consumer-vendored/CMakeLists.txt` vendors `base;…;net;testing` and turns only TUI off, so the build enters the missing `src/core/fs`.
- **Fix.** In the same commit as each module row, set `CORE_CPP_WITH_FS`/`CORE_CPP_WITH_HTTP` OFF there, and update the MODULES strings in `docs/vendoring.md` and `.github/workflows/build.yml:1325`.

**I16. Test support is in the wrong place (Tasks 2, 8, 13).**
- **Problem.**
  - Everything under `src/core/fs/testing/` is compiled into `core::fs`. A `DescriptorFixture` there cannot use Catch2's `SKIP`, nor net's `TestLoop`, because fs does not list net in its DEPS.
  - A Catch2 `[loopback]` tag does not set a ctest label; labels belong to a test binary.
- **Fix.**
  - Make the fixture a test-only header, and have `requireSymlinks` return a status the test turns into `SKIP`.
  - Put `TlsPeer_test` and `TrustStore_test` into the existing `net_tls` binary.
  - Give Task 13's real-socket case a binary of its own with `LABELS loopback`.

**I17. Release and lockstep (Tasks 15–16, D9).**
- **Problem.**
  - "Owner-gated" appears only in Task 15's title; no step stops for the owner.
  - In this repository a release is a direct first-parent commit on master ("Release 0.23.0", then "CHANGELOG: open the next development cycle"). From a detached worktree, the plan never says how the release commit reaches master.
  - Task 16 runs `~/projects/core-cpp`'s script, which is detached at v0.19.0. That works only because the diff to master is one line. The fallback of using the archive's single script file would break, because the script includes `CoreCppVendorReplace.cmake` from its own directory.
  - D9 leaves Contour at v0.21.0 while Isoline moves to v0.24.0. That breaks spec §6's lockstep rule and Isoline AGENT.md's "(the tag Contour vendors…)".
- **Fix.**
  - Add an explicit stop-and-ask step before pushing the release commit and tag, and before `/publish-release`.
  - State how the release commit lands on master.
  - Run the vendoring script from a `git -C ~/projects/core-cpp worktree add --detach <scratch> v0.24.0` worktree, and remove it after Task 16.
  - Fix Isoline AGENT.md's parenthetical.
  - Add a Task 17 that re-vendors Contour in a worktree with fs/http OFF, or get the owner's sign-off on the gap.

## Minor

- **Misnamed APIs:**
  - `net::LingeringClose` is `net::closeLingering(…, LingerBounds)`.
  - `fs::testing::TempDirectory` already exists as `core::testing::ScopedTempDir`.
  - `makeTlsServerContext` takes `(certPem, keyPem)`, not a `CertKeyPem`.
- **Unlisted test helpers:** `TlsLoopback`, `ScriptedServer`, `exchange`/`exchangeStalled`, `EchoHandler`, `IgnoringHandler`, `startSend`, `readAll`, `writeAndClose`, `bytesOf`/`textOf` and `loopbackEndpoints` are all new and missing from the Files lists.
- **Metadata hash:** `core/FNV.hpp` has no 128-bit form (`U` defaults to `size_t`, and MSVC has no `__int128`). WASI's text says the hash should change on modification and not reveal its inputs; hashing only `(dev, ino)` copies wasmtime. Make that choice deliberately, and key the hash with an injected secret.
- **`isSameObject` returning `bool` is fine.** `design-principles.md` allows a bool when the name asks the question. Replace the "mirrors WASI" comment with that reason.
- **`ResolveSlot`'s two bools** become public once moved into `detail/ParkedLookup.hpp`. Make them one enum: `{Pending, Answered, Cancelled}`.
- **`HttpErrorCode` is not 1:1 with `wasi:http`.**
  - The WIT also has destination-IP-prohibited and -unroutable, request-denied, request and response trailer-size (with a field-name payload), response-content-coding, upgrade-failed and loop-detected.
  - `ConfigurationError` is missing from Task 10's enum even though the self-review says it was added.
  - Add the cases core-cpp itself produces plus the payload, or drop the claim, and add a test that lists the WIT's cases.
- **`Connection` has no `MessageRole`**, so it cannot choose between the `Request*` and `Response*` error codes.
- **Windows `SetToNow`** needs a wall-clock read. Inject `IWallClock` rather than calling `GetSystemTimeAsFileTime`.
- **Walker details:** without `O_PATH`, the walker fails on execute-only directories that the kernel can traverse. FreeBSD reports `O_NOFOLLOW` on a symlink as `EMLINK`. Put both in the errno table.
- **openat2 versus walker selection:** on Linux both `SOURCES_POSIX` and `SOURCES_LINUX` compile, so the "Best" strategy has to be one CMake-chosen file, the `DefaultBackend.cpp` pattern.
- **Review Focus 2's test** proves only `openPreopen` runs off the loop. Make it a table over every `IDescriptor` operation.
- **Add `clang-debug-shared` to the local gate.** A missing `CORE_FS_API` or `CORE_HTTP_API` fails to link only in a shared build.
- **Commit message convention:** this repository's release commits read "Release X.Y.Z", not `chore(release): …`.
- **Task 16 proves less than it claims.** Isoline adds core-cpp with `EXCLUDE_FROM_ALL` and links neither fs nor http, so its build does not compile them. Say so in the task.
- **Case sensitivity:** the in-memory fake is case-sensitive while native macOS and Windows are not. Keep contract cases case-unique, or fold case into the `PathPolicy` from I5.
- **Task sizing:**
  - Merge Task 1 into Task 2.
  - Split Task 4 into a POSIX/Linux task and a Windows task; it is the largest and riskiest.
  - Task 12 is large.
  - With C4's additions, expect about 18 tasks.

**Files**
- Plan: `/home/christianparpart/projects/contour/docs/superpowers/plans/2026-11-26-isoline-p13-core-cpp-prerequisites.md`
- Spec: `/home/christianparpart/projects/contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`
- Roadmap: `/home/christianparpart/projects/contour/docs/superpowers/plans/2026-11-25-isoline-roadmap.md`
- core-cpp evidence, at `origin/master`:
  - `src/core/net/IDatagramSocket.hpp`
  - `src/core/net/ITlsContext.hpp`
  - `src/core/net/Tls.hpp`
  - `src/core/net/ThreadedAddressResolver.cpp`
  - `src/core/testing/Environment.hpp`
  - `.agent/rules/testing.md`
  - `tests/consumer-vendored/CMakeLists.txt`
  - `cmake/CoreCppVendor.cmake`
  - `.agent/guides/releasing.md`