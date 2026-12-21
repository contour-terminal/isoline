# WASI 0.3 → core-cpp map

Every function of the pinned WASI 0.3 WIT, mapped to the core-cpp API that serves it. Produced by
P13 Task 0; the checklist P13's later tasks and P14 work from. Per pre-flight R25 this map does not
live in core-cpp: it sits beside the plan and Task 21 commits it to Isoline as
`docs/design/wasi-0.3-map.md`.

## Pin

| | |
|---|---|
| Repository | `WebAssembly/WASI` |
| Tag | `v0.3.2` (latest published `v0.3.x` release, 2026-10-13; lightweight tag) |
| Commit | `bdadbbb8cadd287cc5014c4b5a0bf76efc60291c` |
| WIT location | `proposals/<package>/wit/*.wit` (every package is `@0.3.2`) |
| Packages | `wasi:cli`, `wasi:clocks`, `wasi:filesystem`, `wasi:http`, `wasi:random`, `wasi:sockets` |

**Function count (R27).** `grep -hoE '^\s+[a-z0-9-]+: (static )?(async )?func'` plus `constructor`:

| Form | Count |
|---|---|
| `func` | 91 |
| `async func` | 30 |
| `static func` | 7 |
| `static async func` | 0 |
| `constructor` | 2 |
| **Total rows** | **130** |

Per package: `wasi:cli` 12, `wasi:clocks` 9, `wasi:filesystem` 26, `wasi:http` 37, `wasi:random` 5,
`wasi:sockets` 41.

**Conventions.**

- The first column is `<package>/<interface>#[<resource>.]<function>`; the check at the end diffs it
  against the WIT.
- **Task** is the P13 task that lands the API; *existing* means core-cpp at `ea1fa9f` already has it
  (plan D8); *P14* means no core-cpp API is involved.
- **host-only (P14)** marks a function with no OS resource behind it; the note says why.
- **GAP** marks a function the P13 plan does not cover and core-cpp does not provide.
- WIT `stream<u8>`/`future<…>` plumbing is the component-model runtime's (P14); a row names the
  core-cpp call each chunk of the stream turns into.
- Resource drops (`[resource-drop]`) are not WIT functions and have no rows; they are the
  destructors of the owning C++ objects (`IDescriptor`, `ITcpSocket`, `ISocket`, `IListener`,
  `IAsyncDatagramSocket`, `IBodyReader`).
- The `terminal-input` and `terminal-output` resources (`wasi:cli/terminal-input`,
  `wasi:cli/terminal-output`) declare no methods, so those two interfaces have no rows.
- `wasi:cli/types` and `wasi:clocks/types` declare types only.

Header paths are relative to `src/`.

## wasi:filesystem (26)

| WIT function | core-cpp API (symbol, header) | Task | Note |
|---|---|---|---|
| `wasi:filesystem/preopens#get-directories` | `fs::IDescriptorFileSystem::openPreopen`, `makeNativeDescriptorFileSystem` (`core/fs/Descriptor.hpp`, `core/fs/NativeFileSystem.hpp`) | 1, 2 | Which host directories are preopened under which guest names is P14 configuration; each entry is one `openPreopen`. |
| `wasi:filesystem/types#descriptor.read-via-stream` | `fs::IDescriptor::read(maxBytes, offset)` → `ReadChunk` (`core/fs/Descriptor.hpp`) | 1, 2 | P14 loops at advancing offsets until `StreamEnd::Reached`; each read clamped to `maxReadChunk` (D3). |
| `wasi:filesystem/types#descriptor.write-via-stream` | `fs::IDescriptor::write(bytes, offset)` | 1, 2 | One call per stream chunk at advancing offsets. |
| `wasi:filesystem/types#descriptor.append-via-stream` | `fs::IDescriptor::append(bytes)` | 1, 2 | |
| `wasi:filesystem/types#descriptor.advise` | `fs::IDescriptor::advise(offset, length, Advice)` | 1, 2 | `fs::Advice` mirrors the WIT `advice` enum. |
| `wasi:filesystem/types#descriptor.sync-data` | `fs::IDescriptor::syncData()` | 1, 2 | |
| `wasi:filesystem/types#descriptor.get-flags` | `fs::IDescriptor::flags()` | 1 | Synchronous in core-cpp (no I/O: the flags are the descriptor's own, D10); P14 completes the async call at once. |
| `wasi:filesystem/types#descriptor.get-type` | `fs::IDescriptor::type()` | 1, 2 | `DescriptorType::Unknown` → WIT `other(none)`. |
| `wasi:filesystem/types#descriptor.set-size` | `fs::IDescriptor::setSize(size)` | 1, 2 | |
| `wasi:filesystem/types#descriptor.set-times` | `fs::IDescriptor::setTimes(NewTimestamp, NewTimestamp)` | 1, 2 | `NoChange`/`SetToNow`/`FileTime` mirror `new-timestamp`. |
| `wasi:filesystem/types#descriptor.read-directory` | `fs::IDescriptor::readDirectory()` → `IDirectoryStream::next()` | 1, 5 | One `next()` per stream element; `nullopt` closes the stream and resolves the future `ok`. |
| `wasi:filesystem/types#descriptor.sync` | `fs::IDescriptor::sync()` | 1, 2 | |
| `wasi:filesystem/types#descriptor.create-directory-at` | `fs::IDescriptor::createDirectoryAt(path)` | 1, 3, 4 | Beneath resolution (D4). |
| `wasi:filesystem/types#descriptor.stat` | `fs::IDescriptor::stat()` → `DescriptorStat` | 1, 2 | |
| `wasi:filesystem/types#descriptor.stat-at` | `fs::IDescriptor::statAt(SymlinkPolicy, path)` | 1, 3, 4 | WIT `path-flags.symlink-follow` → `SymlinkPolicy::Follow`. |
| `wasi:filesystem/types#descriptor.set-times-at` | `fs::IDescriptor::setTimesAt(SymlinkPolicy, path, NewTimestamp, NewTimestamp)` | 1, 3, 4 | |
| `wasi:filesystem/types#descriptor.link-at` | `fs::IDescriptor::linkAt(SymlinkPolicy, oldPath, IDescriptor*, newPath)` | 1, 3, 4 | `Follow` → `Invalid` (D4); a foreign descriptor → `CrossDevice` (D11). |
| `wasi:filesystem/types#descriptor.open-at` | `fs::IDescriptor::openAt(SymlinkPolicy, path, OpenFlags, DescriptorFlags)` | 1, 3, 4 | Rights checked by `fs::checkOpenRights` (`core/fs/Rights.hpp`, D10, R28). |
| `wasi:filesystem/types#descriptor.readlink-at` | `fs::IDescriptor::readlinkAt(path)` | 1, 3, 4 | |
| `wasi:filesystem/types#descriptor.remove-directory-at` | `fs::IDescriptor::removeDirectoryAt(path)` | 1, 3, 4 | |
| `wasi:filesystem/types#descriptor.rename-at` | `fs::IDescriptor::renameAt(oldPath, IDescriptor*, newPath)` | 1, 3, 4 | Foreign descriptor → `CrossDevice` (D11). |
| `wasi:filesystem/types#descriptor.symlink-at` | `fs::IDescriptor::symlinkAt(target, newPath)` | 1, 3, 4 | Absolute target → `NotPermitted` (D4). |
| `wasi:filesystem/types#descriptor.unlink-file-at` | `fs::IDescriptor::unlinkFileAt(path)` | 1, 3, 4 | |
| `wasi:filesystem/types#descriptor.is-same-object` | `fs::IDescriptor::isSameObject(IDescriptor*)` | 1, 5 | WIT returns a bare `bool`: P14 maps an `FsError` to `false`. |
| `wasi:filesystem/types#descriptor.metadata-hash` | `fs::IDescriptor::metadataHash()` → `MetadataHash` | 1, 2 | Keyed by the secret drawn from `IRandom` at construction. |
| `wasi:filesystem/types#descriptor.metadata-hash-at` | `fs::IDescriptor::metadataHashAt(SymlinkPolicy, path)` | 1, 5 | |

## wasi:sockets (41)

| WIT function | core-cpp API (symbol, header) | Task | Note |
|---|---|---|---|
| `wasi:sockets/ip-name-lookup#resolve-addresses` | `net::ExecutorAddressResolver::resolve(host, 0, loop)` (`core/net/ExecutorAddressResolver.hpp`), `toIpSocketAddress` (`core/net/IpSocketAddress.hpp`) | 6, 7, 8 | IP literals answered without a lookup (`detail::isNumericHost`). P14 policy: allow-list, dropping IPv4-mapped IPv6 results, empty answer → `name-unresolvable`. **GAP: IDNA** (Unicode → ASCII) conversion, which the WIT requires, is in no P13 task. |
| `wasi:sockets/types#tcp-socket.create` | `net::openTcpSocket(loop, AddressFamily)` → `ITcpSocket` (`core/net/ITcpSocket.hpp`) | 9 | |
| `wasi:sockets/types#tcp-socket.bind` | `net::ITcpSocket::bind(ResolvedEndpoint)` | 9 | Reuse-address row per R17. |
| `wasi:sockets/types#tcp-socket.connect` | `net::ITcpSocket::connect(ResolvedEndpoint)` → `ISocket` | 9 | Consumes the `ITcpSocket`; a second call is `BadHandle` (→ `invalid-state`). P14 keeps one WIT resource across the state change. |
| `wasi:sockets/types#tcp-socket.listen` | `net::ITcpSocket::listen(backlog)` → `IListener`; each stream element is `IListener::accept()` (`core/net/IListener.hpp`) | 9 | |
| `wasi:sockets/types#tcp-socket.send` | `net::ISocket::write`, then `ISocket::shutdownWrite()` at stream end (`core/net/ISocket.hpp`) | existing | |
| `wasi:sockets/types#tcp-socket.receive` | `net::ISocket::read` (`core/net/ISocket.hpp`) | existing | `Eof` ends the stream and resolves the future `ok`. |
| `wasi:sockets/types#tcp-socket.get-local-address` | `net::ITcpSocket::localEndpoint()`, `ISocket::localEndpoint()`, `IListener::localEndpoint()`; `toIpSocketAddress` | 8, 9 | Whichever object the WIT resource currently wraps. |
| `wasi:sockets/types#tcp-socket.get-remote-address` | `net::ISocket::remoteEndpoint()`; `toIpSocketAddress` | 8 | |
| `wasi:sockets/types#tcp-socket.get-is-listening` | host-only (P14) | P14 | Resource state P14 keeps (which object it wraps); no OS call. |
| `wasi:sockets/types#tcp-socket.get-address-family` | host-only (P14) | P14 | The family passed to `openTcpSocket`, kept by P14. |
| `wasi:sockets/types#tcp-socket.set-listen-backlog-size` | `net::ITcpSocket::listen(backlog)` argument | 9 | host-only (P14) before `listen`: P14 stores the value. After `listen` there is no core-cpp call; P14 answers `not-supported`, which the WIT allows. `0` → `invalid-argument` (P14). |
| `wasi:sockets/types#tcp-socket.get-keep-alive-enabled` | `option(SocketOption::KeepAliveEnabled)` on `ITcpSocket`/`ISocket` (`core/net/SocketOption.hpp`) | 9 | |
| `wasi:sockets/types#tcp-socket.set-keep-alive-enabled` | `setOption(SocketOption::KeepAliveEnabled, value)` | 9 | |
| `wasi:sockets/types#tcp-socket.get-keep-alive-idle-time` | `option(SocketOption::KeepAliveIdleTime)` | 9 | `OptionScale::Seconds`; P14 converts to WIT `duration` (ns). |
| `wasi:sockets/types#tcp-socket.set-keep-alive-idle-time` | `setOption(SocketOption::KeepAliveIdleTime, value)` | 9 | P14 rounds ns up to seconds. |
| `wasi:sockets/types#tcp-socket.get-keep-alive-interval` | `option(SocketOption::KeepAliveInterval)` | 9 | As idle time. |
| `wasi:sockets/types#tcp-socket.set-keep-alive-interval` | `setOption(SocketOption::KeepAliveInterval, value)` | 9 | |
| `wasi:sockets/types#tcp-socket.get-keep-alive-count` | `option(SocketOption::KeepAliveCount)` | 9 | |
| `wasi:sockets/types#tcp-socket.set-keep-alive-count` | `setOption(SocketOption::KeepAliveCount, value)` | 9 | |
| `wasi:sockets/types#tcp-socket.get-hop-limit` | `option(SocketOption::UnicastHopLimit)` | 9 | `IP_TTL` / `IPV6_UNICAST_HOPS` row per family. |
| `wasi:sockets/types#tcp-socket.set-hop-limit` | `setOption(SocketOption::UnicastHopLimit, value)` | 9 | `0` → `invalid-argument` (P14). |
| `wasi:sockets/types#tcp-socket.get-receive-buffer-size` | `option(SocketOption::ReceiveBufferSize)` | 9 | `OptionScale::KernelDoubles` hides Linux's doubling. |
| `wasi:sockets/types#tcp-socket.set-receive-buffer-size` | `setOption(SocketOption::ReceiveBufferSize, value)` | 9 | |
| `wasi:sockets/types#tcp-socket.get-send-buffer-size` | `option(SocketOption::SendBufferSize)` | 9 | |
| `wasi:sockets/types#tcp-socket.set-send-buffer-size` | `setOption(SocketOption::SendBufferSize, value)` | 9 | |
| `wasi:sockets/types#udp-socket.create` | `net::openAsyncDatagramSocket(loop, AddressFamily)` → `IAsyncDatagramSocket` (`core/net/IAsyncDatagramSocket.hpp`) | 10 | |
| `wasi:sockets/types#udp-socket.bind` | `net::IAsyncDatagramSocket::bind(ResolvedEndpoint)` | 10 | |
| `wasi:sockets/types#udp-socket.connect` | `net::IAsyncDatagramSocket::connect(remote)` | 10 | |
| `wasi:sockets/types#udp-socket.disconnect` | `net::IAsyncDatagramSocket::connect(std::nullopt)` | 10 | Not connected → `invalid-state` (P14 tracks it). |
| `wasi:sockets/types#udp-socket.send` | `net::IAsyncDatagramSocket::send(payload, to)` | 10 | `none` → the connected remote. |
| `wasi:sockets/types#udp-socket.receive` | `net::IAsyncDatagramSocket::receive(maxBytes)` → `AsyncDatagram` | 10 | Unbound → `BadHandle` (R15) → `invalid-state`. |
| `wasi:sockets/types#udp-socket.get-local-address` | `net::IAsyncDatagramSocket::localEndpoint()`; `toIpSocketAddress` | 10 | |
| `wasi:sockets/types#udp-socket.get-remote-address` | `net::IAsyncDatagramSocket::remoteEndpoint()`; `toIpSocketAddress` | 10 | |
| `wasi:sockets/types#udp-socket.get-address-family` | host-only (P14) | P14 | The family passed to `openAsyncDatagramSocket`, kept by P14. |
| `wasi:sockets/types#udp-socket.get-unicast-hop-limit` | `IAsyncDatagramSocket::option(SocketOption::UnicastHopLimit)` | 9, 10 | |
| `wasi:sockets/types#udp-socket.set-unicast-hop-limit` | `IAsyncDatagramSocket::setOption(SocketOption::UnicastHopLimit, value)` | 9, 10 | |
| `wasi:sockets/types#udp-socket.get-receive-buffer-size` | `IAsyncDatagramSocket::option(SocketOption::ReceiveBufferSize)` | 9, 10 | |
| `wasi:sockets/types#udp-socket.set-receive-buffer-size` | `IAsyncDatagramSocket::setOption(SocketOption::ReceiveBufferSize, value)` | 9, 10 | |
| `wasi:sockets/types#udp-socket.get-send-buffer-size` | `IAsyncDatagramSocket::option(SocketOption::SendBufferSize)` | 9, 10 | |
| `wasi:sockets/types#udp-socket.set-send-buffer-size` | `IAsyncDatagramSocket::setOption(SocketOption::SendBufferSize, value)` | 9, 10 | |

## wasi:cli (12)

| WIT function | core-cpp API (symbol, header) | Task | Note |
|---|---|---|---|
| `wasi:cli/environment#get-environment` | host-only (P14) | P14 | The guest's environment is embedder configuration, not the host process's (D8). A pass-through embedder reads it through `core::Environment` (`core/Environment.hpp`, existing). |
| `wasi:cli/environment#get-arguments` | host-only (P14) | P14 | Embedder configuration (D8). |
| `wasi:cli/environment#get-initial-cwd` | host-only (P14) | P14 | A guest path chosen by the embedder; no OS call. |
| `wasi:cli/exit#exit` | host-only (P14) | P14 | Unwinds the guest instance; never the host process (D8). |
| `wasi:cli/exit#exit-with-code` | host-only (P14) | P14 | As `exit`, with the code. |
| `wasi:cli/run#run` | host-only (P14) | P14 | An export the guest implements and the host calls; core-cpp serves nothing. |
| `wasi:cli/stdin#read-via-stream` | `net::openStandardStreams(…).input` → `IInputStream::read(maxBytes)` (`core/net/StandardStreams.hpp`) | 11 | `InputEnd::Reached` ends the stream. Pollable or offloaded per `classifyStreamHandle` (R13, R14). |
| `wasi:cli/stdout#write-via-stream` | `net::openStandardStreams(…).output` → `IOutputStream::write(bytes)` | 11 | |
| `wasi:cli/stderr#write-via-stream` | `net::openStandardStreams(…).error` → `IOutputStream::write(bytes)` | 11 | |
| `wasi:cli/terminal-stdin#get-terminal-stdin` | `platform::isTerminal(handles.input)` (`core/platform/Types.hpp`), `net::processStandardHandles()` | existing, 11 | `some` when it is a terminal; the `terminal-input` resource itself has no methods. |
| `wasi:cli/terminal-stdout#get-terminal-stdout` | `platform::isTerminal(handles.output)` | existing, 11 | |
| `wasi:cli/terminal-stderr#get-terminal-stderr` | `platform::isTerminal(handles.error)` | existing, 11 | |

## wasi:http (37)

| WIT function | core-cpp API (symbol, header) | Task | Note |
|---|---|---|---|
| `wasi:http/types#fields.constructor` | `http::Fields` (`core/http/Message.hpp`) | 14 | |
| `wasi:http/types#fields.from-list` | `http::Fields::append` per entry | 14 | First refusal → `header-error`. |
| `wasi:http/types#fields.get` | `http::Fields::get(name)` | 14 | Case-insensitive. |
| `wasi:http/types#fields.has` | `http::Fields::get(name)` non-empty | 14 | |
| `wasi:http/types#fields.set` | `http::Fields::erase(name)` then `append` per value | 14 | P14 validates all values before erasing. |
| `wasi:http/types#fields.delete` | `http::Fields::erase(name)` | 14 | |
| `wasi:http/types#fields.get-and-delete` | `http::Fields::get` then `erase` | 14 | |
| `wasi:http/types#fields.append` | `http::Fields::append(name, value)` | 14 | |
| `wasi:http/types#fields.copy-all` | `http::Fields::entries()` | 14 | |
| `wasi:http/types#fields.clone` | `http::Fields` copy | 14 | The copy is mutable (P14 tracks immutability). |
| `wasi:http/types#request.new` | `http::OutgoingRequest` (`core/http/HttpClient.hpp`) with `RequestHead` and an `IBodySource` (`core/http/Body.hpp`) | 14, 15, 16 | P14 adapts the guest `contents` stream and `trailers` future into an `IBodySource` (`TrailerIntent::Possible`). The returned future is the `HttpResult<void>` of `Connection::writeBody` inside `HttpClient::send`. |
| `wasi:http/types#request.get-method` | `http::Method::text()` | 14 | P14 maps the token to the WIT `method` variant. |
| `wasi:http/types#request.set-method` | `http::Method::parse(token)` | 14 | |
| `wasi:http/types#request.get-path-with-query` | `http::RequestTarget` (origin-form) | 14 | |
| `wasi:http/types#request.set-path-with-query` | `http::RequestTarget::parse(target)` | 14 | |
| `wasi:http/types#request.get-scheme` | `http::Origin::scheme` (`core/http/HttpClient.hpp`) | 16 | |
| `wasi:http/types#request.set-scheme` | `http::Scheme { Http, Https }` | 16 | WIT `other(string)` has no `Scheme`; P14 keeps it and `send` answers `HTTP-protocol-error`. |
| `wasi:http/types#request.get-authority` | `http::Origin::host`, `Origin::port` | 16 | |
| `wasi:http/types#request.set-authority` | `http::RequestTarget::parse` (authority-form) → `Origin` | 14, 16 | Validation only; P14 keeps the value. |
| `wasi:http/types#request.get-options` | host-only (P14) | P14 | Returns the guest-held `request-options` resource; no OS resource. |
| `wasi:http/types#request.get-headers` | `http::RequestHead::fields` | 14 | Immutable view (P14 policy). |
| `wasi:http/types#request.consume-body` | `http::IncomingRequest::body` → `IBodyReader::read`, `IBodyReader::trailers` (`core/http/HttpServer.hpp`, `core/http/Body.hpp`) | 15, 18 | For a guest-created request, P14 hands back its own body source. |
| `wasi:http/types#request-options.constructor` | `http::HttpTimeouts` (`core/http/HttpClient.hpp`) | 16 | |
| `wasi:http/types#request-options.get-connect-timeout` | `http::HttpTimeouts::connect` | 16 | Zero = none (R31) ↔ WIT `none`. |
| `wasi:http/types#request-options.set-connect-timeout` | `http::HttpTimeouts::connect` | 16 | Passed per request as `OutgoingRequest::timeouts`. Also bounds the TLS handshake (wasmtime does not), so up to 2× before the first request byte. A resolve that runs out of it is `ConnectionTimeout`, never `DNS-timeout`: `IConnector` does not tell the two apart. |
| `wasi:http/types#request-options.get-first-byte-timeout` | `http::HttpTimeouts::firstByte` | 16 | Ruling (T16 fix round 1): wasmtime's meaning. The timer starts with the exchange and the upload counts toward it, so P14 needs no adjustment; a later knob if a guest needs a timeout from the body's end. |
| `wasi:http/types#request-options.set-first-byte-timeout` | `http::HttpTimeouts::firstByte` | 16 | |
| `wasi:http/types#request-options.get-between-bytes-timeout` | `http::HttpTimeouts::betweenBytes` | 16 | |
| `wasi:http/types#request-options.set-between-bytes-timeout` | `http::HttpTimeouts::betweenBytes` | 16 | |
| `wasi:http/types#request-options.clone` | `http::HttpTimeouts` copy | 16 | |
| `wasi:http/types#response.new` | `http::OutgoingResponse` with `ResponseHead` and an `IBodySource` (`core/http/HttpServer.hpp`, `core/http/Body.hpp`) | 14, 15, 18 | As `request.new`; the returned future is the `writeBody` result inside `serveHttpConnection`. |
| `wasi:http/types#response.get-status-code` | `http::ResponseHead::status` | 14 | |
| `wasi:http/types#response.set-status-code` | `http::ResponseHead::status` | 14 | Range check (100–999 per RFC 9110 syntax) is P14's. |
| `wasi:http/types#response.get-headers` | `http::ResponseHead::fields` | 14 | Immutable view (P14 policy). |
| `wasi:http/types#response.consume-body` | `http::IncomingResponse::body` → `IBodyReader::read`, `IBodyReader::trailers` | 15, 16, 17 | Re-pooled at `BodyEnd::Reached` (Task 17). |
| `wasi:http/handler#handle` | `http::IHttpHandler::handle`, driven by `http::serveHttp` / `serveHttpConnection` (`core/http/HttpServer.hpp`) | 18 | The `service` world exports it: P14 implements `IHttpHandler` by calling the guest. As an import (`middleware` world) it is component composition, host-only (P14). |
| `wasi:http/client#send` | `http::HttpClient::send(OutgoingRequest)` → `IncomingResponse` | 12, 13, 16, 17 | TLS through `ITlsContext::wrapClient` with `TlsPeer{host}` (D6). |

## wasi:clocks (9)

| WIT function | core-cpp API (symbol, header) | Task | Note |
|---|---|---|---|
| `wasi:clocks/monotonic-clock#now` | `core::IClock::now()` (`core/Clock.hpp`), as `net::EventLoop::clock()` | existing | P14 converts `SteadyTimePoint` to ns `mark`. |
| `wasi:clocks/monotonic-clock#get-resolution` | host-only (P14) | P14 | A constant: `SteadyClock`'s period. No OS call. |
| `wasi:clocks/monotonic-clock#wait-until` | `net::EventLoop::sleepUntil(SteadyTimePoint)` (`core/net/EventLoop.hpp`) | existing | |
| `wasi:clocks/monotonic-clock#wait-for` | `net::EventLoop::sleepUntil(clock().now() + duration)` | existing | |
| `wasi:clocks/system-clock#now` | `platform::IWallClock::now()` (`core/platform/Clock.hpp`) | existing | P14 splits into `instant { seconds, nanoseconds }`. |
| `wasi:clocks/system-clock#get-resolution` | host-only (P14) | P14 | A constant: `std::chrono::system_clock`'s period. |
| `wasi:clocks/timezone#iana-id` | **GAP** | – | GAP: the plan has no time-zone seam (D8 maps clocks to `IClock`/`IWallClock` only, and `wasi:clocks/timezone` is not in its table); core-cpp has no zone API. Needs an injected interface over the OS zone database. |
| `wasi:clocks/timezone#utc-offset` | **GAP** | – | GAP: as `iana-id`. |
| `wasi:clocks/timezone#to-debug-string` | **GAP** | – | GAP: as `iana-id`. |

## wasi:random (5)

| WIT function | core-cpp API (symbol, header) | Task | Note |
|---|---|---|---|
| `wasi:random/random#get-random-bytes` | `core::IRandom::fill(span)`, `core::systemRandom()` (`core/Random.hpp`) | existing | `max-len` clamped by P14 (D3). |
| `wasi:random/random#get-random-u64` | `core::IRandom::fill` over 8 bytes | existing | |
| `wasi:random/insecure#get-insecure-random-bytes` | `core::IRandom::fill` | existing | P14 may inject a faster `IRandom`; the secure one also satisfies the contract. |
| `wasi:random/insecure#get-insecure-random-u64` | `core::IRandom::fill` over 8 bytes | existing | |
| `wasi:random/insecure-seed#get-insecure-seed` | `core::IRandom::fill` over 16 bytes | existing | Drawn once per instance by P14. |

## Error enums

Each WIT error case → the core-cpp code(s) that produce it. "P14 policy" means the host decides it
from its own state or arguments, or from `systemCode`, with no dedicated core-cpp code.

### `wasi:filesystem/types` `error-code` → `fs::FsErrorCode` (Task 1)

| WIT case | core-cpp | | WIT case | core-cpp |
|---|---|---|---|---|
| `access` | `Access` | | `name-too-long` | `NameTooLong` |
| `already` | `Already` | | `no-device` | `NoDevice` |
| `bad-descriptor` | `BadDescriptor` | | `no-entry` | `NoEntry` |
| `busy` | `Busy` | | `no-lock` | `NoLock` |
| `deadlock` | `Deadlock` | | `insufficient-memory` | `InsufficientMemory` |
| `quota` | `Quota` | | `insufficient-space` | `InsufficientSpace` |
| `exist` | `Exist` | | `not-directory` | `NotDirectory` |
| `file-too-large` | `FileTooLarge` | | `not-empty` | `NotEmpty` |
| `illegal-byte-sequence` | `IllegalByteSequence` | | `not-recoverable` | `NotRecoverable` |
| `in-progress` | `InProgress` | | `unsupported` | `Unsupported` |
| `interrupted` | `Interrupted` | | `no-tty` | `NoTty` |
| `invalid` | `Invalid` | | `no-such-device` | `NoSuchDevice` |
| `io` | `Io` (also every unknown system code) | | `overflow` | `Overflow` |
| `is-directory` | `IsDirectory` | | `not-permitted` | `NotPermitted` |
| `loop` | `Loop` | | `pipe` | `Pipe` |
| `too-many-links` | `TooManyLinks` | | `read-only` | `ReadOnly` |
| `message-size` | `MessageSize` | | `invalid-seek` | `InvalidSeek` |
| `text-file-busy` | `TextFileBusy` | | `cross-device` | `CrossDevice` |
| `other(option<string>)` | `WouldBlock` (no WIT case of its own) → `other("would-block")`; P14 policy | | | |

36 named cases map one-to-one; `FsErrorCode::WouldBlock` is the one core-cpp code without a named
WIT case. The WIT `descriptor-type` variant's `other(option<string>)` is `DescriptorType::Unknown`.

### `wasi:sockets/types` `error-code` → `net::NetErrorCode` (existing, Task 6)

| WIT case | core-cpp | Note |
|---|---|---|
| `access-denied` | `PermissionDenied` | Also P14 policy: an allow-list refusal. |
| `not-supported` | `Unsupported` | |
| `invalid-argument` | P14 policy | core-cpp has no `Invalid` (R15). P14 validates arguments (family mismatch, port 0 on connect, zero backlog, zero hop limit) before calling. |
| `out-of-memory` | `ResourceExhausted` | |
| `timeout` | `Timeout` | |
| `invalid-state` | `BadHandle` | R15: connect-after-connect, `receive` on an unbound UDP socket. Also P14 policy for states it tracks (`disconnect` while unconnected, `listen` after `connect`). |
| `address-not-bindable` | `AddressNotAvail` | |
| `address-in-use` | `AddressInUse` | |
| `remote-unreachable` | `HostUnreach` | |
| `connection-refused` | `ConnRefused` | |
| `connection-broken` | P14 policy | `SystemError` with `systemCode` `EPIPE`/`WSAESHUTDOWN`; no dedicated code. |
| `connection-reset` | `ConnReset` | |
| `connection-aborted` | P14 policy | `SystemError` with `systemCode` `ECONNABORTED`/`WSAECONNABORTED`; no dedicated code. |
| `datagram-too-large` | `MessageTooLarge` | |
| `other(option<string>)` | `SystemError`, `AddressError`, `Cancelled` | `Eof` is the end of a stream, not an error; `WouldBlock` never leaves core-cpp; `Ok` and `Last` are not codes. |

### `wasi:sockets/ip-name-lookup` `error-code` → `net::NetErrorCode` (Task 6)

| WIT case | core-cpp | Note |
|---|---|---|
| `access-denied` | `PermissionDenied`; P14 policy | Allow-list refusal is P14's. |
| `invalid-argument` | P14 policy | Syntactically invalid names (and, until IDNA lands, non-ASCII names) are refused by P14. |
| `name-unresolvable` | `NameNotFound` | Task 6 (`EAI_NONAME`, `EAI_NODATA`, `EAI_ADDRFAMILY`). |
| `temporary-resolver-failure` | `ResolverTemporaryFailure` | Task 6 (`EAI_AGAIN`). |
| `permanent-resolver-failure` | `AddressError` | `EAI_FAIL` and the default classification of `resolveClassified`. |
| `other(option<string>)` | `SystemError`, `ResourceExhausted` | |

### `wasi:cli/types` `error-code` (stdio) → `net::NetErrorCode` (Task 11)

| WIT case | core-cpp | Note |
|---|---|---|
| `io` | `SystemError`, `BadHandle`, `ResourceExhausted` | |
| `illegal-byte-sequence` | P14 policy | core-cpp streams move bytes and never decode. |
| `pipe` | P14 policy | `SystemError` with `systemCode` `EPIPE`/`ERROR_BROKEN_PIPE`/`ERROR_NO_DATA`; no dedicated code. |

### `wasi:http/types` `error-code` → `http::HttpErrorCode` (Task 14)

Payload types are the pinned WIT's; the `HttpError` field is Task 14's after R26.

| WIT case | WIT payload | core-cpp code | `HttpError` payload field |
|---|---|---|---|
| `DNS-timeout` | – | `DnsTimeout` | |
| `DNS-error` | `DNS-error-payload { rcode: option<string>, info-code: option<u16> }` | `DnsError` | `dnsRcode: std::optional<std::string>`, `dnsInfoCode: std::optional<std::uint16_t>` (R26) |
| `destination-not-found` | – | `DestinationNotFound` | |
| `destination-unavailable` | – | `DestinationUnavailable` | |
| `destination-IP-prohibited` | – | `DestinationIpProhibited` | |
| `destination-IP-unroutable` | – | `DestinationIpUnroutable` | |
| `connection-refused` | – | `ConnectionRefused` | |
| `connection-terminated` | – | `ConnectionTerminated` | |
| `connection-timeout` | – | `ConnectionTimeout` | |
| `connection-read-timeout` | – | `ConnectionReadTimeout` | |
| `connection-write-timeout` | – | `ConnectionWriteTimeout` | |
| `connection-limit-reached` | – | `ConnectionLimitReached` | |
| `TLS-protocol-error` | – | `TlsProtocolError` | |
| `TLS-certificate-error` | – | `TlsCertificateError` | |
| `TLS-alert-received` | `TLS-alert-received-payload { alert-id: option<u8>, alert-message: option<string> }` | `TlsAlertReceived` | `tls: std::optional<net::TlsFailure>` (`alert: std::optional<std::uint8_t>`, `message: std::string`; empty → `none`) |
| `HTTP-request-denied` | – | `RequestDenied` | |
| `HTTP-request-length-required` | – | `RequestLengthRequired` | |
| `HTTP-request-body-size` | `option<u64>` | `RequestBodySize` | `size: std::optional<std::uint64_t>` |
| `HTTP-request-method-invalid` | – | `RequestMethodInvalid` | |
| `HTTP-request-URI-invalid` | – | `RequestUriInvalid` | |
| `HTTP-request-URI-too-long` | – | `RequestUriTooLong` | |
| `HTTP-request-header-section-size` | `option<u32>` | `RequestHeaderSectionSize` | `size` (narrowed to u32 by P14) |
| `HTTP-request-header-size` | `option<field-size-payload>` | `RequestHeaderSize` | `fieldName`, `size` |
| `HTTP-request-trailer-section-size` | `option<u32>` | `RequestTrailerSectionSize` | `size` |
| `HTTP-request-trailer-size` | `field-size-payload` | `RequestTrailerSize` | `fieldName`, `size` |
| `HTTP-response-incomplete` | – | `ResponseIncomplete` | |
| `HTTP-response-header-section-size` | `option<u32>` | `ResponseHeaderSectionSize` | `size` |
| `HTTP-response-header-size` | `field-size-payload` | `ResponseHeaderSize` | `fieldName`, `size` |
| `HTTP-response-body-size` | `option<u64>` | `ResponseBodySize` | `size` |
| `HTTP-response-trailer-section-size` | `option<u32>` | `ResponseTrailerSectionSize` | `size` |
| `HTTP-response-trailer-size` | `field-size-payload` | `ResponseTrailerSize` | `fieldName`, `size` |
| `HTTP-response-transfer-coding` | `option<string>` | `ResponseTransferCoding` | `coding: std::optional<std::string>` |
| `HTTP-response-content-coding` | `option<string>` | `ResponseContentCoding` | `coding` |
| `HTTP-response-timeout` | – | `ResponseTimeout` | |
| `HTTP-upgrade-failed` | – | `UpgradeFailed` | |
| `HTTP-protocol-error` | – | `ProtocolError` | |
| `loop-detected` | – | `LoopDetected` | |
| `configuration-error` | – | `ConfigurationError` | |
| `internal-error` | `option<string>` | `InternalError` | `detail: std::string` (empty → `none`) |

39 cases, one-to-one with `HttpErrorCode` below `Last`. `field-size-payload` is
`{ field-name: option<string>, field-size: option<u32> }`; `HttpError::size` is
`std::optional<std::uint64_t>`, so P14 narrows the u32 cases. `DestinationIpProhibited` is also P14
policy (its allow-list).

### `wasi:http/types` `header-error`

| WIT case | core-cpp | Note |
|---|---|---|
| `invalid-syntax` | `http::Fields::append` refusal (Task 14) | Not a token, or CR/LF/NUL/edge whitespace in the value. |
| `forbidden` | `http::isFramingField(name)` (Task 14); P14 policy | `Connection` refuses framing fields itself (D7); P14 refuses them at the `fields` API and may forbid more. |
| `immutable` | P14 policy | Mutability is resource state P14 keeps. |
| `size-exceeded` | P14 policy | P14 bounds a `fields` by its `HttpLimits` values (`maxHeadBytes`, `maxFieldBytes`). |
| `other(option<string>)` | P14 policy | |

### `wasi:http/types` `request-options-error`

| WIT case | core-cpp | Note |
|---|---|---|
| `not-supported` | P14 policy | E.g. a timeout P14 cannot honour on that request. |
| `immutable` | P14 policy | Resource state. |
| `other(option<string>)` | P14 policy | |

## Gaps

| Row(s) | What the plan lacks |
|---|---|
| Time zone: `iana-id`, `utc-offset`, `to-debug-string` of `wasi:clocks/timezone` | A time-zone seam: no P13 task, no core-cpp API; D8's clocks row does not list `timezone`. |
| Name lookup (partial): `resolve-addresses` of `wasi:sockets/ip-name-lookup` | IDNA (Unicode → ASCII) conversion of the name, which the WIT requires. Everything else is mapped. |

## Mechanical check

Run in the WIT checkout (`proposals/`) of the pin above; `MAP` is this file.

Only table rows whose first cell starts with `` `wasi: `` are function rows; the error and gap
tables never start that way.

**R27 form: bare names, as a multiset.**

```sh
diff <( (grep -hoE '^\s+[a-z0-9-]+: (static )?(async )?func' */wit/*.wit | sed -E 's/^\s+//; s/:.*//'
         grep -hoE '^\s+constructor\(' */wit/*.wit | sed -E 's/^\s+//; s/\(//') | sort) \
     <(grep -oE '^\| `wasi:[^`]+`' "$MAP" | sed -E 's/.*[#.]//; s/`$//' | sort)
```

Output (exit status 0):

```
```

**Qualified form** (`<package>/<interface>#[<resource>.]<function>`, so a row filed under the wrong
interface or resource also fails). `witfuncs.awk` tracks the proposal directory, `interface` and
`resource` blocks and prints each `func`/`constructor` qualified:

```sh
diff <(awk -f witfuncs.awk */wit/*.wit | sort) \
     <(grep -oE '^\| `wasi:[^`]+`' "$MAP" | tr -d '|` ' | sort)
```

Output (exit status 0):

```
```

```awk
# witfuncs.awk
FNR == 1 { split(FILENAME, p, "/"); pkg = "wasi:" p[1]; iface = ""; res = ""; depth = 0 }
{
    line = $0
    sub(/\/\/.*/, "", line)
    before = depth
    if (match(line, /^[[:space:]]*interface [a-z0-9-]+[[:space:]]*\{/)) {
        split(substr(line, RSTART, RLENGTH), w, /[[:space:]{]+/); iface = (w[1] == "" ? w[3] : w[2]); ifDepth = before
    }
    if (match(line, /^[[:space:]]*resource [a-z0-9-]+[[:space:]]*\{/)) {
        split(substr(line, RSTART, RLENGTH), w, /[[:space:]{]+/); res = (w[1] == "" ? w[3] : w[2]); resDepth = before
    }
    if (match(line, /^[[:space:]]+[a-z0-9-]+: (static )?(async )?func/)) {
        name = substr(line, RSTART, RLENGTH); sub(/^[[:space:]]+/, "", name); sub(/:.*/, "", name)
        print pkg "/" iface "#" (res != "" ? res "." : "") name
    }
    if (match(line, /^[[:space:]]+constructor\(/)) print pkg "/" iface "#" (res != "" ? res "." : "") "constructor"
    depth += gsub(/\{/, "{", line) - gsub(/\}/, "}", line)
    if (res != "" && depth <= resDepth) res = ""
    if (iface != "" && depth <= ifDepth) iface = ""
}
```

## Notes from P13 Task 8's review (2026-11-26)

- **get-remote-address after a reset or full close:** Linux `getpeername` answers `ENOTCONN` once the socket reaches TCP_CLOSE (after an RST, and after `shutdownWrite` + EOF); core-cpp classifies it as `SystemError`. P14 policy row: `SystemError` with `ENOTCONN`/`WSAENOTCONN` → `invalid-state` (not `other`). core-cpp does not cache the peer (wasmtime calls `peer_addr()` each time too).
- **Flow info byte order:** core-cpp's `IpSocketAddress` follows RFC 3493 (`htonl`/`ntohl` on `sin6_flowinfo`); Rust std, hence wasmtime, passes it through raw. Only a non-zero flow label differs. P14 keeps the RFC convention and documents the divergence; a conformance test comparing flow info against wasmtime must expect it.
- **udp-socket.send on a connected socket (from P13 Task 10's review):** core-cpp now answers a connected socket sending to another address with `AddressError` (→ `other`); P14 must check "connected and `to` ≠ remote" itself before calling, to answer WASI's `invalid-argument`. Disconnect on an unconnected socket is `BadHandle` → `invalid-state` (done in core-cpp). core-cpp allows one outstanding receive and one send per socket — P14 serialises.
