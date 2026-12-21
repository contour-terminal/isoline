# P13: core-cpp prerequisites, implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to carry out this plan task by task. Steps use checkbox (`- [ ]`) syntax for tracking.

> **2026-11-26 amendment (from the P14 plan review, C1/M17):** Task 18b added — `IDescriptorFileSystem::relation` (real-parent containment on opened handles) and `isRootedLinkTarget`, so P14a's key-directory guard and `readlink-at` rule need no path logic of their own and no extra core-cpp release; Tasks 19–20 name it. Tasks 0–18a are unchanged.

**Goal:** Give core-cpp everything Isoline's WASI 0.3 host (P14) needs from the operating system, then release it and re-vendor it into Isoline **and Contour** in lockstep:
1. A descriptor-relative, non-blocking file system that cannot escape a preopened directory and enforces descriptor rights.
2. A name resolver that owns no threads.
3. The socket surface `wasi:sockets` needs: address accessors with ports, bind-before-connect, listen, reuse-address semantics, hop-limit and buffer-size options, and an EventLoop-driven datagram socket (epoll/kqueue/poll readiness and IOCP).
4. Standard streams for `wasi:cli`, pollable where the OS allows and offloaded where it does not.
5. A coroutine HTTP/1.1 client and server with streamed bodies, chunked transfer-encoding, keep-alive and trailers.
6. TLS client contexts that verify through each operating system's trust machinery, with per-connection SNI and host verification that fails closed.
7. For Isoline P8's AOT cache (Task 18a): owner-only file and directory creation, an access scope read on the open handle, constant-time comparison and secure zeroing in `base`, and `platform::cacheHome`.
8. For Isoline P14a's key-directory guard and `readlink-at` (Task 18b): containment of one opened directory in another, decided on real parents, and the rooted-link-target rule as a `PathPolicy` query.

**Architecture:**
- **`core::async::offload`** (new public header) runs a blocking call on an injected *blocking* `IExecutor` and resumes on the *home* executor. `fs`, stdout/stderr and the platform TLS verifiers use it; the resolver and stdin, whose blocking call may outlive a stop, wait through `net::detail::ParkedCall` instead (R13). Nothing in this plan creates a thread.
- **`core::fs`** is a new module (`src/core/fs`, DEPS base log async platform). Every operation is an `async::Task`. Native handles are shared-owned by every in-flight job, so a closed descriptor's number is never reused under a queued call.
- **Path resolution** never lets the kernel resolve a final component: `openat2(RESOLVE_BENEATH)` on Linux, a component walker over held directory handles elsewhere (`openat`/`O_NOFOLLOW` on POSIX, `NtCreateFile` with `RootDirectory` on Windows). Name rules are a per-OS `PathPolicy` table.
- **The resolver** is `net::ExecutorAddressResolver`, sharing `ThreadedAddressResolver`'s parked-slot protocol through `net/detail/ParkedCall.hpp`.
- **Sockets** gain endpoint accessors and options on `ISocket`/`IListener`, an unconnected `ITcpSocket` (bind, then connect or listen), and `IAsyncDatagramSocket`. The blocking `IDatagramSocket` is untouched.
- **TLS** gains `ITlsContext::wrapClient` (returns `std::expected`, refuses by default), `ISocket::tlsSession()` as the seam `http` uses, `ITlsSession::failure`/`negotiatedProtocol`, file trust stores, and platform chain verifiers (Security.framework, CryptoAPI) behind `IChainVerifier`.
- **`core::http`** is a new module (`src/core/http`, DEPS base async net): a pure framing layer, a role-aware `Connection`, `HttpClient` and `serveHttp`. OpenSSL stays private to `core::net_tls`; `http` reaches TLS only through `ITlsContext*` and `ISocket::tlsSession()`.

**Tech Stack:** C++23, CMake ≥ 3.25 presets, Ninja, Catch2 v3, OpenSSL (system, `CORE_CPP_WITH_TLS` only), epoll/kqueue/poll/IOCP through `net::IoBackend`, ntdll (Windows `fs`), Security.framework + CoreFoundation (macOS `net_tls`), crypt32 (Windows `net_tls`).

**Spec:** `contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md` (rev. 3): §5 (WASI scope), §6 "Foundation: core-cpp", "Prerequisite work in core-cpp" and the lockstep rule, §9 (coroutine-first host), §13 "WASI permission invariants", §15a "100 % WASI 0.3". Roadmap row P13 in `contour/docs/superpowers/plans/2026-11-25-isoline-roadmap.md`; the consumer is P14.

---

## Global Constraints

**Repository and worktree.** All core-cpp work happens in `~/projects/core-cpp-p13`, on branch `feature/wasi-prerequisites` cut from `origin/master`. These commands change only the shared object store; the HEAD of `~/projects/core-cpp` (detached at an old tag) is never touched, and nothing is ever checked out there:
```sh
git -C ~/projects/core-cpp fetch origin
git -C ~/projects/core-cpp worktree add -b feature/wasi-prerequisites ~/projects/core-cpp-p13 origin/master
```
`origin/master` is at 0.23.0 with `[Unreleased]` open, so this plan's release is **v0.24.0**. If another release lands first, use whatever `[Unreleased]` becomes and substitute it everywhere below.

**Build and test commands.** Every build, test and tidy command uses the owner's prefix, written `PFX` below:
```sh
unset CONTOUR_PANE CONTOUR_DAEMON CONTOUR_MUX; flock -o ~/.cache/isoline-build.lock nice -n 19 ionice -c 3 <command> -j4
# configure: PFX cmake --preset clang-debug                       (no -j for configure)
# build:     PFX cmake --build --preset clang-debug -j4
# test:      PFX ctest --preset clang-debug -L <module> --output-on-failure -j4
```
- Linux presets run locally: `clang-debug`, `clang-debug-shared` (a missing `CORE_FS_API`/`CORE_HTTP_API`/`CORE_NET_API` only fails to link here), `gcc-release`, `clang-tidy`, `clang-asan-ubsan`, `clang-tsan`.
- macOS (`appleclang-debug`) and Windows (`cl-debug`, `clangcl-release`, `cl-release-tls`, `cl-release-shared`) run in CI through `.github/workflows/build.yml`; Windows tasks may also iterate locally with the msvc-wine cross toolchain under `/opt/msvc` and wine. **Linux, macOS and Windows are all supported targets.** The only Linux-only code is the `openat2` fast path, whose portable fallback is tested on Linux too.

**core-cpp conventions** (verbatim from `AGENT.md`):
- "**No global CMake state** outside `cmake/CoreCppTopLevel.cmake` … No PUBLIC or INTERFACE flag, ever."
- "**Every option and cache variable is `CORE_CPP_`, every function `core_cpp_`.**"
- "**Namespace = directory.** An include across modules is an edge of the module table, or it is a layering violation."
- "**Public API = the module's `FILE_SET HEADERS`**, and a change to it is a CHANGELOG entry."
- "**Grep the consumers before changing a public signature**: contour, endo, fastcached, tuidu, Lightweight's `dbtool`, morph."
- "**No new dependency** without an option that gates it, a row in `cmake/CoreCppDependencies.cmake`, a fetch-or-system classification and a CHANGELOG entry."
- "No C-style `for`, no `NOLINT`, no diagnostic pragma, no raw owning pointer, no `k`/`g_` prefix; coroutine parameters by value; format and tidy at the pinned 22.1.8."
- "inject every ambient resource; a constructed object is usable; behaviour is a table; fallible is `std::expected`; no `bool` in an API where an `enum class` says what it means."
- "C++23 with extensions off; types `CamelCase`, everything else `camelBack`, private members `_camelBack`, constants `CamelCase` with no prefix; `// SPDX-License-Identifier: Apache-2.0` on line one; `.hpp` with `#pragma once`, self-contained; `[[nodiscard]]` where ignoring a result is a bug; Doxygen `///` on public API; zero warnings."
- "Tests sit next to their sources (`Foo_test.cpp`) and are registered with `core_cpp_add_test`." "exit 77 means all skipped; every wait is bounded …; `SKIP`, never `SUCCEED` …"
- "**Backends dispatch, the loop resumes.**" "A cancel from a flow's own token throws `core::async::OperationCancelled`; a cancel from the resource … returns `NetErrorCode::Cancelled` as a value."
- "an OS difference is an injected implementation, never an `#ifdef` in logic; no `<Windows.h>` in a public header."
- Per-OS source choice that must yield exactly one file uses an `if(APPLE)/elseif(WIN32)/elseif(LINUX)/else` chain, as `src/core/net/CMakeLists.txt` does for `DefaultBackend.cpp`; `SOURCES_POSIX` and `SOURCES_LINUX` both apply on Linux.
- Test support that needs Catch2, `SKIP` or another module lives in a test-only `*TestSupport.hpp` next to the tests (the `async/StrandTestSupport.hpp` pattern), never in `testing/`, which is compiled into the module. A ctest label is a property of a binary, not a Catch2 tag. There is no `no-tsan` label (`.agent/rules/testing.md`, core-cpp#32).

**Coroutine-first.** Every new I/O API returns `core::async::Task`. No callbacks, no blocking call on a loop thread, no `std::thread` in `fs`, `http`, stdio, the resolver or the verifiers. Teardown order for every offloading object: the blocking executor is drained (or stopped) before the home executor is destroyed.

**Commits.** Conventional Commits (`feat(fs): …`, `feat(http): …`, `feat(net): …`, `docs: …`) for feature work. The release commit follows this repository's own convention: **`Release X.Y.Z`**, then **`CHANGELOG: open the next development cycle`** (see `git log --first-parent origin/master`). Every body ends with exactly `Signed-off-by: Christian Parpart <christian@parpart.family>` and has no other trailer:
```sh
git commit -m "feat(fs): descriptor error vocabulary" -m "Signed-off-by: Christian Parpart <christian@parpart.family>"
```

**Workflow checklist before the pull request** (`AGENT.md`):
1. `python scripts/clang-format.py --all --check`
2. A clean `clang-tidy` preset
3. `clang-debug`, `clang-debug-shared`, then `gcc-release`
4. `mkdocs build --strict`
5. A CHANGELOG `[Unreleased]` entry
6. "Consumer impact" in the PR body

## Review Focus

1. **Path escape (Tasks 3, 4):** `src/core/fs/DescriptorEscape_test.cpp`, *"no \*At operation reaches outside the preopen"* (the full table) and *"a directory swapped for an outward symlink mid-walk never yields a descriptor outside the preopen"* (counted swaps, outside decoy, every OS).
2. **No I/O on the loop (Task 2):** `src/core/fs/NativeDescriptor_test.cpp`, *"every descriptor operation parks on the blocking executor"*, a table over every `IDescriptor` operation; and *"a descriptor dropped under a parked read never reads a reused handle"*.
3. **Resolver cancellation (Task 7):** `src/core/net/ExecutorAddressResolver_test.cpp`, *"a stop during an offloaded lookup throws on the loop and discards the late answer"*.
4. **Request smuggling (Tasks 14, 18):** the shared corpus `src/core/http/SmugglingCorpus.hpp`, run by `Framing_test.cpp` and `HttpServer_test.cpp`.
5. **TLS identity (Tasks 12, 13):** `TlsPeer_test.cpp`, *"the default wrapClient refuses a server name"*, and `TrustStore_test.cpp`, *"a client context refuses a certificate issued for another name"*, both in the `net_tls` binary.

## Decisions

- **D1. Two new modules, not more `platform`/`net`.**
  - `platform` has no `async` edge; a new `fs` module has the honest DAG (base, log, async, platform). `http` is its own module (base, async, net).
  - Both are gated `WHEN CORE_CPP_WITH_FS` / `CORE_CPP_WITH_HTTP` (default ON, `PLATFORMS native`). A vendored copy without them sets the options OFF; configure fails with a message naming the option when an enabled module's directory is missing.
  - The vendored consumer smoke (`tests/consumer-vendored/CMakeLists.txt`, `.github/workflows/build.yml` "Export a verbatim copy of this commit") vendors `fs;http` too, so the new modules are covered vendored; `docs/vendoring.md`'s MODULES examples follow.
- **D2. "Non-blocking" means off the loop thread on an injected executor.** epoll and kqueue cannot wait on regular files and io_uring is not a backend. A blocking call runs on the caller-supplied `async::IExecutor& blocking` (typically an embedder-owned `async::ThreadPoolExecutor`) through `async::offload`, which checks the flow's stop token **before** hopping and, once the work has run, always returns its result (a completed write's count or an opened handle is never dropped). A single-threaded embedder may pass the loop as `blocking`, visibly, at construction. **Caveat (Task 11 fix round 1):** a blocking stdin read (every Windows stdin, a macOS tty kqueue refuses) holds one `blocking` thread until input arrives, a stopped read included, and stdout/stderr writes share that executor -- so it needs at least two threads, or stdin an executor of its own; stopping the pool at exit waits for that read; and passing the loop as `blocking` blocks the whole loop until stdin has input.
- **D3. Owned buffers across the hop, bounded by the host.** `read` returns `std::vector<std::byte>`; `write` takes one by value. Every guest-sized read is clamped to a construction-time `maxReadChunk` (`NativeFileSystemOptions`, `HttpLimits`, stdio, datagram receive), so a guest cannot make the host allocate what it asks for (spec §4).
- **D4. Escape semantics follow WASI and wasmtime, with one invariant: the kernel never resolves a final component.**
  - Every final system call carries `AT_SYMLINK_NOFOLLOW`/`O_NOFOLLOW`, or acts on a held handle (`fstat`, `futimens`, `FileBasicInfo` by handle). `Follow` is the walker's splice, for the last component too.
  - A final `.` or `..` resolves to a held directory handle and is operated on through it. `""` is `NoEntry`; `"."` is the directory itself.
  - `NotPermitted`: an absolute path, `..` above the root, a symlink leaving the root, an absolute symlink target, `symlinkAt` with an absolute target, a Windows reserved device name. `linkAt(Follow)` is `Invalid`, as in wasmtime. `Loop` after `maxSymlinkHops` (40).
  - Name rules come from a `PathPolicy` row (separators, symlink-target separators, reserved names, forbidden characters, encoding, case rule, trailing dot/space rule). The native default is CMake-selected per OS and overridable in `NativeFileSystemOptions`; the contract suite runs both policies on every OS. Under the POSIX policy `\` and `:` are ordinary characters; under the Windows policy they are `Invalid`. Names cross the API as UTF-8; an invalid input or an unrepresentable directory entry is `IllegalByteSequence`.
  - `openat2`: `EXDEV` → `NotPermitted`; `EAGAIN` retried a bounded number of times (8), then the walker for that call; `ENOSYS`/`EPERM` at the construction-time probe selects the walker. The decision lives in the file-system instance, never in a global.
- **D5. Resolver.** `ExecutorAddressResolver` is thread-free. `ThreadedAddressResolver` keeps its API; its slot/awaiter moves to `net/detail/ParkedCall.hpp` (templated on the result, slot state one enum `{Pending, Answered, Cancelled}`), shared with stdin's blocking read (R13). Classification adds `NetErrorCode::NameNotFound` and `ResolverTemporaryFailure` through a defaulted `IAddressResolver::resolveClassified`; `ThreadedAddressResolver` and `InlineAddressResolver` call it. Recorded under **Breaking** (`-Wswitch`).
- **D6. TLS fails closed.**
  - `ITlsContext::wrapClient(inner, executor, TlsPeer)` returns `std::expected<std::unique_ptr<ISocket>, NetError>`; its default refuses a non-empty `serverName` with `Unsupported` and wraps only when the name is empty. `TlsClientOptions` has no "do not verify" mode; trust-on-first-use remains the existing empty-CA `makeTlsClientContext`.
  - `ISocket::tlsSession()` (default null, forwarded by decorators) is how `http` reads `failure()` and `negotiatedProtocol()` without linking `net_tls`.
  - Trust: on macOS and Windows a platform `IChainVerifier` (`SecTrustEvaluateWithError`; `CertGetCertificateChain` + `CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL)`) runs after the handshake, offloaded, before any application byte moves, so Automatic Root Update and Deny/Disallowed settings are honoured. Other POSIX systems use a file bundle (`SSL_CERT_FILE`/`SSL_CERT_DIR`, then a path table). Loading anchors is a `Task`. `makeFileTrustStore(files, env, …)` is portable and tested on every OS.
- **D7. HTTP/1.1 only** (RFC 9110/9112). No HTTP/2, no client pipelining, sequential keep-alive on the server. Heads carry `HttpVersion`. `Connection` owns `Transfer-Encoding`, `Content-Length`, `Connection`, `Keep-Alive`, `TE`, `Upgrade` and (client) `Host`; a caller-supplied one is refused. Fields, method, target and reason phrase come from validating factories returning `HttpResult`. `HttpErrorCode` mirrors every case of the pinned `wasi:http` `error-code`, with payloads; a test holds the names against the WIT. The existing `core::net::serve`/`HttpServer.hpp` stay untouched.
- **D8. Scope.** Everything Task 0's table maps to an OS resource is in P13, sockets and stdio included. Out of scope, because they need no new core-cpp API: the network allow-list (P14 decorates `IConnector`, `ITcpSocket` factories, `IAsyncDatagramSocket` factories and `IAsyncAddressResolver`), clocks (`EventLoop::sleepUntil`, `platform::IWallClock`), random (`core::IRandom`/`SystemRandomSource`), and `wasi:cli` environment, arguments and exit. A gap P14 finds is a core-cpp release, never a vendored edit.
- **D9. Lockstep (spec §6).** Isoline re-vendors v0.24.0 (Task 21) and Contour re-vendors v0.24.0 (Task 22) in the same cycle; Contour's build feeds its copy to Isoline, so it vendors `fs;http`.
- **D10. Rights are enforced in core-cpp's descriptor**, not by a P14 decorator. One `constexpr` table maps each operation to the `DescriptorFlags` it needs on its descriptor (and, for `openAt`, requires the child's flags ⊆ the parent's, with write-like opens needing the parent's `MutateDirectory`). Native and in-memory descriptors share it; a refusal is `NotPermitted`.
- **D11. Foreign descriptors.** `linkAt`, `renameAt` and `isSameObject` with a descriptor from another implementation or another file-system instance answer `CrossDevice` (`false` for `isSameObject`); a decorator passes its inner descriptor. No raw handle crosses the interface (it would defeat C2's shared ownership).

**How P14 maps onto this plan** (the function-level table is Task 0's `docs/design/wasi-0.3-map.md`)

| WASI 0.3 interface | core-cpp (this plan) |
|---|---|
| `wasi:filesystem/types`, `preopens` | `IDescriptorFileSystem`, `IDescriptor`, `IDirectoryStream` (Tasks 1–5) |
| `wasi:sockets/ip-name-lookup` | `ExecutorAddressResolver::resolve`, codes from D5 (Tasks 6–7) |
| `wasi:sockets/types` tcp-socket | `openTcpSocket` → `ITcpSocket`, `ISocket`/`IListener` accessors and options (Tasks 8–9) |
| `wasi:sockets/types` udp-socket | `openAsyncDatagramSocket` → `IAsyncDatagramSocket` (Task 10) |
| `wasi:cli/stdin`, `stdout`, `stderr`, `terminal-*` | `openStandardStreams`, `platform::isTerminal` (Task 11) |
| `wasi:http/types`, `handler`, `client`, server world | `core::http` (Tasks 14–18), TLS (Tasks 12–13) |
| `wasi:clocks`, `wasi:random`, `wasi:cli/environment`, `exit` | existing APIs, listed in the table, no new code |

## File Structure

```
docs/design/wasi-0.3-map.md                 Task 0: WIT function -> core-cpp API
cmake/CoreCppModules.cmake  cmake/CoreCppOptions.cmake      rows fs, http; CORE_CPP_WITH_FS/_HTTP
tests/consumer-vendored/CMakeLists.txt  .github/workflows/build.yml  docs/vendoring.md   MODULES += fs;http
src/core/async/Offload.hpp  Offload_test.cpp
src/core/fs/CMakeLists.txt
src/core/fs/FsError.hpp/.cpp/_test.cpp  posix/ErrnoTable.cpp  bsd/ErrnoTable.cpp  windows/Win32ErrorTable.cpp  windows/NtStatusTable.cpp
src/core/fs/PathPolicy.hpp/.cpp  posix/NativePathPolicy.cpp  windows/NativePathPolicy.cpp
src/core/fs/Descriptor.hpp  Rights.hpp  NativeFileSystem.hpp
src/core/fs/detail/PathWalk.hpp/.cpp/_test.cpp  detail/OwnedHandle.hpp
src/core/fs/posix/PosixDescriptor.cpp  posix/PosixPathWalk.cpp  linux/Openat2.cpp  posix/BeneathDefault.cpp  linux/BeneathDefault.cpp
src/core/fs/windows/WindowsDescriptor.cpp  windows/WindowsPathWalk.cpp  windows/NtFile.hpp
src/core/fs/testing/InMemoryDescriptorFileSystem.hpp/.cpp
src/core/fs/DescriptorTestSupport.hpp       test-only: DescriptorFixture, bytesOf/textOf, Swapper
src/core/fs/DescriptorContract_test.cpp  NativeDescriptor_test.cpp  DescriptorEscape_test.cpp  DirectoryStream_test.cpp
src/core/fs/AccessScope.hpp/.cpp/_test.cpp  posix|bsd|darwin|windows/AccessFacts.cpp   Task 18a
src/core/ConstantTime.hpp/.cpp/_test.cpp  ValueBarrierGnu.cpp  ValueBarrierMsvc.cpp       Task 18a
src/core/platform/UserPaths.hpp (cacheHome)                                         Task 18a
src/core/net/NetError.hpp  AcceptPolicy.hpp  SocketAddress.hpp/.cpp  posix|windows resolver tables
src/core/net/detail/ParkedCall.hpp          extracted from ThreadedAddressResolver.cpp
src/core/net/ExecutorAddressResolver.hpp/.cpp/_test.cpp  testing/ScriptedAddressResolver.hpp
src/core/net/IpSocketAddress.hpp/.cpp/_test.cpp  SocketOption.hpp  posix|windows/SocketOptionTable.cpp
src/core/net/ITcpSocket.hpp  posix/PosixTcpSocket.cpp  windows/IocpTcpSocket.cpp  TcpSocket_test.cpp
src/core/net/IAsyncDatagramSocket.hpp  posix/ReadinessDatagramSocket.cpp  windows/IocpDatagramSocket.cpp
src/core/net/testing/InMemoryAsyncDatagram.hpp/.cpp  AsyncDatagram_test.cpp
src/core/net/StandardStreams.hpp/.cpp  posix|windows/StreamKindTable.cpp  StandardStreams_test.cpp
src/core/net/ITlsContext.hpp  ITlsSession.hpp  ISocket.hpp  Tls.hpp  Tls.cpp  TlsPeer_test.cpp
src/core/net/TrustStore.hpp  TrustStore.cpp  darwin/DarwinChainVerifier.cpp  windows/WindowsChainVerifier.cpp
src/core/net/posix/SystemTrust.cpp  darwin/SystemTrust.cpp  windows/SystemTrust.cpp  TrustStore_test.cpp
src/core/net/TlsTestSupport.hpp             test-only: TlsLoopback, ScriptedChainVerifier
src/core/http/CMakeLists.txt  Message.hpp/.cpp/_test.cpp  Framing.hpp/.cpp/_test.cpp  SmugglingCorpus.hpp
src/core/http/Body.hpp/.cpp  Connection.hpp/.cpp/_test.cpp
src/core/http/HttpClient.hpp/.cpp/_test.cpp  testing/ScriptedConnector.hpp
src/core/http/HttpServer.hpp/.cpp/_test.cpp  HttpServerLoopback_test.cpp
src/core/http/HttpTestSupport.hpp           test-only: ScriptedServer, exchange, exchangeStalled, EchoHandler,
                                            IgnoringHandler, startSend, readAll, writeAndClose, get, textOf
docs/modules/fs.md  docs/modules/http.md  mkdocs.yml  AGENT.md  .agent/reference/source-map.md
.agent/rules/async-and-net.md  CHANGELOG.md
```

---
### Task 0: The WASI 0.3 coverage table

**Files:** `docs/design/wasi-0.3-map.md`, `mkdocs.yml`

- [ ] **Step 1: Pin the WIT.** Take the latest published `v0.3.x` tag of `WebAssembly/WASI` at execution time (Isoline's `docs/conformance.md` takes the same pin in Task 21). Record tag and commit SHA in the table's header. Fetch it into a scratch directory outside every repository.
- [ ] **Step 2: Write the table.** One row per WIT function (resource methods and constructors included) of `wasi:filesystem` (`types`, `preopens`), `wasi:sockets` (`types` tcp and udp, `ip-name-lookup`), `wasi:cli` (`stdin`, `stdout`, `stderr`, `terminal-*`, `environment`, `exit`), `wasi:http` (`types`, `handler`, `client`), `wasi:clocks` and `wasi:random`. Columns: WIT function | core-cpp API (symbol and header) | Task | note. A row with no OS resource says "host-only (P14)" and why. Every error enum in those packages gets a sub-table mapping each case to an `FsErrorCode`, `NetErrorCode`, `HttpErrorCode` or "P14 policy".
- [ ] **Step 3: Check it mechanically.** List the WIT's functions (`grep -hoE '^\s+[a-z0-9-]+: (async )?func' <wit>/*.wit`, plus `constructor`) and diff the list against the table's first column. Expected: no difference. Task 19 repeats the diff and greps every named symbol in `src/core`.
- [ ] **Step 4: Commit.** `docs: map every WASI 0.3 function to a core-cpp API`.

### Task 1: `core::fs` vocabulary, interfaces, `async::offload`, the in-memory model and the contract suite

**Files:** `cmake/CoreCppModules.cmake`, `cmake/CoreCppOptions.cmake`, `tests/consumer-vendored/CMakeLists.txt`, `.github/workflows/build.yml`, `docs/vendoring.md`, `src/core/async/{Offload.hpp,Offload_test.cpp,CMakeLists.txt}`, `src/core/fs/{CMakeLists.txt,FsError.hpp,FsError.cpp,FsError_test.cpp,posix/ErrnoTable.cpp,bsd/ErrnoTable.cpp,windows/Win32ErrorTable.cpp,windows/NtStatusTable.cpp,PathPolicy.hpp,PathPolicy.cpp,posix/NativePathPolicy.cpp,windows/NativePathPolicy.cpp,Descriptor.hpp,Rights.hpp,detail/PathWalk.hpp,detail/PathWalk.cpp,detail/PathWalk_test.cpp,testing/InMemoryDescriptorFileSystem.hpp,testing/InMemoryDescriptorFileSystem.cpp,DescriptorTestSupport.hpp,DescriptorContract_test.cpp}`

**Interfaces:** Consumes `async::Task`, `async::ResumeOn`, `async::thisCoroStopToken`, `async::IExecutor`, `platform::IWallClock`. Produces:
```cpp
namespace core::async {
/// Runs @p work on @p blocking and resumes on @p home. A stop already requested throws OperationCancelled
/// before the hop; once @p work has run, its result is returned whatever the token says.
template <typename F> [[nodiscard]] Task<std::invoke_result_t<F>> offload(IExecutor* home, IExecutor* blocking, F work);
}
namespace core::fs {
enum class FsErrorCode : std::uint8_t { Access, WouldBlock, Already, BadDescriptor, Busy, Deadlock, Quota, Exist,
    FileTooLarge, IllegalByteSequence, InProgress, Interrupted, Invalid, Io, IsDirectory, Loop, TooManyLinks,
    MessageSize, NameTooLong, NoDevice, NoEntry, NoLock, InsufficientMemory, InsufficientSpace, NotDirectory,
    NotEmpty, NotRecoverable, Unsupported, NoTty, NoSuchDevice, Overflow, NotPermitted, Pipe, ReadOnly,
    InvalidSeek, TextFileBusy, CrossDevice, Last };
[[nodiscard]] constexpr std::string_view toString(FsErrorCode code) noexcept;
struct FsError { FsErrorCode code = FsErrorCode::Io; std::int64_t systemCode = 0; std::string context;
                 [[nodiscard]] std::string toString() const; };
template <typename T> using FsResult = std::expected<T, FsError>;
struct SystemErrorRow { std::int64_t systemCode; FsErrorCode code; };
[[nodiscard]] CORE_FS_API std::span<SystemErrorRow const> systemErrorTable() noexcept;   // errno / Win32, per-OS .cpp
[[nodiscard]] CORE_FS_API std::span<SystemErrorRow const> ntStatusTable() noexcept;      // empty off Windows
[[nodiscard]] CORE_FS_API std::span<int const> noFollowSymlinkErrnos() noexcept;         // ELOOP; + EMLINK on FreeBSD
[[nodiscard]] CORE_FS_API FsError fsErrorFromSystemCode(std::int64_t systemCode, std::string context = {});
[[nodiscard]] CORE_FS_API FsError fsErrorFromNtStatus(std::int64_t status, std::string context = {});

enum class PathEncoding : std::uint8_t { Utf8Bytes, Utf16 };
enum class CaseRule : std::uint8_t { Sensitive, Insensitive };
enum class TrailingDotsAndSpaces : std::uint8_t { Allowed, Refused };
struct PathPolicy { std::string_view separators; std::string_view targetSeparators; std::span<std::string_view const> reservedNames;
    std::string_view forbiddenCharacters; PathEncoding encoding; CaseRule caseRule; TrailingDotsAndSpaces trailing; };
[[nodiscard]] CORE_FS_API PathPolicy const& posixPathPolicy() noexcept;
[[nodiscard]] CORE_FS_API PathPolicy const& windowsPathPolicy() noexcept;   // CON PRN AUX NUL COM0-9 LPT0-9 COM¹²³ LPT¹²³ CONIN$ CONOUT$
[[nodiscard]] CORE_FS_API PathPolicy const& nativePathPolicy() noexcept;    // CMake-selected source

enum class DescriptorType : std::uint8_t { Unknown, BlockDevice, CharacterDevice, Directory, Fifo, SymbolicLink, RegularFile, Socket };
enum class DescriptorFlags : std::uint8_t { None = 0, Read = 0b1, Write = 0b10, FileIntegritySync = 0b100,
    DataIntegritySync = 0b1000, RequestedWriteSync = 0b1'0000, MutateDirectory = 0b10'0000 };
enum class OpenFlags : std::uint8_t { None = 0, Create = 0b1, Directory = 0b10, Exclusive = 0b100, Truncate = 0b1000 };
// operator| and hasFlag() for both, in the shape of net::Interest / net::hasInterest
enum class SymlinkPolicy : std::uint8_t { NoFollow, Follow };
enum class Advice : std::uint8_t { Normal, Sequential, Random, WillNeed, DontNeed, NoReuse };
enum class StreamEnd : std::uint8_t { More, Reached };
struct FileTime { std::int64_t seconds = 0; std::uint32_t nanoseconds = 0; auto operator<=>(FileTime const&) const = default; };
struct NoChange {}; struct SetToNow {};
using NewTimestamp = std::variant<NoChange, SetToNow, FileTime>;
struct DescriptorStat { DescriptorType type; std::uint64_t linkCount; std::uint64_t size;
    std::optional<FileTime> accessed; std::optional<FileTime> modified; std::optional<FileTime> statusChanged; };
struct DirectoryEntry { DescriptorType type; std::string name; };
struct MetadataHash { std::uint64_t lower = 0; std::uint64_t upper = 0; auto operator<=>(MetadataHash const&) const = default; };
struct ReadChunk { std::vector<std::byte> bytes; StreamEnd end = StreamEnd::More; };
class IDirectoryStream { public: virtual ~IDirectoryStream() = default;
    /// @return The next entry, nullopt at the end; never "." or "..". An unrepresentable name is
    ///         IllegalByteSequence for that entry, and the following call continues after it.
    [[nodiscard]] virtual async::Task<FsResult<std::optional<DirectoryEntry>>> next() = 0; };
class IDescriptor { public: virtual ~IDescriptor() = default;
    [[nodiscard]] virtual async::Task<FsResult<ReadChunk>> read(std::size_t maxBytes, std::uint64_t offset) = 0;   // clamped to maxReadChunk
    [[nodiscard]] virtual async::Task<FsResult<std::size_t>> write(std::vector<std::byte> bytes, std::uint64_t offset) = 0;
    [[nodiscard]] virtual async::Task<FsResult<std::size_t>> append(std::vector<std::byte> bytes) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> advise(std::uint64_t offset, std::uint64_t length, Advice advice) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> syncData() = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> sync() = 0;
    [[nodiscard]] virtual DescriptorFlags flags() const noexcept = 0;
    [[nodiscard]] virtual async::Task<FsResult<DescriptorType>> type() = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> setSize(std::uint64_t size) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> setTimes(NewTimestamp accessed, NewTimestamp modified) = 0;
    [[nodiscard]] virtual async::Task<FsResult<DescriptorStat>> stat() = 0;
    [[nodiscard]] virtual async::Task<FsResult<MetadataHash>> metadataHash() = 0;
    [[nodiscard]] virtual async::Task<FsResult<std::unique_ptr<IDirectoryStream>>> readDirectory() = 0;
    [[nodiscard]] virtual async::Task<FsResult<std::unique_ptr<IDescriptor>>> openAt(SymlinkPolicy policy, std::string path, OpenFlags open, DescriptorFlags flags) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> createDirectoryAt(std::string path) = 0;
    [[nodiscard]] virtual async::Task<FsResult<DescriptorStat>> statAt(SymlinkPolicy policy, std::string path) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> setTimesAt(SymlinkPolicy policy, std::string path, NewTimestamp accessed, NewTimestamp modified) = 0;
    /// @param newDirectory From the same file system, or the answer is CrossDevice (D11).
    [[nodiscard]] virtual async::Task<FsResult<void>> linkAt(SymlinkPolicy policy, std::string oldPath, IDescriptor* newDirectory, std::string newPath) = 0;
    [[nodiscard]] virtual async::Task<FsResult<std::string>> readlinkAt(std::string path) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> removeDirectoryAt(std::string path) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> renameAt(std::string oldPath, IDescriptor* newDirectory, std::string newPath) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> symlinkAt(std::string target, std::string newPath) = 0;
    [[nodiscard]] virtual async::Task<FsResult<void>> unlinkFileAt(std::string path) = 0;
    [[nodiscard]] virtual async::Task<FsResult<MetadataHash>> metadataHashAt(SymlinkPolicy policy, std::string path) = 0;
    /// A bool because the name asks the question; a foreign descriptor is never the same object.
    [[nodiscard]] virtual async::Task<FsResult<bool>> isSameObject(IDescriptor* other) = 0;
};
class IDescriptorFileSystem { public: virtual ~IDescriptorFileSystem() = default;
    [[nodiscard]] virtual async::Task<FsResult<std::unique_ptr<IDescriptor>>> openPreopen(std::filesystem::path hostDirectory, DescriptorFlags flags) = 0; };
// Rights.hpp (D10)
enum class Operation : std::uint8_t { Read, Write, Append, Advise, Sync, SetSize, SetTimes, Stat, MetadataHash, ReadDirectory,
    OpenAt, CreateDirectoryAt, StatAt, SetTimesAt, LinkAt, ReadlinkAt, RemoveDirectoryAt, RenameAt, SymlinkAt, UnlinkFileAt, MetadataHashAt, Last };
struct RightsRow { Operation operation; DescriptorFlags required; };
[[nodiscard]] CORE_FS_API std::span<RightsRow const> rightsTable() noexcept;
[[nodiscard]] CORE_FS_API FsResult<void> checkOpenRights(DescriptorFlags parent, OpenFlags open, DescriptorFlags child) noexcept;
namespace detail {
struct PathPlan { std::vector<std::string> components; };   // "" -> NoEntry; "." kept only as the whole path
[[nodiscard]] FsResult<PathPlan> planRelativePath(std::string_view path, PathPolicy const& policy);
[[nodiscard]] FsResult<void> spliceSymlink(PathPlan& plan, std::size_t at, std::string_view target, PathPolicy const& policy);
}
namespace testing {
class CORE_FS_API InMemoryDescriptorFileSystem final: public IDescriptorFileSystem {
  public: InMemoryDescriptorFileSystem(async::IExecutor& home, async::IExecutor& blocking, platform::IWallClock const& clock,
                                       PathPolicy const& policy = posixPathPolicy(), std::size_t maxReadChunk = 1 << 20);
    void addDirectory(std::string path); void addFile(std::string path, std::string content);
    void addSymlink(std::string path, std::string target); /* + openPreopen override */ };
}}
```
The fake resolves through the same `planRelativePath`/`spliceSymlink`, enforces the same `rightsTable`, honours the policy's `CaseRule`, and suspends through `async::offload`; a fake that resolved inline would make every test over it vacuous (`rules/testing.md`). `DescriptorTestSupport.hpp` (test-only) holds `FixtureKind {InMemory, Native}`, `DescriptorFixture` (`platform::ManualClock`, `net::testing::TestLoop` as home, `async::testing::ManualExecutor` as blocking; `run(task)` alternates `loop.drain()` and `blocking.drain()`, bounded at 10 000 rounds, failing with what it waited for), `requireSymlinks()` returning a status the test turns into `SKIP`, `bytesOf`/`textOf`; it links `core::net` and Catch2 as a test binary may.

- [ ] **Step 1: Add the module and option rows, and the vendored smoke.** `option(CORE_CPP_WITH_FS "Build core::fs, the descriptor-relative file system" ON)`; `core_cpp_module(NAME fs KIND STATIC DEPS base log async platform PLATFORMS native WHEN CORE_CPP_WITH_FS)` after `net`. Per-OS sources through the `if(WIN32)/elseif(CORE_CPP_PLATFORM_BSD OR APPLE)/else` chain for the errno table and `NativePathPolicy.cpp`. Windows links `ntdll` PRIVATE. Add `fs;http` to the vendored smoke's MODULES (both the CMakeLists comment and `build.yml`) and to `docs/vendoring.md`'s examples. If configure does not already name the option when an enabled module's directory is missing, add that `FATAL_ERROR`.
- [ ] **Step 2: Write the failing tests.**
  - `Offload_test.cpp` (async binary): work runs only after `blocking.drain()`, resumes only after `home.drain()`; a stop requested before the call throws and never runs the work; a stop requested while the work is parked still returns the work's result.
  - `FsError_test.cpp`: every code has a name; every table row maps below `Last`; `ENOENT`/`ERROR_FILE_NOT_FOUND`/`STATUS_OBJECT_NAME_NOT_FOUND` are `NoEntry` with the raw code kept; an unknown code is `Io`. (The `#ifdef _WIN32` selects test data, not logic.)
  - `PathWalk_test.cpp`, a table over both policies: `/etc` and `C:x` and `\\srv\x` → `NotPermitted`/`Invalid` per policy; embedded NUL → `Invalid`; invalid UTF-8 → `IllegalByteSequence`; `a/./b//c` → `a,b,c`; `""` → `NoEntry`; `"."` → the directory; `a:b` and `a\b` accepted under POSIX, `Invalid` under Windows; `nul.txt`, `COM¹`, `CONIN$`, `x.` refused under Windows only; `spliceSymlink` with `..\x` splits on `\` under Windows.
  - `DescriptorContract_test.cpp` (InMemory only until Task 2):
```cpp
TEST_CASE("contract: written bytes read back with an end marker", "[fs][contract]")
{
    auto fixture = DescriptorFixture::create(GENERATE(FixtureKind::InMemory));   // Native joins in Task 2
    using enum core::fs::OpenFlags;
    auto file = fixture.run(fixture.root().openAt(core::fs::SymlinkPolicy::NoFollow, "f.txt", Create | Exclusive,
                                                  core::fs::DescriptorFlags::Read | core::fs::DescriptorFlags::Write));
    REQUIRE(file.has_value());
    CHECK(fixture.run((*file)->write(bytesOf("hello"), 0)).value() == 5);
    CHECK(textOf(fixture.run((*file)->read(64, 0)).value().bytes) == "hello");
    CHECK(fixture.run((*file)->read(64, 5)).value().end == core::fs::StreamEnd::Reached);
    CHECK(fixture.run(fixture.root().openAt(core::fs::SymlinkPolicy::NoFollow, "f.txt", Create | Exclusive,
                                            core::fs::DescriptorFlags::Write)).error().code == core::fs::FsErrorCode::Exist);
}
```
    plus: `a/../../x` → `NotPermitted`; a read-only preopen refuses `openAt(Write)`, `openAt(Create)`, `createDirectoryAt`, `unlinkFileAt`, `renameAt`, `symlinkAt`, `setTimesAt` with `NotPermitted` and changes nothing; a child opened with more flags than its parent is `NotPermitted`; `read(1 << 30, 0)` returns at most `maxReadChunk` bytes; a foreign descriptor passed to `renameAt` is `CrossDevice`. Names are case-unique, and one case runs each policy.
- [ ] **Step 3: Confirm it fails.** `PFX cmake --preset clang-debug && PFX cmake --build --preset clang-debug -j4`. Expected: FAIL, `core/fs/Descriptor.hpp` and `core/async/Offload.hpp` do not exist.
- [ ] **Step 4: Implement.** Error tables as `constexpr std::array<SystemErrorRow, N>` (POSIX: every errno in WASI's `error-code`; Win32: `ERROR_ACCESS_DENIED→Access`, `ERROR_FILE_NOT_FOUND`/`ERROR_PATH_NOT_FOUND→NoEntry`, `ERROR_ALREADY_EXISTS`/`ERROR_FILE_EXISTS→Exist`, `ERROR_DIR_NOT_EMPTY→NotEmpty`, `ERROR_NOT_SAME_DEVICE→CrossDevice`, `ERROR_DISK_FULL→InsufficientSpace`, `ERROR_SHARING_VIOLATION→Busy`, `ERROR_INVALID_NAME→Invalid`, `ERROR_CANT_RESOLVE_FILENAME→Loop`, `ERROR_NO_UNICODE_TRANSLATION→IllegalByteSequence`; NTSTATUS: the codes `NtCreateFile`/`NtSetInformationFile`/`NtFsControlFile` return, mapped directly, with an `Io` default). Lookups are linear with an `Io` default. `PathPolicy` rows are `constexpr` data. The fake is a node map keyed by inode number; `SetToNow` reads the injected `IWallClock`.
- [ ] **Step 5: Confirm it passes.** `PFX ctest --preset clang-debug -L fs --output-on-failure -j4` and `-L async`. Expected: PASS.
- [ ] **Step 6: Commit.** `feat(fs): descriptor vocabulary, rights, path policy and the in-memory model` (the `async::offload` header in the same commit, `feat(async)` noted in the body).

### Task 2: Native descriptors off the loop (POSIX and Windows)

**Files:** `src/core/fs/{NativeFileSystem.hpp,detail/OwnedHandle.hpp,posix/PosixDescriptor.cpp,windows/WindowsDescriptor.cpp,NativeDescriptor_test.cpp}`, `DescriptorContract_test.cpp` (adds `FixtureKind::Native`), `DescriptorTestSupport.hpp`

**Interfaces:** Consumes Task 1, `core::IRandom`, `core::hmacSha256`. Produces:
```cpp
enum class BeneathStrategy : std::uint8_t { Best, ComponentWalk };
struct NativeFileSystemOptions { std::size_t maxSymlinkHops = 40; BeneathStrategy strategy = BeneathStrategy::Best;
    std::size_t maxReadChunk = 1 << 20; PathPolicy const* policy = nullptr; /* null = nativePathPolicy() */ };
/// @param random Keys metadata hashes with a secret drawn once, here.
[[nodiscard]] CORE_FS_API std::unique_ptr<IDescriptorFileSystem> makeNativeDescriptorFileSystem(
    async::IExecutor& home, async::IExecutor& blocking, platform::IWallClock const& wallClock, IRandom& random,
    NativeFileSystemOptions options = {});
// detail/OwnedHandle.hpp: the native handle; closed by its destructor. Every offloaded job captures a
// std::shared_ptr<OwnedHandle> copy, so a handle outlives every job that names it (C2).
```

- [ ] **Step 1: Write the failing tests** (Review Focus 2).
  - *"every descriptor operation parks on the blocking executor"*: a table of one lambda per `IDescriptor` operation (and `openPreopen`). For each row: spawn it on the `TestLoop`, `loop.drain()`, check no outcome and `blocking.pending() == 1`; `blocking.drain()`, check still no outcome (resumed home, not inline); `loop.drain()`, check the outcome. Temporary directories come from `core::testing::ScopedTempDir`.
  - *"a descriptor dropped under a parked read never reads a reused handle"*: open `a` (content `"AAAA"`), start `read(4, 0)`, drop the descriptor while the read is parked, open `b` (content `"BBBB"`), drain. The read returns `BadDescriptor` or `"AAAA"`, never `"BBBB"`.
  - Contract over both kinds: `stat` reports type, size and a plausible mtime; `setTimes` to an explicit instant round-trips and `SetToNow` equals the injected clock on Windows and in-memory; `advise` accepts every `Advice`; **a write at offset 0 after an `append` lands at 0**; a write changes `metadataHash`; two file systems with different secrets give different hashes for one file.
- [ ] **Step 2: Confirm it fails.** Build. Expected: FAIL, `makeNativeDescriptorFileSystem` is undeclared.
- [ ] **Step 3: Implement** one `NativeDescriptor` per OS, every system call inside `async::offload` with the `OwnedHandle` captured by value.
  - **POSIX:** `pread`, `pwrite`; `append` is `pwritev2(…, RWF_APPEND)` on Linux and, elsewhere, a second handle opened at `openAt` time from the same held parent with `O_APPEND`, checked by `(st_dev, st_ino)` against the first; never `dup` (it shares status flags and offset). `posix_fadvise` (Linux), `F_RDADVISE` for `WillNeed` and success otherwise (macOS), `fdatasync`/`fsync` (`F_FULLFSYNC` on macOS), `ftruncate`, `futimens` (`UTIME_NOW` for `SetToNow`), `fstat` through a per-OS timestamp accessor.
  - **Windows:** `ReadFile`/`WriteFile` with an `OVERLAPPED` offset on a synchronous handle; `append` through a second handle opened with `FILE_APPEND_DATA` only; `SetFileInformationByHandle(FileEndOfFileInfo / FileBasicInfo)` (`SetToNow` from the injected `IWallClock`); `GetFileInformationByHandleEx(FileBasicInfo, FileStandardInfo, FileIdInfo)`; FILETIME converts with the 116444736000000000-tick offset; `advise` is a successful no-op.
  - **Metadata hash:** HMAC-SHA-256 (`core::hmacSha256`) keyed by a 32-byte secret drawn from `random` at construction, over (device, file id, size, mtime, ctime), truncated to 128 bits. It changes on modification and reveals none of its inputs; identity is `isSameObject`'s job, not the hash's.
  - The advice table per OS is a `constexpr` array. Rights are checked from `rightsTable()` before any hop. `openPreopen` opens once with `O_DIRECTORY|O_CLOEXEC` (`O_PATH` is not used for the preopen itself) or `FILE_FLAG_BACKUP_SEMANTICS`.
  - In this task the `*At` operations accept single-component names only; Tasks 3 and 4 replace that.
- [ ] **Step 4: Confirm it passes.** `-L fs` under `clang-debug`, `clang-debug-shared`, `clang-asan-ubsan` and `clang-tsan`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(fs): native descriptors on POSIX and Windows, offloaded to an injected executor`.

### Task 3: Beneath resolution on POSIX and Linux

**Files:** `src/core/fs/{posix/PosixPathWalk.cpp,linux/Openat2.cpp,posix/BeneathDefault.cpp,linux/BeneathDefault.cpp,CMakeLists.txt,DescriptorEscape_test.cpp,DescriptorTestSupport.hpp}`

**Interfaces:** Consumes `PathPlan`, `spliceSymlink`, `NativeFileSystemOptions`, `noFollowSymlinkErrnos()`. Produces the complete POSIX `openAt`, `statAt`, `setTimesAt`, `linkAt`, `readlinkAt`, `removeDirectoryAt`, `renameAt`, `symlinkAt`, `unlinkFileAt`, `metadataHashAt`, `createDirectoryAt`. Internal: `FsResult<detail::Resolved> detail::resolveBeneath(OwnedHandle const& root, PathPlan const&, SymlinkPolicy, NativeFileSystemOptions const&)` returning either a held directory plus a final name that **must** be acted on with no-follow, or a held handle for a final `.`/`..`/followed link. `Best` comes from exactly one CMake-chosen `BeneathDefault.cpp` (Linux: `openat2`; other POSIX: the walker), the `DefaultBackend.cpp` pattern.

- [ ] **Step 1: Write the failing tests** (Review Focus 1). Native cases `SKIP` when the fixture reports no symlink privilege.
  - *"no \*At operation reaches outside the preopen"*: one generated table, every `*At` operation × {Follow, NoFollow} × {relative outward link `up → ../`, absolute link, trailing `..`, `a/../..`, last component a link to `..`} × {Best, ComponentWalk} × {InMemory, Native}. An outside decoy (`<outside>/decoy`, a file, and `<outside>/dir`) sits at every escape target. Each row asserts `NotPermitted` (`Invalid` for `linkAt(Follow)`), and that the decoy's stat, mtime and link count are unchanged.
  - *"a symlink cycle ends in Loop, not a hang"* over both kinds.
  - *"a directory swapped for an outward symlink mid-walk never yields a descriptor outside the preopen"* (no tag beyond `[fs][escape]`):
```cpp
auto fixture = DescriptorFixture::createNative({ .strategy = GENERATE(core::fs::BeneathStrategy::Best, core::fs::BeneathStrategy::ComponentWalk) });
REQUIRE_SYMLINKS(fixture);                              // SKIP without the privilege
fixture.writeFile("d/inside.txt", "inside");
fixture.writeOutsideFile("inside.txt", "outside");      // the decoy at the escape target, distinct metadataHash
auto swapper = fixture.startSwapper("d", "../");        // test-only RAII thread: rename(dir) <-> rename(symlink)
auto openedInside = 0; auto refused = 0;
for (auto const round: std::views::iota(0, 2000))       // bounded by count, not by wall time
{
    auto opened = fixture.run(fixture.root().openAt(core::fs::SymlinkPolicy::Follow, "d/inside.txt",
                                                    core::fs::OpenFlags::None, core::fs::DescriptorFlags::Read));
    if (opened) { REQUIRE(fixture.isInsideRoot(**opened)); ++openedInside; } else ++refused;
    std::ignore = fixture.run(fixture.root().statAt(core::fs::SymlinkPolicy::Follow, "d/inside.txt"));
    std::ignore = fixture.run(fixture.root().setTimesAt(core::fs::SymlinkPolicy::Follow, "d/inside.txt", core::fs::NoChange {}, core::fs::NoChange {}));
    INFO(round);
}
CHECK(swapper.swaps() > 100);
CHECK(openedInside > 0);
CHECK(refused > 0);
CHECK(fixture.outsideUnchanged());
```
  - `openat2` returning `EAGAIN` (an injected syscall seam in `Openat2.cpp`, test-only) retries, then falls back to the walker for that call.
- [ ] **Step 2: Confirm it fails.** `-L fs`. Expected: FAIL; Task 2's single-component `*At` returns `Invalid` for multi-component paths.
- [ ] **Step 3: Implement.**
  - **Linux `Best`:** `syscall(SYS_openat2, …, RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS)` for the parent; the final call carries `O_NOFOLLOW`/`AT_SYMLINK_NOFOLLOW`, and `Follow` on the last component is spliced by the walker. `EXDEV` → `NotPermitted`; `EAGAIN` up to 8 retries then the walker; availability probed once at construction (`ENOSYS`/`EPERM` → walker), kept in the file-system instance.
  - **Walker:** a stack of held directory handles opened with `openat(top, c, O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)`, or `O_PATH|O_DIRECTORY|O_NOFOLLOW` where defined (Linux, FreeBSD ≥ 13) so execute-only directories the kernel can traverse still resolve. An errno in `noFollowSymlinkErrnos()` (`ELOOP`; FreeBSD also `EMLINK`) or `ENOTDIR` on a symlink → `readlinkat` + `spliceSymlink`; `..` pops, popping the root is `NotPermitted`; hops capped by `maxSymlinkHops`.
  - Final operations: `fstatat`/`utimensat`/`linkat` with `AT_SYMLINK_NOFOLLOW` and flags 0 for `linkat`; a final `.`/`..` or followed link uses the held handle (`fstat`, `futimens`). `linkAt(Follow)` → `Invalid`. `renameAt`/`linkAt` resolve both parents first.
- [ ] **Step 4: Confirm it passes.** `-L fs` under `clang-debug`, `clang-asan-ubsan` and `clang-tsan`. Expected: PASS, swap counts reported.
- [ ] **Step 5: Commit.** `feat(fs): beneath-only resolution on POSIX with openat2 and a component walker`.

### Task 4: Beneath resolution on Windows

**Files:** `src/core/fs/{windows/WindowsPathWalk.cpp,windows/NtFile.hpp,windows/WindowsDescriptor.cpp,DescriptorEscape_test.cpp}`, `CHANGELOG.md` (ntdll)

**Interfaces:** The same `*At` surface and `detail::resolveBeneath` as Task 3, for Windows. `windows/NtFile.hpp` (private) declares the few `ntdll` entry points used (`NtCreateFile`, `NtSetInformationFile`, `NtFsControlFile`, `NtQueryInformationFile`) from `<winternl.h>`; it is never included by a public header.

- [ ] **Step 1: Write the failing tests.** Task 3's escape table and swap test run here unchanged (they are per-OS by construction); add: a junction and a mount point inside the preopen are `NotPermitted` to traverse; a file symlink and a directory symlink with a **relative** target containing `\` resolve beneath; a non-surrogate reparse tag (a test file carrying a private non-surrogate tag set by `FSCTL_SET_REPARSE_POINT`, `SKIP` without the privilege) opens normally; `symlinkAt` creates a file or directory link by the target's type, with `SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE`; the swap test's `swaps()` stays above 100 (the walker's handles are opened with `FILE_SHARE_DELETE`, so the swapper's renames are not refused).
- [ ] **Step 2: Confirm it fails** in CI (`cl-debug`, `clangcl-release`) or under wine with the cross toolchain. Expected: FAIL.
- [ ] **Step 3: Implement.**
  - Every component: `NtCreateFile` with `OBJECT_ATTRIBUTES.RootDirectory = top`, `FILE_OPEN_REPARSE_POINT`, `FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE`. `NTSTATUS` → `fsErrorFromNtStatus`.
  - Reparse points: `IO_REPARSE_TAG_SYMLINK` is read with `FSCTL_GET_REPARSE_POINT` and spliced, honouring `SYMLINK_FLAG_RELATIVE` and splitting the target on `PathPolicy::targetSeparators` (`\` and `/`); an absolute, drive or UNC target is `NotPermitted`. Other **name-surrogate** tags (junctions, mount points) are `NotPermitted`. Non-surrogate tags (OneDrive, dedup, AppExecLink) are opened normally.
  - `linkAt`: `NtSetInformationFile(FileLinkInformation)` with `RootDirectory` = the resolved new parent. `renameAt`: `NtSetInformationFile(FileRenameInformation)` likewise. `symlinkAt` and `readlinkAt`: `NtCreateFile(RootDirectory, FILE_CREATE | FILE_OPEN_REPARSE_POINT)` then `FSCTL_SET_REPARSE_POINT` / `FSCTL_GET_REPARSE_POINT`; `CreateSymbolicLinkW` (path-based) is not used.
  - Link `ntdll` PRIVATE; CHANGELOG records it.
- [ ] **Step 4: Confirm it passes** on `cl-debug`, `clangcl-release` and `cl-release-shared` in CI. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(fs): beneath-only resolution on Windows through NtCreateFile`.

### Task 5: Streaming `readDirectory`, `isSameObject` and `metadataHashAt`

**Files:** `src/core/fs/{posix/PosixDescriptor.cpp,windows/WindowsDescriptor.cpp,testing/InMemoryDescriptorFileSystem.cpp,DirectoryStream_test.cpp}`

**Interfaces:** Native and in-memory `IDirectoryStream`. POSIX: each stream opens its own handle with `openat(fd, ".", O_RDONLY|O_DIRECTORY|O_CLOEXEC)` and `fdopendir`s it, reading batches of `readdir`; Windows: a fresh handle per stream and `GetFileInformationByHandleEx(FileIdBothDirectoryInfo)` in 64 KiB batches. Each batch is one `offload` with the stream's `OwnedHandle` captured. `isSameObject`: `(st_dev, st_ino)`, or the `FileIdInfo` volume serial plus 128-bit id; a foreign descriptor is `false`.

- [ ] **Step 1: Write the failing tests** over both kinds: 300 files and one directory stream every entry once, typed, without `.`/`..`; **two consecutive streams each yield 301 entries; two interleaved streams together yield each name exactly twice**; two opens of one file are the same object, and `metadataHash` equals `metadataHashAt(NoFollow)`; a POSIX entry whose name is not UTF-8 yields `IllegalByteSequence` for that entry and the stream continues (native POSIX only).
- [ ] **Step 2: Confirm it fails.** Expected: FAIL; `readDirectory` returns `Unsupported` (Task 2 stub).
- [ ] **Step 3: Implement** as above.
- [ ] **Step 4: Confirm it passes.** Expected: PASS.
- [ ] **Step 5: Commit.** `feat(fs): streamed directory reads and object identity`.

### Task 6: Classified resolver failures

**Files:** `src/core/net/{NetError.hpp,NetError_test.cpp,AcceptPolicy.hpp,AcceptPolicy.cpp,SocketAddress.hpp,SocketAddress.cpp,IAsyncAddressResolver.hpp,ThreadedAddressResolver.cpp,posix/SocketsPosix.cpp,windows/…,testing/ScriptedAddressResolver.hpp}`

**Interfaces:** `NetErrorCode::NameNotFound` and `ResolverTemporaryFailure`, before `Last`, with `toString` "name not found" and "resolver temporarily unavailable". Also:
```cpp
// IAddressResolver, non-pure; the default wraps resolve() into NetErrorCode::AddressError:
[[nodiscard]] virtual std::expected<std::vector<ResolvedEndpoint>, NetError> resolveClassified(std::string_view host, std::uint16_t port);
struct ResolverErrorRow { int gaiCode; NetErrorCode code; };
[[nodiscard]] CORE_NET_API std::span<ResolverErrorRow const> resolverErrorTable() noexcept;   // per-OS .cpp
```

- [ ] **Step 1: Write the failing tests.** The table maps `EAI_NONAME` (and `EAI_NODATA` where the POSIX table file defines it) → `NameNotFound`, `EAI_AGAIN` → `ResolverTemporaryFailure`, `EAI_FAIL` → `AddressError`; `WSAHOST_NOT_FOUND`/`WSATRY_AGAIN` on Windows (test data selected by `#ifdef`, not logic). The default `resolveClassified` over a `ScriptedAddressResolver::failWith("no such host")` is `AddressError` with the message in `context`. `ThreadedAddressResolver` and `InlineAddressResolver` over a `failWithCode({NameNotFound})` script report `NameNotFound`.
- [ ] **Step 2: Confirm it fails.** `-L net`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.** Add the codes; extend every `NetErrorCode`-indexed table (`acceptDispositionOf` included; the `Last`-driven completeness tests in `NetError_test.cpp` and `AcceptPolicy_test.cpp` enforce it). `SystemAddressResolver` overrides `resolveClassified` through the table. `ThreadedAddressResolver` and `InlineAddressResolver` call `resolveClassified`. `ScriptedAddressResolver`: `answer(host, endpoints)`, `failWith(message)`, `failWithCode(NetError)`, `hold()`/`release()`, `calls()`; literals are answered by `detail::isNumericHost` parsing, not by the script.
- [ ] **Step 4: Confirm it passes.** `-L net`; then `rg -n 'NetErrorCode' ` over the consumers in `.agent/reference/consumers.md` for exhaustive `switch`es, recorded for the PR's "Consumer impact" and for Task 22. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net)!: classify name-not-found and temporary resolver failures`.

### Task 7: `ExecutorAddressResolver`, a resolver that owns no threads

**Files:** `src/core/net/{detail/ParkedCall.hpp,ThreadedAddressResolver.cpp,ExecutorAddressResolver.hpp,ExecutorAddressResolver.cpp,ExecutorAddressResolver_test.cpp,CMakeLists.txt}`

**Interfaces:** Consumes `resolveClassified`, `detail::isNumericHost`, `async::ResumeOn`, `async::DetachedTask`, the stop-token protocol of `IAsyncAddressResolver::resolve`. Produces:
```cpp
struct ExecutorResolverOptions { std::size_t maxInFlight { 256 }; };
class CORE_NET_API ExecutorAddressResolver final: public IAsyncAddressResolver {
  public:
    /// @param blocking Where lookups run; must be drained or stopped before the loop dies.
    /// @param inner Shared, because a job may outlive the resolver.
    ExecutorAddressResolver(async::IExecutor& blocking, std::shared_ptr<IAddressResolver> inner, ExecutorResolverOptions options = {});
    [[nodiscard]] async::Task<ResolveResult> resolve(std::string host, std::uint16_t port, EventLoop* loop) override;
    [[nodiscard]] std::size_t refused() const noexcept;
    [[nodiscard]] std::size_t offloaded() const noexcept;
    [[nodiscard]] std::size_t inFlight() const noexcept;
};
```
**Slot rule:** a cancelled lookup keeps its `maxInFlight` slot until `inner.resolveClassified` returns; a job dropped unrun by its executor releases the slot and settles the waiter `Cancelled` through an RAII guard in the detached frame.

- [ ] **Step 1: Write the failing tests** (Review Focus 3), over `TestLoop`, `ManualExecutor` and `ScriptedAddressResolver`.
  - A literal (`127.0.0.1`) resolves inline: `blocking.pending() == 0`, `offloaded() == 0`, `inner->calls() == 0`.
  - *"a stop during an offloaded lookup throws on the loop and discards the late answer"*, in the shape of `ThreadedAddressResolver_test.cpp`'s cancel case: `loop.spawn(resolveOrUnwind(…))`, `loop.drain()`, `REQUIRE(blocking.pending() == 1)`, `loop.rootStopSource().request_stop()`, `loop.drain()`, `CHECK(cancelled)`, `CHECK(resolver.inFlight() == 1)` (slot still held), `blocking.drain()`, `CHECK(loop.drain() == 0)`, `CHECK(resolver.inFlight() == 0)`, `CHECK(inner->calls() == 1)`.
  - A `ManualExecutor` destroyed with the job queued settles the waiter `Cancelled` and frees the slot.
  - A full budget (`maxInFlight = 1`) refuses the second lookup with `WouldBlock` and counts `refused() == 1`.
  - The resolver destroyed before `blocking.drain()` leaves no dangling access (ASan).
  - `[threading]`: on an `async::ThreadPoolExecutor`, a stop races a completion 1000 times; every outcome is an answer or `OperationCancelled`, never both, never neither.
- [ ] **Step 2: Confirm it fails.** `-L net`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.** Move `ResolveSlot`, `CancelLookup` and the stop-aware awaiter from `ThreadedAddressResolver.cpp` into `detail/ParkedCall.hpp` as `ParkedCall<T>` with one `enum class SlotState : std::uint8_t { Pending, Answered, Cancelled }` replacing the two bools; `ThreadedAddressResolver` uses it (its tests stay green). `resolve`: literal or null loop → inline; else reserve a slot (or `WouldBlock`), start a `DetachedTask` that does `co_await ResumeOn{blocking}`, calls `inner->resolveClassified`, fills the slot and `loop->submit`s the waiter; then await the parked call. Shared state lives in a `std::shared_ptr`.
- [ ] **Step 4: Confirm it passes.** `-L net` under `clang-debug`, `clang-asan-ubsan` and `clang-tsan`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net): ExecutorAddressResolver runs lookups on an injected executor`.

### Task 8: Socket addressing: `IpSocketAddress` and endpoint accessors with ports

**Files:** `src/core/net/{IpSocketAddress.hpp,IpSocketAddress.cpp,IpSocketAddress_test.cpp,ISocket.hpp,ISocket.cpp,IListener.hpp,posix/PosixSocket.cpp,posix/PosixListener.cpp,windows/IocpSocket.cpp,Tls.cpp,testing/SocketDecorator.hpp,testing/InMemorySocket.cpp,SocketEndpoints_test.cpp,CMakeLists.txt}`

**Interfaces:**
```cpp
struct Ipv4Address { std::array<std::uint8_t, 4> octets {}; auto operator<=>(Ipv4Address const&) const = default; };
struct Ipv6Address { std::array<std::uint16_t, 8> segments {}; auto operator<=>(Ipv6Address const&) const = default; };
enum class AddressFamily : std::uint8_t { Ipv4, Ipv6 };
struct IpSocketAddress { std::variant<Ipv4Address, Ipv6Address> address; std::uint16_t port = 0;
    std::uint32_t flowInfo = 0; std::uint32_t scopeId = 0; };
[[nodiscard]] CORE_NET_API ResolvedEndpoint toEndpoint(IpSocketAddress const& address) noexcept;
[[nodiscard]] CORE_NET_API std::expected<IpSocketAddress, NetError> toIpSocketAddress(ResolvedEndpoint const& endpoint); // Unsupported for non-IP
// ISocket and IListener, non-pure, default NetErrorCode::Unsupported:
[[nodiscard]] virtual std::expected<ResolvedEndpoint, NetError> localEndpoint() const;
[[nodiscard]] virtual std::expected<ResolvedEndpoint, NetError> remoteEndpoint() const;   // ISocket only
```
- [ ] **Step 1: Write the failing tests.** Round trips over a table (IPv4, IPv6, IPv4-mapped IPv6, `fe80::1%scope` with a flow label); over `makeDefaultBackend()` in the `loopback` binary: listen on `127.0.0.1:0` and `[::1]:0`, connect; the client's `remoteEndpoint` port equals the listener's `localEndpoint` port, the client's `localEndpoint` port is non-zero and equals the accepted socket's `remoteEndpoint` port; a TLS-wrapped socket and a `testing::SocketDecorator` forward both; `InMemorySocket` returns the endpoints its pair was created with.
- [ ] **Step 2: Confirm it fails.** Expected: FAIL to compile.
- [ ] **Step 3: Implement.** `getsockname`/`getpeername` into `ResolvedEndpoint` (POSIX and IOCP sockets, `PosixListener`, the IOCP listener); `SocketDecorator`, the TLS socket and `SplitSocket` forward. Conversions are pure over `sockaddr_in`/`sockaddr_in6` in `IpSocketAddress.cpp`.
- [ ] **Step 4: Confirm it passes.** `-L net` and `-L loopback`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net): local and remote endpoints with ports, and IpSocketAddress`.

### Task 9: The TCP socket lifecycle: bind, then connect or listen, with options

**Files:** `src/core/net/{SocketOption.hpp,posix/SocketOptionTable.cpp,windows/SocketOptionTable.cpp,ITcpSocket.hpp,posix/PosixTcpSocket.cpp,windows/IocpTcpSocket.cpp,ISocket.hpp,IListener.hpp,TcpSocket_test.cpp,CMakeLists.txt}`

**Interfaces:**
```cpp
enum class SocketOption : std::uint8_t { ReceiveBufferSize, SendBufferSize, UnicastHopLimit, KeepAliveEnabled,
    KeepAliveIdleTime, KeepAliveInterval, KeepAliveCount, Last };
struct SocketOptionRow { SocketOption option; AddressFamily family; int level; int name; OptionScale scale; };  // OptionScale {Identity, KernelDoubles, Seconds}
[[nodiscard]] CORE_NET_API std::span<SocketOptionRow const> socketOptionTable() noexcept;     // per-OS .cpp
// ISocket, IListener, ITcpSocket, IAsyncDatagramSocket (non-pure on the first two, default Unsupported):
[[nodiscard]] virtual std::expected<std::uint64_t, NetError> option(SocketOption option) const;
[[nodiscard]] virtual std::expected<void, NetError> setOption(SocketOption option, std::uint64_t value);
/// An unconnected TCP socket: WASI's tcp-socket before connect or listen.
class ITcpSocket { public: virtual ~ITcpSocket() = default;
    /// Sets the OS's reuse-address row first (SO_REUSEADDR on POSIX, SO_EXCLUSIVEADDRUSE on Windows).
    [[nodiscard]] virtual std::expected<void, NetError> bind(ResolvedEndpoint local) = 0;
    /// Consumes the socket; a second call is BadHandle. Binds to the wildcard first if unbound.
    [[nodiscard]] virtual async::Task<SocketResult> connect(ResolvedEndpoint remote) = 0;
    [[nodiscard]] virtual std::expected<std::unique_ptr<IListener>, NetError> listen(std::uint32_t backlog) = 0;
    [[nodiscard]] virtual std::expected<ResolvedEndpoint, NetError> localEndpoint() const = 0;
    /* option / setOption */ };
[[nodiscard]] CORE_NET_API std::expected<std::unique_ptr<ITcpSocket>, NetError> openTcpSocket(EventLoop& loop, AddressFamily family);
```
- [ ] **Step 1: Write the failing tests** (`loopback` binary, every OS).
  - Bind to port 0, `localEndpoint` reports the ephemeral port; connect from a socket bound to a chosen local port and the server sees that port.
  - **Reuse address:** a listener accepts one connection, the server side closes first (TIME_WAIT), then a fresh `openTcpSocket` + `bind` + `listen` on the same port succeeds; while a listener is live, a second `bind` to its port is `AddressInUse`.
  - Every `SocketOption` sets and reads back on a connected socket and on a listener (buffer sizes compare with the row's scale; hop limit on both families); `connect` after `connect` is `BadHandle`; `listen(backlog)` on an unbound socket binds the wildcard.
  - A stop during `connect` throws `OperationCancelled`; closing the loop's resource returns `Cancelled`.
- [ ] **Step 2: Confirm it fails.** Expected: FAIL to compile.
- [ ] **Step 3: Implement.** POSIX: a non-blocking socket, `bind`, then the existing readiness dial primitives for `connect` and `adoptListener` for `listen`. Windows: `ConnectEx` (which needs the bind) through `IocpDial`, `AcceptEx` through the IOCP listener adopting the bound handle. Options through the row table (Linux's `SO_RCVBUF` doubling is a row's `KernelDoubles` scale; `IP_TTL`/`IPV6_UNICAST_HOPS` by family; keep-alive rows reuse `detail::armKeepAlive`).
- [ ] **Step 4: Confirm it passes.** `-L net`, `-L loopback` locally; Windows and macOS in CI. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net): unconnected TCP sockets with bind, connect, listen and options`.

### Task 10: `IAsyncDatagramSocket`, driven by the EventLoop (readiness and IOCP)

**Files:** `src/core/net/{IAsyncDatagramSocket.hpp,posix/ReadinessDatagramSocket.cpp,windows/IocpDatagramSocket.cpp,testing/InMemoryAsyncDatagram.hpp,testing/InMemoryAsyncDatagram.cpp,AsyncDatagram_test.cpp,AsyncDatagramLoopback_test.cpp,CMakeLists.txt}`

**Interfaces:**
```cpp
struct AsyncDatagram { std::vector<std::byte> payload; ResolvedEndpoint from; };
class IAsyncDatagramSocket { public: virtual ~IAsyncDatagramSocket() = default;
    [[nodiscard]] virtual std::expected<void, NetError> bind(ResolvedEndpoint local) = 0;
    /// nullopt disconnects. A connected socket only receives from, and sends by default to, the remote.
    [[nodiscard]] virtual std::expected<void, NetError> connect(std::optional<ResolvedEndpoint> remote) = 0;
    /// One datagram, at most maxBytes (clamped to MaxIpv6DatagramPayload); a larger one is MessageTooLarge, never truncated.
    [[nodiscard]] virtual async::Task<std::expected<AsyncDatagram, NetError>> receive(std::size_t maxBytes) = 0;
    /// @param to nullopt = the connected remote.
    [[nodiscard]] virtual async::Task<std::expected<void, NetError>> send(std::vector<std::byte> payload, std::optional<ResolvedEndpoint> to) = 0;
    [[nodiscard]] virtual std::expected<ResolvedEndpoint, NetError> localEndpoint() const = 0;
    [[nodiscard]] virtual std::expected<ResolvedEndpoint, NetError> remoteEndpoint() const = 0;
    /* option / setOption */
    virtual void close() noexcept = 0; };
[[nodiscard]] CORE_NET_API std::expected<std::unique_ptr<IAsyncDatagramSocket>, NetError> openAsyncDatagramSocket(EventLoop& loop, AddressFamily family);
namespace testing { class CORE_NET_API InMemoryAsyncDatagramNetwork; /* open(loop, family) -> sockets that exchange in memory */ }
```
- [ ] **Step 1: Write the failing tests.** In-memory (`net` binary): send/receive with `from`; `receive` on an unbound socket is `Invalid`; a stop during `receive` throws; `close()` during `receive` returns `Cancelled`; a datagram that arrived before the stop is delivered, not dropped; an oversized datagram is `MessageTooLarge`. Loopback over `makeDefaultBackend()` (own binary, `LABELS loopback`): echo on both families; `connect` filters a third party's datagrams; `send` on an unbound socket binds an ephemeral port; **Windows:** an ICMP port-unreachable from a dead peer does not fail the next `receive`.
- [ ] **Step 2: Confirm it fails.** Expected: FAIL to compile.
- [ ] **Step 3: Implement.** POSIX: a non-blocking socket, `loop.waitReadable`/`waitWritable` then `recvfrom` with `MSG_TRUNC` detection (`recvmsg` + `MSG_TRUNC` flag on macOS/BSD) / `sendto`. Windows: overlapped `WSARecvFrom`/`WSASendTo` through `IocpOperation`, `WSAEMSGSIZE` → `MessageTooLarge`, `SIO_UDP_CONNRESET` off. Cancellation follows `async-and-net.md` ("the data wins").
- [ ] **Step 4: Confirm it passes.** Local `-L net`/`-L loopback` under `clang-debug`, `clang-asan-ubsan`, `clang-tsan`; Windows and macOS in CI. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net): an EventLoop-driven datagram socket`.

### Task 11: Standard streams for `wasi:cli`

**Files:** `src/core/net/{StandardStreams.hpp,StandardStreams.cpp,posix/StreamKindTable.cpp,windows/StreamKindTable.cpp,StandardStreams_test.cpp,CMakeLists.txt}`

**Interfaces:**
```cpp
enum class StreamKind : std::uint8_t { Pollable, Blocking };
[[nodiscard]] CORE_NET_API StreamKind classifyStreamHandle(platform::NativeHandle handle) noexcept;   // per-OS table: fstat type / GetFileType
class IInputStream { public: virtual ~IInputStream() = default;
    /// Empty bytes with InputEnd::Reached at end of input; clamped to maxReadChunk.
    [[nodiscard]] virtual async::Task<std::expected<StreamRead, NetError>> read(std::size_t maxBytes) = 0; };
class IOutputStream { public: virtual ~IOutputStream() = default;
    [[nodiscard]] virtual async::Task<std::expected<std::size_t, NetError>> write(std::vector<std::byte> bytes) = 0; };
struct StandardStreamHandles { platform::NativeHandle input; platform::NativeHandle output; platform::NativeHandle error; };
[[nodiscard]] CORE_NET_API StandardStreamHandles processStandardHandles() noexcept;   // platform::standardInput() …
struct StandardStreams { std::unique_ptr<IInputStream> input; std::unique_ptr<IOutputStream> output; std::unique_ptr<IOutputStream> error; };
[[nodiscard]] CORE_NET_API StandardStreams openStandardStreams(EventLoop& loop, async::IExecutor& blocking,
    StandardStreamHandles handles, std::size_t maxReadChunk = 64 * 1024);
```
(`enum class InputEnd : std::uint8_t { More, Reached }` and `struct StreamRead { std::vector<std::byte> bytes; InputEnd end = InputEnd::More; }` live in this header; `net` does not depend on `fs`.)
**Rules:** a `Pollable` input (POSIX pipe, tty, socket) waits with `loop.waitReadable` and then reads what is available; the inherited descriptor's `O_NONBLOCK` is never touched (it is shared with the parent). A `Blocking` input (regular file, Windows console or anonymous pipe) reads through `async::offload` under the `detail::ParkedCall` protocol: a stop resumes the caller with `OperationCancelled`, and bytes a worker read afterwards are kept and returned by the next `read`, so no input is lost; one worker read is outstanding per stream; on Windows a stop also calls `CancelSynchronousIo` on the worker thread the job recorded. Output always goes through `offload` in order (one outstanding write per stream). The stream assumes it is the process's only reader of its input.
- [ ] **Step 1: Write the failing tests.** Classification table (pipe → Pollable on POSIX and Blocking on Windows; regular file → Blocking; socketpair → Pollable on POSIX). A pipe input reads through the loop with `blocking.pending() == 0`; a regular-file input parks on the blocking executor; a stop during a parked blocking read throws and the next read returns the late bytes; three writes arrive in order; end of input is `Reached`.
- [ ] **Step 2: Confirm it fails.** Expected: FAIL to compile.
- [ ] **Step 3: Implement** as above.
- [ ] **Step 4: Confirm it passes.** `-L net` under `clang-debug` and `clang-tsan`; Windows in CI. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net): standard streams, pollable where the OS allows and offloaded otherwise`.

### Task 12: Per-connection TLS peer that fails closed, the session seam, failure classification and ALPN

**Files:** `src/core/net/{ITlsContext.hpp,ITlsSession.hpp,ISocket.hpp,Tls.hpp,Tls.cpp,testing/SocketDecorator.hpp,testing/StrictTlsPeer.cpp,TlsTestSupport.hpp,TlsPeer_test.cpp,CMakeLists.txt}` (`TlsPeer_test.cpp` joins the existing `net_tls` binary)

**Interfaces:**
```cpp
struct TlsPeer { std::string serverName; };   // SNI for DNS names + name/IP verification; empty = neither
// ITlsContext (non-pure). The default refuses a non-empty serverName with NetErrorCode::Unsupported
// and otherwise returns wrap(); it never discards a requested name.
[[nodiscard]] virtual std::expected<std::unique_ptr<ISocket>, NetError> wrapClient(std::unique_ptr<ISocket> inner, async::IExecutor& executor, TlsPeer peer);
// ISocket (non-pure, default nullptr; decorators forward):
[[nodiscard]] virtual ITlsSession const* tlsSession() const noexcept;
// ITlsSession.hpp (core::net, no OpenSSL):
enum class TlsFailureKind : std::uint8_t { Protocol, Certificate, AlertReceived };
struct TlsFailure { TlsFailureKind kind = TlsFailureKind::Protocol; std::optional<std::uint8_t> alert; std::string message; };
[[nodiscard]] virtual std::optional<TlsFailure> failure() const { return std::nullopt; }
[[nodiscard]] virtual std::string negotiatedProtocol() const { return {}; }   // ALPN, e.g. "http/1.1"
// Tls.hpp:
struct TlsClientOptions { TlsVersion minimumVersion = TlsVersion::Tls12; std::vector<std::string> alpn {}; };   // no "don't verify" mode
```
`tlsSessionOf(socket)` stays and becomes `socket.tlsSession()`. `TlsTestSupport.hpp` (test-only) holds `TlsLoopback` (a real loopback pair with a server from `makeTlsServerContext(certPem, keyPem, …)` that records the SNI it saw) and `ScriptedChainVerifier`.

- [ ] **Step 1: Write the failing tests.**
  - *"the default wrapClient refuses a server name"*: a minimal `ITlsContext` overriding only `wrap` returns `Unsupported` for `{ .serverName = "x" }` and wraps for `{}`.
  - Over `TlsLoopback` with `generateSelfSignedCertificate({ .commonName = "localhost", .subjectNames = { "localhost" } })`: the server sees SNI `localhost`; `negotiatedProtocol() == "http/1.1"` via `socket->tlsSession()`; `127.0.0.1` sends no SNI and verifies against an IP SAN; a wrong name fails the handshake with `failure()->kind == Certificate`; a server alert surfaces as `AlertReceived` with its id; a `SocketDecorator` forwards `tlsSession()`.
- [ ] **Step 2: Confirm it fails.** Build with `CORE_CPP_WITH_TLS`, `-L net`. Expected: FAIL to compile.
- [ ] **Step 3: Implement** in `Tls.cpp`, the only OpenSSL unit: `SSL_set_tlsext_host_name` for a non-IP name, `SSL_set1_host` or `X509_VERIFY_PARAM_set1_ip_asc`, keeping `X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS`; ALPN with `SSL_CTX_set_alpn_protos`/`SSL_CTX_set_alpn_select_cb`; failure: `SSL_get_verify_result != X509_V_OK` → `Certificate`, a received alert from the info callback → `AlertReceived`, else `Protocol`. The existing `makeTlsClientContext(caPem, expectedHostName, options)` is unchanged.
- [ ] **Step 4: Confirm it passes**, and `core-cpp.openssl-seam` (`ctest -L hygiene`). Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net)!: wrapClient fails closed, with SNI, ALPN, a session seam and failure classification`.

### Task 13: Trust: file stores, platform chain verifiers and the system client context

**Files:** `src/core/net/{TrustStore.hpp,TrustStore.cpp,posix/SystemTrust.cpp,darwin/SystemTrust.cpp,darwin/DarwinChainVerifier.cpp,windows/SystemTrust.cpp,windows/WindowsChainVerifier.cpp,Tls.cpp,TrustStore_test.cpp,CMakeLists.txt}`, `CHANGELOG.md` (system frameworks). `TrustStore_test.cpp` joins the `net_tls` binary.

**Interfaces:** Consumes `platform::FileSystem`, `core::Environment`, `async::offload`, Task 12. Produces:
```cpp
using DerCertificate = std::vector<std::byte>;
struct TrustAnchors { std::vector<DerCertificate> certificates; };
class ITrustStore { public: virtual ~ITrustStore() = default;
    [[nodiscard]] virtual async::Task<std::expected<TrustAnchors, std::string>> load() = 0; };   // offloaded where it reads files
[[nodiscard]] CORE_NET_TLS_API std::unique_ptr<ITrustStore> makePemTrustStore(std::string pem);
struct TrustBundleLocation { std::string_view path; std::string_view distribution; };
[[nodiscard]] CORE_NET_TLS_API std::span<TrustBundleLocation const> trustBundleLocations() noexcept;
/// SSL_CERT_FILE, then SSL_CERT_DIR, then the first existing table row. A named but missing file is an error, not a fallback.
[[nodiscard]] CORE_NET_TLS_API std::unique_ptr<ITrustStore> makeFileTrustStore(platform::FileSystem const& files,
    Environment const& environment, async::IExecutor& home, async::IExecutor& blocking);
/// Verifies a presented chain for a name after the handshake and before any application byte.
class IChainVerifier { public: virtual ~IChainVerifier() = default;
    [[nodiscard]] virtual async::Task<std::expected<void, TlsFailure>> verify(std::vector<DerCertificate> chain, std::string serverName) = 0; };
using TrustSource = std::variant<TrustAnchors, std::shared_ptr<IChainVerifier>>;
[[nodiscard]] CORE_NET_TLS_API std::expected<std::shared_ptr<ITlsContext>, std::string> makeTlsClientContext(TrustSource trust, TlsClientOptions options = {});
/// macOS/Windows: the platform verifier; elsewhere: makeFileTrustStore. One CMake-selected SystemTrust.cpp.
[[nodiscard]] CORE_NET_TLS_API async::Task<std::expected<std::shared_ptr<ITlsContext>, std::string>> makeSystemTlsClientContext(
    platform::FileSystem const* files, Environment const* environment, async::IExecutor* home, async::IExecutor* blocking, TlsClientOptions options);
```
**Fail-closed rule:** with an `IChainVerifier`, the TLS socket's state is one enum `{Handshaking, Verifying, Established, Failed}`; `read`, `write` and `handshakeIfNeeded` reach `Established` only after `verify` succeeded, and a refusal is `Failed` with `failure()->kind == Certificate`.

- [ ] **Step 1: Write the failing tests** (Review Focus 5), on every OS:
  - `makeFileTrustStore` over `platform::testing::InMemoryFileSystem { { "/etc/pki/tls/certs/ca-bundle.crt", ca + ca } }` and `core::testing::FakeEnvironment {}` loads 2 anchors; a second store over `FakeEnvironment { { { "SSL_CERT_FILE", "/custom.pem" } } }` fails (named and missing); `SSL_CERT_DIR` with two hashed files loads both.
  - *"a client context refuses a certificate issued for another name"*: `makeTlsClientContext(TrustAnchors from makePemTrustStore(material.certPem), {})` dials `TlsLoopback` with `localhost` (succeeds) and `other.test` (fails, `Certificate`).
  - A `ScriptedChainVerifier` that refuses: `write` fails, the server receives zero application bytes, `failure()->kind == Certificate`; one that accepts: the exchange completes; the verifier runs on the blocking executor (`pending() == 1` before it drains).
  - *"the system context verifies a public name"*: `makeSystemTlsClientContext` over the live environment yields a context; `SKIP` with the reason when the machine has no trust configuration. (Network-free: it checks construction and anchor/verifier presence only.)
- [ ] **Step 2: Confirm it fails.** `-L net`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.**
  - **File store (POSIX non-Apple and every OS for the portable factory):** `/etc/ssl/certs/ca-certificates.crt` (Debian/Ubuntu/Arch/Gentoo), `/etc/pki/tls/certs/ca-bundle.crt` (Fedora/RHEL), `/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem` (RHEL ≥ 7), `/etc/ssl/ca-bundle.pem` (openSUSE), `/etc/ssl/cert.pem` (Alpine, FreeBSD, OpenBSD). Files are read inside `offload`; PEM → DER in `Tls.cpp`. Anchors go into the context's `X509_STORE` with `SSL_VERIFY_PEER`.
  - **macOS verifier:** `SecCertificateCreateWithData` per DER, `SecPolicyCreateSSL(true, serverName)`, `SecTrustCreateWithCertificates`, `SecTrustEvaluateWithError`, inside `offload`. Link `-framework Security -framework CoreFoundation` PRIVATE under `if(APPLE)`.
  - **Windows verifier:** an in-memory store with the presented chain, `CertGetCertificateChain`, `CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL)` with `SSL_EXTRA_CERT_CHAIN_POLICY_PARA { AUTHTYPE_SERVER, serverName }`, inside `offload`. Link `crypt32` PRIVATE.
  - With a verifier, OpenSSL completes the handshake with its own chain check disabled and the socket stays non-established until `verify` answers; the chain comes from `SSL_get0_peer_certificates`/`SSL_get_peer_cert_chain`.
  - Source selection: `if(APPLE) darwin/… elseif(WIN32) windows/… else posix/…`, exactly one `SystemTrust.cpp`.
- [ ] **Step 4: Confirm it passes** locally; CI covers `appleclang-debug` and `cl-release-tls`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(net): trust stores, platform chain verifiers and system client contexts`.

### Task 14: `core::http`: messages, framing, head parser and chunked codec (pure)

**Files:** `cmake/CoreCppModules.cmake`, `cmake/CoreCppOptions.cmake`, `src/core/http/{CMakeLists.txt,Message.hpp,Message.cpp,Message_test.cpp,Framing.hpp,Framing.cpp,Framing_test.cpp,SmugglingCorpus.hpp}`

**Interfaces:** `option(CORE_CPP_WITH_HTTP … ON)`; `core_cpp_module(NAME http KIND STATIC DEPS base async net PLATFORMS native WHEN CORE_CPP_WITH_HTTP)`. Produces:
```cpp
namespace core::http {
enum class HttpVersion : std::uint8_t { Http10, Http11 };
enum class HttpErrorCode : std::uint8_t { DnsTimeout, DnsError, DestinationNotFound, DestinationUnavailable,
    DestinationIpProhibited, DestinationIpUnroutable, ConnectionRefused, ConnectionTerminated, ConnectionTimeout,
    ConnectionReadTimeout, ConnectionWriteTimeout, ConnectionLimitReached, TlsProtocolError, TlsCertificateError,
    TlsAlertReceived, RequestDenied, RequestLengthRequired, RequestBodySize, RequestMethodInvalid, RequestUriInvalid,
    RequestUriTooLong, RequestHeaderSectionSize, RequestHeaderSize, RequestTrailerSectionSize, RequestTrailerSize,
    ResponseIncomplete, ResponseHeaderSectionSize, ResponseHeaderSize, ResponseBodySize, ResponseTrailerSectionSize,
    ResponseTrailerSize, ResponseTransferCoding, ResponseContentCoding, ResponseTimeout, UpgradeFailed, ProtocolError,
    LoopDetected, ConfigurationError, InternalError, Last };
[[nodiscard]] CORE_HTTP_API std::string_view witName(HttpErrorCode code) noexcept;   // "DNS-timeout", … as in the pinned WIT
struct HttpError { HttpErrorCode code = HttpErrorCode::InternalError; std::optional<std::uint64_t> size;
    std::optional<std::string> fieldName; std::optional<std::uint16_t> dnsRcode; std::optional<std::string> coding;
    std::optional<net::TlsFailure> tls; std::string detail; };
template <typename T> using HttpResult = std::expected<T, HttpError>;
struct Field { std::string name; std::string value; };
class CORE_HTTP_API Fields { public:
    /// Refuses a name that is not a token and a value with CR, LF, NUL or edge whitespace.
    [[nodiscard]] HttpResult<void> append(std::string name, std::string value);
    [[nodiscard]] std::vector<std::string_view> get(std::string_view name) const;   // case-insensitive
    std::size_t erase(std::string_view name);
    [[nodiscard]] std::span<Field const> entries() const noexcept;
  private: std::vector<Field> _entries; };
class CORE_HTTP_API Method { public: [[nodiscard]] static HttpResult<Method> parse(std::string_view token); [[nodiscard]] std::string_view text() const noexcept; };
class CORE_HTTP_API RequestTarget { public: [[nodiscard]] static HttpResult<RequestTarget> parse(std::string_view target); /* origin-form, absolute-form, authority-form, "*" */ };
class CORE_HTTP_API ReasonPhrase { public: [[nodiscard]] static HttpResult<ReasonPhrase> parse(std::string_view text); };
struct RequestHead { Method method; RequestTarget target; HttpVersion version = HttpVersion::Http11; Fields fields; };
struct ResponseHead { std::uint16_t status = 200; ReasonPhrase reason; HttpVersion version = HttpVersion::Http11; Fields fields; };
struct HttpLimits { std::size_t maxHeadBytes = 64 * 1024; std::size_t maxFieldBytes = 16 * 1024;
    std::size_t maxTrailerBytes = 16 * 1024; std::size_t maxChunkLineBytes = 1024; std::size_t maxReadChunk = 64 * 1024;
    std::optional<std::uint64_t> maxBodyBytes; };
enum class MessageRole : std::uint8_t { Request, Response };
enum class BodyFraming : std::uint8_t { None, Length, Chunked, UntilClose };
enum class Persistence : std::uint8_t { KeepAlive, Close };
struct Framing { BodyFraming kind = BodyFraming::None; std::uint64_t length = 0; Persistence persistence = Persistence::KeepAlive; };
[[nodiscard]] CORE_HTTP_API HttpResult<Framing> requestFraming(HttpVersion version, Fields const& fields);
[[nodiscard]] CORE_HTTP_API HttpResult<Framing> responseFraming(std::string_view requestMethod, HttpVersion version, std::uint16_t status, Fields const& fields);
[[nodiscard]] CORE_HTTP_API bool isFramingField(std::string_view name) noexcept;   // the D7 set; a bool because the name asks
enum class Progress : std::uint8_t { NeedMore, Complete };
struct FeedResult { Progress progress; std::size_t consumed; };
class CORE_HTTP_API HeadParser { public: HeadParser(MessageRole role, HttpLimits limits);
    [[nodiscard]] HttpResult<FeedResult> feed(std::string_view bytes);
    [[nodiscard]] RequestHead takeRequest(); [[nodiscard]] ResponseHead takeResponse(); };
struct ChunkStep { std::size_t consumed; std::string_view data; Progress progress; };   // Complete after the trailers
class CORE_HTTP_API ChunkedDecoder { public: ChunkedDecoder(MessageRole role, HttpLimits limits);
    [[nodiscard]] HttpResult<ChunkStep> feed(std::string_view bytes); [[nodiscard]] Fields takeTrailers(); };
[[nodiscard]] CORE_HTTP_API std::string chunkHeader(std::size_t size);       // "1a\r\n"
[[nodiscard]] CORE_HTTP_API std::string lastChunk(Fields const& trailers);   // "0\r\n" trailers "\r\n"
}
```
`SmugglingCorpus.hpp` (test-only) is a `constexpr` table of `{ name, wire, expected HttpErrorCode, expected status }`, consumed here and by Task 18.

- [ ] **Step 1: Write the failing tests** (Review Focus 4).
  - The corpus, through `HeadParser` + `requestFraming`, every row: TE with CL; two different CLs; CL with a sign, whitespace inside, or overflow; an identical duplicate CL (accepted as one value); `chunked, chunked`; `chunked, gzip` on a request; HTTP/1.0 with TE (refused, `Close`); whitespace before the colon; two `Host` fields; a missing `Host` on 1.1; obs-fold; a bare LF line ending; a bare CR; a NUL in a value; a chunk size with more than 16 hex digits; an oversized head (`RequestHeaderSectionSize`).
  - The framing table: HEAD, 1xx, 204, 304 have no body; a bare 1.1 response reads until close; a response with TE and CL frames as chunked with `Persistence::Close`; HTTP/1.0 without `Connection: keep-alive` is `Close`; `chunked, gzip` last-coding on a response is `UntilClose`.
  - The chunked decoder survives one-byte feeds and yields trailers; a response-role decoder reports `ResponseTrailerSectionSize`, a request-role one `RequestTrailerSectionSize`.
  - Outbound validation: `Fields::append("X", "a\r\nb")`, `Method::parse("GE T")`, `RequestTarget::parse("/a b")`, `ReasonPhrase::parse("OK\r\n")` all fail.
  - `witName` covers every code below `Last`, and the list equals the pinned WIT's `error-code` cases (a literal copied from Task 0's table).
- [ ] **Step 2: Confirm it fails.** `-L http`. Expected: FAIL; the module does not exist.
- [ ] **Step 3: Implement.** Framing is one `constexpr` row table (`role`, `version`, `method class`, `status class`, `TE`, `CL`) → `Framing` or an error, per RFC 9112 §6.3. The chunked decoder's transitions are a `constexpr` table indexed by (state, character class), states `Size, Extension, SizeLf, Data, DataCr, DataLf, TrailerLine, TrailerLf, Done`. The head parser is incremental and bounded.
- [ ] **Step 4: Confirm it passes.** Expected: PASS.
- [ ] **Step 5: Commit.** `feat(http): message types, framing table, head parser and chunked codec`.

### Task 15: `Connection` and streamed bodies with trailers

**Files:** `src/core/http/{Body.hpp,Body.cpp,Connection.hpp,Connection.cpp,Connection_test.cpp,HttpTestSupport.hpp}`

**Interfaces:** Consumes Task 14, `net::ISocket`, `net::withTimeout`. Produces:
```cpp
enum class BodyEnd : std::uint8_t { More, Reached };
enum class TrailerIntent : std::uint8_t { None, Possible };
struct BodyChunk { std::vector<std::byte> bytes; BodyEnd end = BodyEnd::More; };
class IBodyReader { public: virtual ~IBodyReader() = default;
    [[nodiscard]] virtual async::Task<HttpResult<BodyChunk>> read(std::size_t maxBytes) = 0;   // clamped to maxReadChunk
    [[nodiscard]] virtual async::Task<HttpResult<Fields>> trailers() = 0; };                  // after BodyEnd::Reached
class IBodySource { public: virtual ~IBodySource() = default;
    [[nodiscard]] virtual std::optional<std::uint64_t> knownLength() const noexcept = 0;
    [[nodiscard]] virtual TrailerIntent trailerIntent() const noexcept = 0;
    [[nodiscard]] virtual async::Task<HttpResult<BodyChunk>> next() = 0;
    [[nodiscard]] virtual async::Task<HttpResult<Fields>> trailers() = 0; };
class CORE_HTTP_API BufferBodySource final: public IBodySource { public: explicit BufferBodySource(std::string bytes, Fields trailers = {}); };
enum class Reuse : std::uint8_t { Yes, No };
struct WireTimeouts { std::chrono::milliseconds firstByte { 0 }; std::chrono::milliseconds betweenBytes { 0 }; };
class CORE_HTTP_API Connection { public:
    /// @param role What this end READS: Response on a client, Request on a server; selects the error codes.
    Connection(net::EventLoop& loop, std::unique_ptr<net::ISocket> socket, MessageRole role, HttpLimits limits, WireTimeouts timeouts);
    [[nodiscard]] async::Task<HttpResult<RequestHead>> readRequestHead();
    [[nodiscard]] async::Task<HttpResult<ResponseHead>> readResponseHead();
    [[nodiscard]] std::unique_ptr<IBodyReader> bodyReader(Framing framing);      // shares the connection state; one at a time
    [[nodiscard]] bool hasLiveBodyReader() const noexcept;
    /// Adds the framing fields itself; a caller-supplied framing field is refused (ProtocolError).
    [[nodiscard]] async::Task<HttpResult<void>> writeRequestHead(RequestHead head, Framing framing);
    [[nodiscard]] async::Task<HttpResult<void>> writeResponseHead(ResponseHead head, Framing framing);
    /// A body longer or shorter than a Length framing is RequestBodySize/ResponseBodySize and Reuse::No.
    [[nodiscard]] async::Task<HttpResult<void>> writeBody(IBodySource* source, Framing framing);
    [[nodiscard]] Reuse reusable() const noexcept;   // No after UntilClose, Persistence::Close, an error, or an unread body
    [[nodiscard]] net::ISocket& socket() noexcept;
    void close() noexcept; };
[[nodiscard]] CORE_HTTP_API Framing framingFor(IBodySource const* source);   // known length, no trailers -> Length; else Chunked
```
- [ ] **Step 1: Write the failing tests** over `InMemorySocketPair::create(16)` and `TestLoop`, with `HttpTestSupport.hpp`'s `writeAndClose` and `textOf`: a 1000-byte chunked body with trailers streams across, the reader `Reuse::Yes`; a peer closing mid-body is `ResponseIncomplete` in the response role and `ProtocolError` in the request role, both `Reuse::No`; `read(1 << 30)` returns at most `maxReadChunk`; `writeRequestHead` with a caller `Content-Length` field is refused; a `BufferBodySource` of 6 bytes under `Length 5` fails `RequestBodySize` and writes no surplus byte; a silent peer times out `ConnectionReadTimeout` on the `ManualClock`.
- [ ] **Step 2: Confirm it fails.** Expected: FAIL to compile.
- [ ] **Step 3: Implement.** One read buffer per connection. Heads are one `writeVectored`. `firstByte`/`betweenBytes` deadlines use `net::withTimeout` and map to `ResponseTimeout`/`ConnectionReadTimeout`. Socket errors map through a `NetErrorCode → HttpErrorCode` row table (`ConnReset→ConnectionTerminated`, `Timeout→ConnectionReadTimeout`, …).
- [ ] **Step 4: Confirm it passes.** Expected: PASS.
- [ ] **Step 5: Commit.** `feat(http): role-aware connection with streamed bodies and trailers`.

### Task 16: `HttpClient`: dial, TLS, send and error mapping

**Files:** `src/core/http/{HttpClient.hpp,HttpClient.cpp,HttpClient_test.cpp,testing/ScriptedConnector.hpp,HttpTestSupport.hpp}`

**Interfaces:** Consumes `net::IConnector`, `ITlsContext::wrapClient`, `ISocket::tlsSession()`, `EventLoop::clock()`, Task 15. Produces:
```cpp
enum class Scheme : std::uint8_t { Http, Https };
struct Origin { Scheme scheme = Scheme::Http; std::string host; std::uint16_t port = 80; auto operator<=>(Origin const&) const = default; };
struct HttpTimeouts { std::chrono::milliseconds connect { 0 }; std::chrono::milliseconds firstByte { 0 }; std::chrono::milliseconds betweenBytes { 0 }; };
struct HttpClientOptions { std::size_t maxIdlePerOrigin = 4; std::size_t maxConnectionsPerOrigin = 16;
    std::chrono::milliseconds idleTimeout { 30'000 }; HttpLimits limits {}; HttpTimeouts timeouts {}; };
struct OutgoingRequest { Origin origin; RequestHead head; std::unique_ptr<IBodySource> body; std::optional<HttpTimeouts> timeouts; };
struct IncomingResponse { ResponseHead head; std::unique_ptr<IBodyReader> body; };
class CORE_HTTP_API HttpClient { public:
    HttpClient(net::EventLoop& loop, net::IConnector& connector, net::ITlsContext* tls, HttpClientOptions options = {});
    [[nodiscard]] async::Task<HttpResult<IncomingResponse>> send(OutgoingRequest request);
    [[nodiscard]] std::size_t idleConnections() const noexcept; };
namespace testing { class CORE_HTTP_API ScriptedConnector final: public net::IConnector {
    /* hands the server end of an InMemorySocketPair to acceptNext(); refuseNext(); connects() */ }; }
```
`HttpTestSupport.hpp` (test-only): `ScriptedServer`, `get(url)`, `readAll`, `startSend`, `writeAndClose`, `textOf`.

- [ ] **Step 1: Write the failing tests.**
  - A refused dial is `ConnectionRefused`; a silent server is `ResponseTimeout` after `clock.advance` past `firstByte`; `NameNotFound` from the connector is `DnsError`.
  - `Https` with `tls == nullptr` is `ConfigurationError`; **`Https` over a context that does not override `wrapClient` is `ConfigurationError`** (C3); a handshake failure is `TlsCertificateError` with the `TlsFailure` attached, reported from `handshakeIfNeeded()` right after `wrapClient`, never as a write error.
  - 1xx responses are skipped until the final status; the client writes `Host` from the origin; a request carrying its own `Transfer-Encoding` is refused before dialling.
- [ ] **Step 2: Confirm it fails.** `-L http`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.** Dial: `connector.connect(host, port, { .connectTimeout })`, then for `Https` `tls->wrapClient(…, { .serverName = host })` (`Unsupported` → `ConfigurationError`) and `handshakeIfNeeded()`. Write the head, then the body (`framingFor`) concurrently with reading the response head via `async::whenAll`. Errors map through a row table (`NameNotFound`/`ResolverTemporaryFailure→DnsError`, `ConnRefused→ConnectionRefused`, `HostUnreach→DestinationUnavailable`, `Timeout→ConnectionTimeout` during dial), and `socket.tlsSession()->failure()` maps to `Tls*`.
- [ ] **Step 4: Confirm it passes.** `clang-debug`, `clang-asan-ubsan`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(http): coroutine HTTP/1.1 client with TLS and classified errors`.

### Task 17: `HttpClient`'s keep-alive pool, connection cap and retry rule

**Files:** `src/core/http/{HttpClient.cpp,HttpClient_test.cpp}`

**Interfaces:** No new public API. The pool is a `std::shared_ptr<detail::Pool>` (`std::map<Origin, …>` of idle connections with deadlines from `loop.clock()`, and a live count per origin). The response body reader is a decorator holding a `std::weak_ptr<detail::Pool>`: at `Reached` with `Reuse::Yes` it re-pools; otherwise, or if the pool is gone, it closes.

- [ ] **Step 1: Write the failing tests.**
  - A fully read response returns its connection and the next request reuses it (`connects() == 1`, both request lines seen).
  - An abandoned body closes instead of pooling (`idleConnections() == 0`).
  - An idle connection expires on the injected clock (`connects() == 2`).
  - The `maxConnectionsPerOrigin + 1`-th concurrent request is `ConnectionLimitReached`.
  - The client destroyed while a response body is still being read: the read completes, nothing is re-pooled, no use-after-free (ASan).
  - Retry: a reused connection that fails before any response byte is retried once on a fresh one for a bodiless `GET`, and **not** retried for a `PUT` with a body (the body is not replayable).
- [ ] **Step 2: Confirm it fails.** Expected: FAIL.
- [ ] **Step 3: Implement** as above. The retry applies only when the method is idempotent **and** the request has no body (`body == nullptr` or `knownLength() == 0`).
- [ ] **Step 4: Confirm it passes.** `clang-debug`, `clang-asan-ubsan`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(http): keep-alive pool with a per-origin cap and a safe retry rule`.

### Task 18: `serveHttp`, the keep-alive HTTP/1.1 server

**Files:** `src/core/http/{HttpServer.hpp,HttpServer.cpp,HttpServer_test.cpp,HttpServerLoopback_test.cpp,HttpTestSupport.hpp,CMakeLists.txt}`

**Interfaces:** Consumes `net::IListener`, `net::AcceptLoopReporting`, `net::AcceptErrorPolicy` (as `net::serve` uses them), `net::closeLingering(…, LingerBounds)`, Task 15. Produces:
```cpp
struct IncomingRequest { RequestHead head; std::unique_ptr<IBodyReader> body; std::optional<net::ResolvedEndpoint> peer; };
struct OutgoingResponse { ResponseHead head; std::unique_ptr<IBodySource> body; };
class IHttpHandler { public: virtual ~IHttpHandler() = default;
    [[nodiscard]] virtual async::Task<HttpResult<OutgoingResponse>> handle(IncomingRequest request) = 0; };
struct HttpServerOptions { HttpLimits limits {}; std::chrono::milliseconds headTimeout { 10'000 };
    std::chrono::milliseconds idleTimeout { 5'000 }; std::chrono::milliseconds bodyBetweenBytes { 10'000 };
    std::chrono::milliseconds bodyTotal { 60'000 }; std::size_t maxRequestsPerConnection = 1000;
    std::uint64_t maxDrainBytes = 64 * 1024; net::LingerBounds linger {}; net::AcceptLoopReporting reporting {}; };
[[nodiscard]] CORE_HTTP_API async::Task<void> serveHttp(net::EventLoop* loop, net::IListener* listener, IHttpHandler* handler, HttpServerOptions options = {});
[[nodiscard]] CORE_HTTP_API async::Task<void> serveHttpConnection(net::EventLoop* loop, std::unique_ptr<net::ISocket> socket, IHttpHandler* handler, HttpServerOptions options);
struct ErrorStatusRow { HttpErrorCode code; std::uint16_t status; };
[[nodiscard]] CORE_HTTP_API std::span<ErrorStatusRow const> errorStatusTable() noexcept;  // 400, 408, 411, 413, 414, 431, 501, 500
```
`HttpTestSupport.hpp` gains `exchange`, `exchangeStalled`, `EchoHandler`, `IgnoringHandler`.

- [ ] **Step 1: Write the failing tests** over `InMemoryListener` and `TestLoop`:
  - Two requests on one connection, a chunked upload with trailers, a chunked reply; the second carries `Connection: close` and the wire ends after it.
  - Every `SmugglingCorpus.hpp` row answers its expected status, closes, and never calls the handler.
  - An unread request body within `maxDrainBytes` keeps the connection; beyond it closes with `connection: close`. **The drain starts only once the handler's request reader is destroyed**: a handler that streams the request body into its response (an `EchoHandler` reading lazily) is never raced by the drain; if the response completes while the reader is alive, the connection closes.
  - A stalled head is 408 after `headTimeout`; a body that trickles one byte per `bodyBetweenBytes + 1` is closed (slowloris), as is one exceeding `bodyTotal`.
  - `Expect: 100-continue` is answered when the handler first reads the body.
  - A handler error or exception is 500 and a close.
  - `HttpServerLoopback_test.cpp`, its own binary with `LABELS loopback`: one real request/response over `makeDefaultBackend()` and `HttpClient`.
- [ ] **Step 2: Confirm it fails.** `-L http`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.** The accept loop follows `net::serve` (each connection `loop->spawn`ed; only a closed listener ends it). Per connection: head (`headTimeout`, then `idleTimeout` between requests) → framing → handler → response framing (`framingFor`; `Connection: close` at `maxRequestsPerConnection` or `Persistence::Close`) → wait until `!hasLiveBodyReader()` → drain up to `maxDrainBytes` or close → repeat while `Reuse::Yes`. Closes go through `net::closeLingering`.
- [ ] **Step 4: Confirm it passes.** `clang-debug`, `clang-asan-ubsan`, `clang-tsan`, and `-L loopback`. Expected: PASS.
- [ ] **Step 5: Commit.** `feat(http): keep-alive HTTP/1.1 server with chunked bodies and trailers`.

### Task 18a: Owner-only creation, access scope, constant-time comparison, secure zeroing and `cacheHome` (for Isoline P8)

Folded in from Isoline P8's former Task 0 (P8 review I13), with P8 review I6 (access scope per OS) and I8 (constant time) applied. Isoline P8's cache and key custody consume it after Task 21's re-vendor; nothing in P14 depends on it.

**Files:** Modify `src/core/fs/Descriptor.hpp` (`OpenFlags::OwnerOnly`, `CreationAccess`, `createDirectoryAt(path, CreationAccess)`, `DescriptorStat::access`), `src/core/fs/testing/InMemoryDescriptorFileSystem.hpp/.cpp` (models owner and access), `posix/PosixDescriptor.cpp` (creation modes; access from `fstat`), `windows/WindowsDescriptor.cpp` (`attributesRequest` adds `READ_CONTROL`; security descriptor on `NtCreateFile`), every existing `createDirectoryAt` caller and test (pass `CreationAccess::Default`), `DescriptorContract_test.cpp`, `src/core/platform/UserPaths.hpp`, `UserPaths_test.cpp`, `src/core/CMakeLists.txt` (base sources). Create `src/core/fs/AccessScope.hpp/.cpp/_test.cpp` (the pure classifier), `posix/AccessFacts.cpp`, `bsd/AccessFacts.cpp`, `darwin/AccessFacts.cpp`, `windows/AccessFacts.cpp` (one CMake-selected reader each), `src/core/ConstantTime.hpp`, `ConstantTime.cpp`, `ValueBarrierGnu.cpp` / `ValueBarrierMsvc.cpp` (selected by `CMAKE_CXX_COMPILER_FRONTEND_VARIANT`), `ConstantTime_test.cpp`.

**Interfaces:** Produces (new in v0.24.0, so no consumer breaks; `createDirectoryAt` gains its parameter before release):
```cpp
namespace core::fs {
// OpenFlags gains:  OwnerOnly = 0b1'0000   ///< With Create: the new file is owner-only (POSIX 0600; Windows: owner TokenUser, protected DACL granting only TokenUser).
enum class CreationAccess : std::uint8_t { Default, OwnerOnly };   ///< OwnerOnly: POSIX 0700; Windows as for files.
/// Who may reach an object, read from its open handle. Shared is zero so a default value fails closed.
enum class AccessScope : std::uint8_t { Shared, OwnerOnly, ForeignOwner };
// DescriptorStat gains: std::optional<AccessScope> access;   ///< nullopt where the file system cannot tell.
// IDescriptor: createDirectoryAt(std::string path, CreationAccess access)
/// OS-neutral facts a per-OS reader extracts; classifyAccess is pure and table-tested on every OS.
struct AccessEntry { enum class Kind : std::uint8_t { Allow, Deny, Unknown } kind; enum class Principal : std::uint8_t { Owner, System, Administrators, Other } principal;
                     enum class Rights : std::uint8_t { None, ReadOrWrite } rights; };
struct AccessFacts { enum class Owner : std::uint8_t { CurrentUser, Other } owner; std::uint32_t posixMode;
                     enum class AclState : std::uint8_t { Absent, Trivial, Present, Null } acl; std::vector<AccessEntry> entries; };
[[nodiscard]] CORE_FS_API AccessScope classifyAccess(AccessFacts const& facts) noexcept;
}
namespace core {
/// Compares every byte without an early exit (out of line, value barrier); false on a length difference. A bool: the name asks the question.
[[nodiscard]] CORE_BASE_API bool constantTimeEquals(std::span<std::byte const> lhs, std::span<std::byte const> rhs) noexcept;
/// Overwrites @p bytes with zeros; the store survives optimization (volatile writes + value barrier, out of line).
CORE_BASE_API void secureZero(std::span<std::byte> bytes) noexcept;
}
namespace core::platform {
/// $XDG_CACHE_HOME, then %LOCALAPPDATA%, then the OS row: ~/.cache (Linux, FreeBSD), ~/Library/Caches (macOS).
[[nodiscard]] inline auto cacheHome(core::Environment const& environment = core::LiveEnvironment {}) -> std::optional<std::filesystem::path>;
}
```
**Access scope per OS** (the readers are CMake-selected; the decision is `classifyAccess`, one table, the same on every OS):

| OS | read from the open handle | `OwnerOnly` | `ForeignOwner` | `Shared` | `nullopt` |
|---|---|---|---|---|---|
| Linux | `fstat` | owner is the effective uid and `mode & 077 == 0` (POSIX ACL named entries are bounded by the group bits' mask, so this covers them) | owner is another uid | any group/other bit | never |
| FreeBSD | `fstat`, `fpathconf(_PC_ACL_NFS4)`, `acl_get_fd_np(ACL_TYPE_NFS4)`, `acl_is_trivial_np` | as Linux and the NFSv4 ACL absent or trivial | owner is another uid | mode bits, or a non-trivial NFSv4 ACL | the ACL cannot be read |
| macOS | `fstat`, `acl_get_fd_np(ACL_TYPE_EXTENDED)` | as Linux and no extended ACL entry (`ENOENT`) | owner is another uid | mode bits, or any extended ACL entry (fail closed) | the ACL read fails otherwise |
| Windows | `GetSecurityInfo(OWNER | DACL)` on a handle opened with `READ_CONTROL`; the process token's `TokenUser` | owner is `TokenUser`, and every ALLOW entry (explicit or inherited) names `TokenUser`, LocalSystem or BUILTIN\Administrators | owner is not `TokenUser` | a NULL DACL; an ALLOW entry granting any right to another SID (Everyone, Users, Authenticated Users, any group); an entry of unknown type | `GetSecurityInfo` fails |

DENY entries never widen access and are ignored. **Windows creation** passes `OBJECT_ATTRIBUTES::SecurityDescriptor` to `NtCreateFile` (not `SECURITY_ATTRIBUTES`): owner set explicitly to `TokenUser` — so a file an elevated process creates is owned by the user, not BUILTIN\Administrators, and stays usable unelevated — and a protected DACL (`SE_DACL_PROTECTED`, nothing inherited) with one ALLOW entry for `TokenUser`. POSIX creation passes `0600`/`0700` to `openat`/`mkdirat` (the umask can only remove bits); `Default` keeps `0666`/`0777`. `constantTimeEquals` in `net` keeps `CRYPTO_memcmp` (`Tls.cpp` is not touched): the network-facing token check Contour uses (`NativeSession.cpp`, `AskpassBroker.cpp`) keeps its guarantee.

- [ ] **Step 1: Write the failing tests.**
```cpp
// AccessScope_test.cpp (every OS: pure)
"classifyAccess follows the table"   // GENERATE rows: owner-only POSIX 0600 → OwnerOnly; 0640 → Shared; other owner → ForeignOwner; NULL DACL → Shared;
                                     // Everyone ALLOW (explicit, then inherited) → Shared; SYSTEM + Administrators + owner ALLOW → OwnerOnly; DENY Everyone → OwnerOnly;
                                     // unknown entry kind → Shared; macOS extended ACL present → Shared; FreeBSD non-trivial NFSv4 → Shared
// DescriptorContract_test.cpp (both FixtureKinds unless stated)
"an OwnerOnly file is owner-only"            // openAt(Create|Exclusive|OwnerOnly) → stat() of that handle → access == OwnerOnly; POSIX: (st_mode & 0777) == 0600
"a Default file under umask 022 is shared"   // POSIX native only → Shared
"an OwnerOnly directory is owner-only"       // createDirectoryAt("d", CreationAccess::OwnerOnly) → opened d's stat()->access == OwnerOnly; POSIX 0700
"access is read on the open handle"          // open an owner-only file, rename a 0644 file over its name → the handle's stat() still OwnerOnly
"stat opens can read the security descriptor" // Windows: statAt and stat() report access, never nullopt, on NTFS (READ_CONTROL)
"a foreign owner is ForeignOwner"            // in-memory model; POSIX native SKIP unless euid 0 (chown to nobody); Windows native CI: owner set to Administrators
"an OwnerOnly file created elevated is owned by the token user" // [windows-native] elevated runner → owner == TokenUser, access OwnerOnly
"renameAt replaces an existing file atomically" // a, b exist; renameAt("a", root, "b") → b holds a's bytes, a gone; a reader holding b's old handle still reads old bytes
                                                // (Windows: holds where FileRenameInformationEx with POSIX semantics is supported — NTFS; native CI, wine maps renames to POSIX)
// ConstantTime_test.cpp
"constantTimeEquals compares every byte and the length" // equal, last byte differs, first byte differs, different lengths, both empty
"secureZero clears every byte"                          // a 64-byte buffer of 0xA5 → all zero; an empty span → no effect
// UserPaths_test.cpp
"cacheHome follows XDG_CACHE_HOME, LOCALAPPDATA, then the OS row" // core::testing::FakeEnvironment rows per OS (CMake-selected test data)
```
- [ ] **Step 2: Confirm it fails.** `-L fs`, `-L base`, `-L platform`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.** The readers fill `AccessFacts` from the handle; `classifyAccess` decides. On Windows the creation security descriptor is built from the process token (`GetTokenInformation(TokenUser)`), read once per file system instance. `ConstantTime.cpp` accumulates XOR differences and passes the accumulator through the value barrier (`asm volatile("" : "+r"(value))` in `ValueBarrierGnu.cpp`; a `volatile` accumulator in `ValueBarrierMsvc.cpp`), neither `constexpr` nor inline; `secureZero` writes through a `volatile std::byte*` and ends with the barrier.
- [ ] **Step 4: Confirm it passes.** `clang-debug` (`-L fs`, `-L base`, `-L platform`, `-L hygiene`), `clang-asan-ubsan`, `clang-debug-shared` (a missing `CORE_FS_API`/`CORE_BASE_API` fails to link only here), pinned clang-tidy; Windows rows cross-built with clang-cl (`/opt/msvc`) and run under wine, then the `[windows-native]` rows, elevated creation, foreign owner and rename-under-a-reader in Windows CI (`cl-debug`); macOS and FreeBSD rows in CI. Mutations: create without the mode → the owner-only cases fail; drop `READ_CONTROL` → "stat opens can read the security descriptor" fails; treat a NULL DACL as owner-only or skip inherited entries → their classifier rows fail; let the default owner stand on Windows → the elevated row fails; an early exit in `constantTimeEquals` is not observable by a unit test, so it is a review item: confirm with `objdump -d` of `gcc-release` and `clang-release` that the compare loop has no data-dependent branch, and record it in the PR.
- [ ] **Step 5: Commit.** `feat(fs): owner-only creation and an access scope read on the handle`, `feat(base): constant-time byte comparison and secure zeroing`, `feat(platform): cacheHome`.

### Task 18b: Containment on opened handles and the rooted-link-target rule (for Isoline P14a)

Added 2026-11-26 from the P14 plan review (C1). Isoline P14a's `run` must refuse a directory grant that is, contains or lies beneath its key directory, deciding on the opened handles. Beneath resolution refuses `..` above a root by design, so no consumer can reach a descriptor's real ancestors through `IDescriptor`; comparing the lexical ancestors of two path strings is path logic, and it is wrong when a component of the key path is a symlink (`~/.config → /data/dotfiles/.config`, then `--dir /data/dotfiles`). WIT 0.3.2's `readlink-at` must also answer `not-permitted` for an absolute or rooted target, and what "rooted" means is a per-OS name rule, which belongs beside `PathPolicy`. Both ship in v0.24.0, so P14a needs no core-cpp release of its own.

**Files:** Modify `src/core/fs/Descriptor.hpp` (`Relation`, `IDescriptorFileSystem::relation`), `src/core/fs/PathPolicy.hpp/.cpp` (`isRootedLinkTarget`; `detail::spliceSymlink` calls it, so the rule has one definition), `src/core/fs/NativeFileSystem.hpp` (`maxAncestorDepth`), `src/core/fs/testing/InMemoryDescriptorFileSystem.hpp/.cpp` (parent links; an `IdentityModel { Stable, Unavailable }` constructor row), `DescriptorContract_test.cpp`, `PathPolicy_test.cpp`. Create `posix/Ancestry.cpp`, `windows/Ancestry.cpp` (one CMake-selected walker each), `windows/StableFileIdRows.cpp`, `Relation_test.cpp` (native, per OS).

**Interfaces:** Produces (new in v0.24.0, so no consumer breaks):
```cpp
namespace core::fs {
/// How two opened directories relate in the real directory tree. Same is zero, so a zero-initialized value refuses in a guard.
enum class Relation : std::uint8_t { Same, FirstContainsSecond, SecondContainsFirst, Unrelated };
// IDescriptorFileSystem gains:
/// Decides containment on the opened handles by walking each one's real parents to the root, never by path text.
/// @return NotDirectory when either is not a directory; CrossDevice for a foreign descriptor (D11);
///         Unsupported when the file system cannot give stable identities (fail closed); Loop past maxAncestorDepth.
// [[nodiscard]] virtual async::Task<FsResult<Relation>> relation(IDescriptor const& first, IDescriptor const& second) = 0;
/// Whether a symbolic link's @p target names a root: a leading separator of policy.targetSeparators, or a first
/// component holding one of policy.volumeSeparators (`C:`, `C:x`). A bool: the name asks the question.
[[nodiscard]] CORE_FS_API bool isRootedLinkTarget(std::string_view target, PathPolicy const& policy) noexcept;
// NativeFileSystemOptions gains: std::size_t maxAncestorDepth = 4'096;   ///< Parents one relation() walks before Loop.
}
```
- **POSIX walker** (one `offload` job per call): `fstat` each handle; from each, `openat(current, "..", O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW)` (`O_PATH` where defined, so execute-only directories still walk) until `..` has the identity of the directory itself (the root of the process's view), recording `(st_dev, st_ino)`; every step closes the previous handle. Mount boundaries are crossed upward by the kernel's own `..`, bind mounts included. `Same` when the identities match; `FirstContainsSecond` when the first's identity is in the second's chain; the mirror case; otherwise `Unrelated`. An `openat` failure (`EACCES` on a parent the user cannot search) is that error — the caller fails closed.
- **Windows walker:** `NtCreateFile` has no relative `..`, so the walk is by name and the decision by identity: `GetFinalPathNameByHandleW(FILE_NAME_NORMALIZED | VOLUME_NAME_GUID)` of each handle, then each ancestor prefix opened with `FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT` and `FILE_READ_ATTRIBUTES`, its `FILE_ID_INFO` (volume serial + 128-bit id) read and compared. The handles' own `FILE_ID_INFO` decide `Same`; a prefix renamed during the walk can only make an ancestor's identity differ from the real one, so the answer is checked again after the walk (the final paths re-read and compared) and a change is `Busy`, never a guess. Identities count only on volumes in `StableFileIdRows` (file-system names from `GetVolumeInformationByHandleW`: `NTFS`, `ReFS`); FAT, exFAT, SMB without persistent ids, and every name not in the table are `Unsupported`; a zero id is `Unsupported`.
- **In-memory model:** parent links of its node map; `IdentityModel::Unavailable` answers `Unsupported`, so consumers test their fail-closed path on every OS.
- **`isRootedLinkTarget`** rows (pure, both policies on every OS): POSIX policy — `/etc` rooted; `\x`, `C:x`, `a/b`, `../x`, `""` not. Windows policy — `\x`, `/x`, `C:`, `C:x`, `C:\x`, `\\server\share`, `\\?\C:\` rooted; `a\b`, `..\x`, `""` not. Relative targets that climb out stay the resolver's business (`NotPermitted` at resolution).

- [ ] **Step 1: Write the failing tests.**
```cpp
// DescriptorContract_test.cpp (both FixtureKinds)
"relation decides on real parents"            // GENERATE rows over a tree root/a/b, root/c: (a, a) Same; (a, a/b) FirstContainsSecond; (a/b, a) SecondContainsFirst;
                                              // (a/b, c) Unrelated; (root, a/b) FirstContainsSecond; a regular file as either → NotDirectory
"relation sees through a symlinked component" // root/dotfiles/config/isoline; root/home/config → ../dotfiles/config (symlink); open root/home/config/isoline with Follow,
                                              // open root/dotfiles → FirstContainsSecond (the key-path bypass of P14 review C1)
"relation follows a rename after open"        // open a, open a/b; rename a/b to c/b → (a, b) Unrelated, (c, b) FirstContainsSecond: the object's parents, never the opening path
"relation fails closed without identities"    // in-memory IdentityModel::Unavailable → Unsupported
"relation refuses foreign descriptors"        // a descriptor of another instance → CrossDevice
"relation is bounded"                         // maxAncestorDepth 8, a chain 9 deep → Loop; no allocation beyond the depth (counting allocator)
// Relation_test.cpp (native, per OS)
"relation crosses a mount upward"             // Linux CI (unshare -m where permitted, else SKIP with the reason): a bind mount of root/a at root/m → (root, m) FirstContainsSecond
"relation under a swap between check and use" // [threading] thread B renames root/a ↔ root/c in a loop (RENAME_EXCHANGE / RENAME_SWAP / two steps); relation(root, opened a) never answers Unrelated
                                              // and never names a directory that was not an ancestor of the opened handle at some instant; Windows: Busy is allowed, a wrong answer is not
"relation on FAT is Unsupported"              // [windows-native] a FAT-formatted VHD on the CI runner → Unsupported
// PathPolicy_test.cpp
"isRootedLinkTarget follows the table"        // the rows above, both policies, every OS
```
- [ ] **Step 2: Confirm it fails.** `-L fs`. Expected: FAIL to compile.
- [ ] **Step 3: Implement.** `relation` is a pure virtual on `IDescriptorFileSystem`; the native systems forward to the CMake-selected walker on the blocking executor, the decorators pass inner descriptors (D11). The chain is a `std::vector` reserved to `maxAncestorDepth` at most and grown per step, so a deep tree costs what it walks. `spliceSymlink` asks `isRootedLinkTarget` instead of its private check.
- [ ] **Step 4: Confirm it passes.** `clang-debug` (`-L fs`, `-L hygiene`), `clang-asan-ubsan`, `clang-debug-shared` (`CORE_FS_API`), pinned clang-tidy; the Windows walker cross-built with clang-cl and run under wine (indicative only: wine's `GetFinalPathNameByHandleW` and file ids are not NTFS'), then `cl-debug` in Windows CI decides, FAT row included; macOS and FreeBSD in CI. Mutations: compare by final path text instead of identity → "relation sees through a symlinked component" still passes but "relation follows a rename after open" fails; skip the re-check after the Windows walk → the swap row fails on Windows CI; treat a zero id as stable → the FAT row fails; drop the depth cap → "relation is bounded" fails under the cap.
- [ ] **Step 5: Commit.** `feat(fs): decide directory containment on opened handles`, `feat(fs): the rooted link-target rule as a path-policy query`.

### Task 19: Documentation, CHANGELOG, workflow checklist, pull request and merge

**Files:** `docs/modules/fs.md`, `docs/modules/http.md`, `docs/modules/net.md`, `mkdocs.yml`, `AGENT.md` (module table rows `fs` and `http`), `.agent/reference/source-map.md`, `.agent/rules/async-and-net.md`, `CHANGELOG.md`

- [ ] **Step 1: Write the docs.** Factual: what each module does and its limits (HTTP/1.1 only, no client pipelining, trust loaded as a Task, platform verification on macOS/Windows); D4's beneath rules and the `PathPolicy` table; D10's rights table; D2's executor contract and teardown order; the new socket surface and stdio rules; Task 18a's owner-only creation and the per-OS access-scope table, and why `net::constantTimeEquals` stays on OpenSSL; Task 18b's `relation` (real parents, per-OS identity, fail closed) and `isRootedLinkTarget`.
- [ ] **Step 2: Add the rule bullet** to `async-and-net.md`: "**A blocking OS call runs only on an injected blocking executor, through `async::offload`**; it resumes on the home executor, and `NativeDescriptor_test.cpp`'s *every descriptor operation parks on the blocking executor* holds it. The blocking executor is drained before the home executor dies."
- [ ] **Step 3: Write the CHANGELOG `[Unreleased]` entries.**
  - **Added:** `core::fs`, `core::http`, `async::offload`, `ExecutorAddressResolver`, `IpSocketAddress`, `ISocket`/`IListener` endpoints and options, `ITcpSocket`/`openTcpSocket`, `IAsyncDatagramSocket`, `openStandardStreams`, `ISocket::tlsSession`, `ITlsSession::failure`/`negotiatedProtocol`, trust stores, `IChainVerifier`, `makeTlsClientContext(TrustSource, TlsClientOptions)`, `makeSystemTlsClientContext`, `CORE_CPP_WITH_FS`/`CORE_CPP_WITH_HTTP`; and (Task 18a) `fs::OpenFlags::OwnerOnly`, `fs::CreationAccess`, `fs::AccessScope`/`DescriptorStat::access`/`classifyAccess`, `core::constantTimeEquals`, `core::secureZero`, `platform::cacheHome`; and (Task 18b) `fs::Relation`/`IDescriptorFileSystem::relation`, `fs::isRootedLinkTarget`, `NativeFileSystemOptions::maxAncestorDepth`.
  - **Breaking:** the new `NetErrorCode` values (migration: handle `NameNotFound`/`ResolverTemporaryFailure` or add a `default:`); `wrapClient` refuses a server name unless overridden; a vendored copy without `fs`/`http` sets those options OFF.
  - **Changed:** `net_tls` links Security.framework + CoreFoundation (macOS) and crypt32 (Windows); `fs` links ntdll (Windows).
- [ ] **Step 4: Repeat Task 0's mechanical check** (WIT functions vs. table, and every named symbol found under `src/core`). Expected: no difference, no missing symbol.
- [ ] **Step 5: Run the workflow checklist.** `python scripts/clang-format.py --all --check`; `PFX cmake --build --preset clang-tidy -j4`; `PFX cmake --workflow --preset ci-clang-debug`, `ci-clang-debug-shared`, then `ci-gcc-release` (`CMAKE_BUILD_PARALLEL_LEVEL=4`); `PFX ctest --preset clang-debug -L hygiene -j4` (header self-check, OpenSSL seam, module DAG, preset coverage); `mkdocs build --strict`. Expected: all clean, zero warnings.
- [ ] **Step 6: Commit, push, open the PR, merge.** Commit `docs: document core::fs, core::http, the socket surface and the trust stores`. Fetch and rebase onto `origin/master`, push `feature/wasi-prerequisites`, open the PR with the `create-pr` skill; its body has "Consumer impact" with one line each for contour, endo, fastcached, tuidu, dbtool and morph from Task 6's grep, plus the vendoring-options note. Drive `ci-ok` green on all three OSes with `fix-ci`, then self-merge with a **merge commit** (owner-authorised 2026-11-26): `gh pr merge --merge`.

### Task 20: Release core-cpp v0.24.0 (self-released, owner-authorised 2026-11-26)

**Files:** `CMakeLists.txt` (`project(core-cpp VERSION 0.24.0)`), `CHANGELOG.md`, and the version references the 0.23.0 release commit touched: `README.md`, `docs/getting-started/cpm.md`, `docs/getting-started/install.md`

Follow `.agent/guides/releasing.md` exactly. The owner authorised self-releasing and publishing on 2026-11-26, so no step stops for approval; every step still stops on a failed check.
- [ ] **Step 1: Detach onto the merged master.** `git -C ~/projects/core-cpp-p13 fetch origin && git -C ~/projects/core-cpp-p13 switch --detach origin/master`; confirm HEAD is Task 19's merge commit and `ci-ok` is green on it.
- [ ] **Step 2: Prepare the release** (the guide's steps 1–3, or the `draft-release` skill): move `[Unreleased]` under `## [0.24.0] - <date>`, set `project(core-cpp VERSION 0.24.0)`, update the version references in the three docs files, run `cmake -DTAG=v0.24.0 -DROOT=. -P tests/cmake/check-release.cmake`. Expected: no refusal.
- [ ] **Step 3: Land the release commit on master.** Commit **`Release 0.24.0`** (sign-off only). It reaches master as a direct first-parent commit, as 0.21.0–0.23.0 did: `git push origin HEAD:master`. If master moved, `git fetch origin && git rebase origin/master`, re-run Step 2's check, push again. Then `git tag -a v0.24.0 -m "core-cpp 0.24.0"` on that commit and `git push origin v0.24.0`.
- [ ] **Step 4: Publish.** When `release.yml` is green on the tag and `core-cpp-v0.24.0-vendor.tar.gz` plus `SHA256SUMS` are attached to the draft, run the `publish-release` skill: it publishes, marks the release latest and opens the next `[Unreleased]` with the commit **`CHANGELOG: open the next development cycle`**, pushed to master the same way.
- [ ] **Step 5: Prepare the vendoring source and remove the work tree.** `git -C ~/projects/core-cpp fetch --tags origin && git -C ~/projects/core-cpp worktree add --detach ~/projects/core-cpp-vendor-v0.24.0 v0.24.0` (a scratch detached worktree; `~/projects/core-cpp`'s own HEAD is untouched). Then `git -C ~/projects/core-cpp worktree remove ~/projects/core-cpp-p13`.

### Task 21: Re-vendor core-cpp v0.24.0 into Isoline (Isoline repository, own branch)

**Files (Isoline):** `vendor/core-cpp/**` (generated), `AGENT.md` (pin text), `docs/conformance.md` (the WASI pin from Task 0), `cmake/IsolineDependencies.cmake` (comment only, if it names a tag)

- [ ] **Step 1: Create the Isoline worktree.** `git -C ~/projects/isoline fetch origin && git -C ~/projects/isoline worktree add -b chore/core-cpp-v0.24.0 ~/projects/isoline-p13 origin/master`.
- [ ] **Step 2: Sync with the tag's own script**, from the scratch worktree (the script includes `CoreCppVendorReplace.cmake` from its own directory, so it must run from a full tree at the tag):
```sh
cd ~/projects/isoline-p13
cmake -DMODE=sync -DREF=v0.24.0 -DDEST=vendor/core-cpp -DREPO=https://github.com/contour-terminal/core-cpp \
      "-DMODULES=base;log;cli;codec;platform;async;net;fs;http;testing" \
      -P ~/projects/core-cpp-vendor-v0.24.0/cmake/CoreCppVendor.cmake
cmake -DMODE=check -DDEST=vendor/core-cpp -P vendor/core-cpp/cmake/CoreCppVendor.cmake
```
  Expected: `MANIFEST` says `# ref v0.24.0` and `# modules base;log;cli;codec;platform;async;net;fs;http;testing`; check passes.
- [ ] **Step 3: Update the pin text.** `AGENT.md`: "a verbatim copy of tag v0.21.0 (the tag Contour vendors; the two move in lockstep)" becomes "a verbatim copy of tag v0.24.0 (the tag Contour vendors; the two move in lockstep, Task 22 of the P13 plan)". `docs/conformance.md` records the WASI WIT pin. No other edits under `vendor/`.
- [ ] **Step 4: Build and test Isoline.** `PFX cmake --preset clang-asan && PFX cmake --build --preset clang-asan -j4 && PFX ctest --preset clang-asan -j4`, then `gcc-debug`. Expected: PASS, zero warnings, vendor check green. **This proves less than it looks:** Isoline adds core-cpp with `EXCLUDE_FROM_ALL` and links neither `fs` nor `http` yet, so they are not compiled here; core-cpp's own CI (Task 19) and Contour's build (Task 22) are what compile them.
- [ ] **Step 5: Commit, push, open the PR.** `chore(vendor): re-vendor core-cpp v0.24.0` with the sign-off line; push `chore/core-cpp-v0.24.0`, open the Isoline PR saying what v0.24.0 adds for P14 and for P8 (Task 18a) and linking Task 22's Contour PR.

### Task 22: Re-vendor core-cpp v0.24.0 into Contour (lockstep, spec §6)

**Files (Contour):** `vendor/core-cpp/**` (generated), `vendor/README.md` (MODULES line and tag), `cmake/ContourThirdParties.cmake` (only if an option must change), any `switch` over `core::net::NetErrorCode` without a `default:`

- [ ] **Step 1: Create the Contour worktree.** `git -C ~/projects/contour fetch origin && git -C ~/projects/contour worktree add -b chore/core-cpp-v0.24.0 ~/projects/contour-core-cpp-v0.24.0 origin/master`.
- [ ] **Step 2: Sync.** From `~/projects/contour-core-cpp-v0.24.0`, run Task 21's sync with `"-DMODULES=base;log;cli;codec;platform;async;net;fs;http;testing;tui"` against `~/projects/core-cpp-vendor-v0.24.0/cmake/CoreCppVendor.cmake`, then `MODE=check`. Contour vendors `fs;http` because its build feeds its copy to Isoline (spec §6) and P14 links them; `CORE_CPP_WITH_FS`/`_HTTP` stay at their default ON. Update `vendor/README.md`'s module list and sync command.
- [ ] **Step 3: Fix the breaks.** The jump is v0.21.0 → v0.24.0; 0.22.0 and 0.23.0 list no **Breaking** entries, so the breaks are this plan's: audit `rg -n 'NetErrorCode::' src` for exhaustive `switch`es (`src/vthost`, `src/contour/cli/DaemonVerbs.cpp` among the candidates) and handle `NameNotFound`/`ResolverTemporaryFailure`; any `ITlsContext` subclass or `ISocket` decorator in Contour (e.g. `DroppableSocket` in `src/contour/remote/testing/DaemonFixture.hpp`) forwards `tlsSession()` and the endpoint accessors where its tests need them.
- [ ] **Step 4: Build and test Contour.** `PFX cmake --preset clang-asan && PFX cmake --build --preset clang-asan -j4 && PFX ctest --preset clang-asan -j4` (Contour's presets; `-L daemon` included). Expected: PASS, zero warnings, `core-cpp-vendored-copy` green.
- [ ] **Step 5: Commit, PR, merge.** Commit `chore(vendor): re-vendor core-cpp v0.24.0` (plus `fix(…)` commits for Step 3, sign-off only). Push, open the Contour PR with the `create-pr` skill (label `no changelog` if the change is not user-visible), link the Isoline PR. When green, fetch, rebase onto `origin/master`, force-push with lease, and self-merge with a **merge commit**. Finally `git -C ~/projects/core-cpp worktree remove ~/projects/core-cpp-vendor-v0.24.0`.

---

### Self-review record

- **Spec coverage:** §6 prerequisites — descriptor-relative non-blocking FS (Tasks 1–5), thread-free resolver (6–7), HTTP/1.1 client and server with streamed bodies, chunked, keep-alive and trailers (14–18), each OS's trust machinery with TLS still optional (12–13); §15a "100 %" — Task 0's mechanically checked table, sockets and stdio included (8–11); §13 invariants — the escape table and swap stress per OS (3–4), rights in the descriptor (D10); §6 lockstep — release, Isoline and Contour in one cycle (20–22); §9 coroutine-first — every API is a Task, no thread created.
- **Type consistency:** `FsResult`, `SymlinkPolicy`, `DescriptorFlags`, `StreamEnd`/`InputEnd`/`BodyEnd`, `Reuse`, `Persistence`, `TlsPeer`, `TlsFailure`, `IpSocketAddress`, `SocketOption` and `HttpErrorCode` are spelled the same in every task; `ConfigurationError` is in Task 14's enum.
- **Names checked against `origin/master`:** `core::testing::ScopedTempDir`, `core::testing::FakeEnvironment(std::map)`, `async::StopSource::get_token`, `EventLoop::rootStopSource`, `async::thisCoroStopToken`, `net::closeLingering`/`LingerBounds`, `makeTlsServerContext(certPem, keyPem, TlsOptions)`, `tlsSessionOf`, `TlsOptions`, `EventLoop::waitReadable`, `adoptListener`, `platform::standardInput`, `core::hmacSha256`, `core::IRandom`, `platform::IWallClock`.
- **Review Focus:** five lines, each naming a test in a task.
- **Proportion:** 25 tasks (0–22 plus 18a, folded in from Isoline P8, and 18b, from the P14 review, without renumbering). Pure layers (1, 14) are separate from I/O layers; Windows path resolution (4) is its own task because it iterates in CI or under wine.

## Plan review resolution

Review: `2026-11-26-isoline-p13-review.md`. Task numbers below are this revision's.

**Critical**
- **C1 escape through `*At`** — fixed: D4's invariant (no kernel resolution of a final component; final `.`/`..` via held handles; `""` → `NoEntry`; `linkAt(Follow)` → `Invalid`); Task 3 Step 3; the full op × policy × shape × strategy × kind table with an outside decoy (Task 3 Step 1, reused by Task 4).
- **C2 fd reuse under an offloaded call** — fixed: `detail/OwnedHandle.hpp` shared by every job (Task 2), teardown order in Global Constraints and D2, the dropped-descriptor test (Task 2, Review Focus 2).
- **C3 `wrapClient` fails open** — fixed per ruling: returns `std::expected<…, NetError>`, default refuses a non-empty `serverName` (D6, Task 12); `TrustOnFirstUse` removed from `TlsClientOptions`; `HttpClient` over a non-overriding context is `ConfigurationError` (Task 16).
- **C4 sockets excluded** — fixed per ruling, in P13 (no P13b): Task 0 (WIT → API table for filesystem, sockets, cli stdio, http, clocks, random), Task 8 (endpoints with ports), Task 9 (bind-before-connect, listen, reuse-address, hop-limit, buffer sizes), Task 10 (`IAsyncDatagramSocket`, readiness and IOCP), Task 11 (stdio via the public `async::offload`); D8 rewritten.

**Important**
- **I1 `dup` shares state** — fixed: `RWF_APPEND`/second handle/`FILE_APPEND_DATA` (Task 2), a fresh handle per directory stream (Task 5), the offset-0 and interleaved-stream tests.
- **I2 `openat2` errors** — fixed: bounded `EAGAIN` retry then walker, construction-time probe, decision in the instance (D4, Task 3).
- **I3 vacuous swap test** — fixed: outside decoy, `swaps() > 100`, both outcomes required, `statAt`/`setTimesAt` in the loop, `[no-tsan]` dropped, bounded by count (Task 3); `FILE_SHARE_DELETE` keeps Windows swaps possible (Task 4).
- **I4 Windows walker** — fixed: own Task 4 with `NtSetInformationFile(FileLinkInformation/FileRenameInformation)`, `NtCreateFile` + `FSCTL_SET/GET_REPARSE_POINT` for links, file vs directory links and the unprivileged flag, an NTSTATUS table (Task 1), ntdll in CHANGELOG, surrogate-only refusal, `\` target separators. The non-existent `FileLinkInfo` is gone.
- **I5 path-name policy** — fixed: `PathPolicy` row table with encoding, case and trailing rules, CMake-selected default, override in `NativeFileSystemOptions`, both policies tested on every OS (D4, Task 1).
- **I6 rights** — fixed per ruling: enforced in core-cpp's descriptor by one `rightsTable()` and `checkOpenRights` (D10, Task 1) with contract tests.
- **I7 foreign descriptors** — fixed with the reviewer's second option: documented `CrossDevice` (`false` for `isSameObject`) and a test (D11, Task 1). A native-handle accessor was declined because a raw handle crossing the interface would bypass C2's shared ownership.
- **I8 guest-sized allocation** — fixed: `maxReadChunk` in `NativeFileSystemOptions`, the fake, `HttpLimits`, stdio and datagram receive, each tested (D3).
- **I9 offload discards completed work** — fixed: `async::offload` checks the token before the hop and returns the result once work ran (D2, Task 1 tests).
- **I10 resolver lifetimes and tests** — fixed: RAII settle guard, `inner` as `shared_ptr`, the slot rule stated and tested, the cancel test written with `spawn` + `rootStopSource()`, a `[threading]` race test, literals answered without the script, `ThreadedAddressResolver`/`InlineAddressResolver` on `resolveClassified` (Tasks 6–7). `withStopToken` and `StopSource::token()` are gone.
- **I11 http reaching into `net_tls`** — fixed: `ISocket::tlsSession()` in `core::net` (Task 12), `handshakeIfNeeded()` right after `wrapClient` (Task 16).
- **I12 smuggling and splitting** — fixed: `HttpVersion` in heads and the framing table, `Persistence`, every listed case in the shared `SmugglingCorpus.hpp` (bare LF actually fed), TE+CL response forces close, validating `Fields::append`/`Method`/`RequestTarget`/`ReasonPhrase`, `Connection` owns framing fields, surplus/short bodies refused (Tasks 14, 15, 18).
- **I13 client retry and lifetimes** — fixed: retry only bodiless idempotent requests (no replay interface needed), pool behind `shared_ptr`/`weak_ptr`, drain only after the request reader is destroyed, `maxConnectionsPerOrigin` → `ConnectionLimitReached`, server `bodyBetweenBytes`/`bodyTotal` (Tasks 17, 18).
- **I14 trust store** — fixed per ruling: `IChainVerifier` with `SecTrustEvaluateWithError` and `CertGetCertificateChain` + `CertVerifyCertificateChainPolicy` (honours Automatic Root Update, Deny/Disallowed), file bundles elsewhere, `ITrustStore::load()` is a Task, portable `makeFileTrustStore` tested on every OS with `FakeEnvironment` (the invented `MapEnvironment::set` is gone), one CMake-selected `SystemTrust.cpp` (Task 13).
- **I15 consumer-smoke** — fixed differently: the vendored smoke vendors `fs;http` (and `docs/vendoring.md`/`build.yml` MODULES follow) instead of setting them OFF, so the new modules are exercised vendored; configure names the option when an enabled module's directory is missing (D1, Task 1). Cleaner because it adds coverage rather than excluding it.
- **I16 test support placement** — fixed: test-only `DescriptorTestSupport.hpp`, `TlsTestSupport.hpp`, `HttpTestSupport.hpp`; `requireSymlinks` returns a status; `TlsPeer_test`/`TrustStore_test` in the `net_tls` binary; loopback cases in their own `LABELS loopback` binaries (Tasks 8–10, 18).
- **I17 release and lockstep** — fixed except the stop-and-ask steps, which are declined because the owner authorised self-merging, self-releasing and publishing on 2026-11-26 (titles say so). Fixed: the release follows `releasing.md`, `Release 0.24.0` lands on master as a direct first-parent push with a rebase fallback (Task 20); vendoring runs from a scratch detached worktree of the tag, removed after Task 22; Isoline AGENT.md's parenthetical fixed (Task 21); Contour re-vendor added (Task 22, D9).

**Minor**
- **`net::LingeringClose`** — fixed: `net::closeLingering(…, LingerBounds)` (Task 18).
- **`fs::testing::TempDirectory`** — fixed: `core::testing::ScopedTempDir` (Task 2).
- **`makeTlsServerContext(CertKeyPem)`** — fixed: `(certPem, keyPem, TlsOptions)` (Task 12).
- **Unlisted test helpers** — fixed: all named in the `*TestSupport.hpp` Files entries and File Structure.
- **128-bit FNV metadata hash** — fixed: keyed HMAC-SHA-256 over (device, id, size, mtime, ctime) truncated to 128 bits, secret from injected `IRandom` (Task 2).
- **`isSameObject` bool comment** — fixed: "a bool because the name asks the question" (Task 1).
- **`ResolveSlot`'s two bools** — fixed: `SlotState {Pending, Answered, Cancelled}` in `ParkedCall<T>` (Task 7).
- **`HttpErrorCode` not 1:1** — fixed: every WIT case with payload fields, `witName` tested against the WIT list (Task 14).
- **`ConfigurationError` missing** — fixed: in Task 14's enum.
- **`Connection` lacks `MessageRole`** — fixed: constructor parameter (Task 15).
- **Windows `SetToNow`** — fixed: injected `IWallClock` (Tasks 1, 2).
- **Walker `O_PATH`** — fixed: `O_PATH` where defined (Task 3).
- **FreeBSD `EMLINK`** — fixed: `noFollowSymlinkErrnos()` in `bsd/ErrnoTable.cpp` (Tasks 1, 3).
- **openat2 vs walker selection** — fixed: one CMake-chosen `BeneathDefault.cpp` (Task 3).
- **Review Focus 2 proves only `openPreopen`** — fixed: a table over every operation (Task 2).
- **`clang-debug-shared`** — fixed: in the local gate and the checklist.
- **Commit convention** — fixed: `Release X.Y.Z` and `CHANGELOG: open the next development cycle`.
- **Isoline task proves less** — fixed: stated in Task 21 Step 4.
- **Case sensitivity** — fixed: `CaseRule` in `PathPolicy`, the fake honours it, contract names case-unique (Task 1).
- **Task sizing** — fixed: old 1 merged into 1; Windows resolution split into Task 4; the client split into Tasks 16–17. The count is 23, not ~18, because C4's ruling added Tasks 0, 8–11 and the Contour task.
- **Spec section references** (found while revising) — fixed: foundation, prerequisites and lockstep are §6, "100 %" is §15a.

**Folded later (2026-11-26):** Task 18a — Isoline P8's former Task 0 (P8 review I13), with P8 review I6 and I8 applied; placed before Task 19 so it ships in v0.24.0 and reaches Isoline through Task 21.

**Counts:** Critical 4/4 fixed; Important 17/17 addressed (I7 and I15 with the stated alternative, I17's stop-and-ask part declined by owner authorisation); Minor 21/21 fixed.
