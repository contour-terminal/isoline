// SPDX-License-Identifier: Apache-2.0
// `isoline debug`, whole: the verb, its threads, the session and the programs `run` runs, before a client in
// this process. What the session does with a program is isoline_dap_test's.
#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cli/DebugStreams.hpp>
#include <isoline/cli/HandleStream.hpp>
#include <isoline/cli/Host.hpp>
#include <isoline/cli/LaunchArguments.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/ClientChannel.hpp>
#include <isoline/cli/testing/DebugClient.hpp>
#include <isoline/cli/testing/ThreadedComponents.hpp>
#include <isoline/cli/testing/ToolWorld.hpp>
#include <isoline/dap/ByteStream.hpp>
#include <isoline/dap/testing/MemoryStream.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/json/Writer.hpp>
#include <isoline/testing/JoiningThread.hpp>

using Catch::Matchers::ContainsSubstring;
using isoline::cli::debugVerb;
using isoline::cli::ExitCode;
using isoline::cli::VerbArguments;
using isoline::cli::VerbOption;
using isoline::cli::testing::DebugClient;
using isoline::cli::testing::ToolWorld;
using isoline::dap::testing::MemoryStream;
namespace json = isoline::json;

namespace
{

/// How long a message may take, on a busy machine under a sanitizer.
constexpr auto Bound = std::chrono::seconds { 60 };

/// The SDK's program of tests/debug-components.
constexpr auto Command = std::string_view { ISOLINE_SOURCE_DIR "/tests/debug-components/command-o0-v4.wasm" };

/// A stream the verb owns over one the case does.
class BorrowedStream final: public isoline::dap::IByteStream
{
  public:
    explicit BorrowedStream(isoline::dap::IByteStream& stream) noexcept: _stream { &stream } {}

    [[nodiscard]] std::expected<std::size_t, isoline::dap::StreamError> read(
        std::span<std::byte> into) override
    {
        return _stream->read(into);
    }
    [[nodiscard]] std::expected<void, isoline::dap::StreamError> write(
        std::span<std::byte const> from) override
    {
        return _stream->write(from);
    }
    void close() noexcept override { _stream->close(); }

  private:
    isoline::dap::IByteStream* _stream;
};

/// The verb on a thread of its own, which is its loop's, in a world whose files the case set up.
class Server
{
  public:
    /// @param world The tool's. @param client The verb's client. @param arguments The verb's.
    Server(ToolWorld& world, isoline::dap::IByteStream& client, VerbArguments arguments = noArguments()):
        _world { &world }, _client { &client }
    {
        world.environment.debugClient = [&client] {
            return std::make_unique<BorrowedStream>(client);
        };
        _thread = isoline::testing::JoiningThread { [this, &world, arguments = std::move(arguments)] {
            _code = world.runtime.run(debugVerb(world.context(), arguments));
        } };
    }

    Server(Server const&) = delete;
    Server(Server&&) = delete;
    Server& operator=(Server const&) = delete;
    Server& operator=(Server&&) = delete;

    /// Hangs up, where the case has not, and waits for the verb. A case that fails shows what the verb said.
    ~Server()
    {
        _client->close();
        _thread = {};
        if (std::uncaught_exceptions() > 0)
            UNSCOPED_INFO("the verb exits with " << static_cast<int>(_code.value_or(ExitCode { 255 }))
                                                 << " and says: " << _world->diagnostics.str());
    }

    /// Waits for the verb.
    /// @return What it exits with.
    [[nodiscard]] ExitCode join()
    {
        _thread = {};
        return _code.value();
    }

    static VerbArguments noArguments() { return { .input = {}, .options = {}, .trailing = {} }; }

  private:
    ToolWorld* _world;
    isoline::dap::IByteStream* _client;
    std::optional<ExitCode> _code {};
    isoline::testing::JoiningThread _thread {};
};

/// The client's side of @p stream.
[[nodiscard]] DebugClient clientOf(MemoryStream& stream)
{
    return DebugClient { { .send = [&stream](std::string_view bytes) { stream.send(bytes); },
                           .receive = [&stream] { return stream.awaitWritten(Bound); } } };
}

/// Adds the file @p from of the host as @p path.
void addFile(ToolWorld& world, std::string const& path, std::string_view from)
{
    auto file = std::ifstream { std::string { from }, std::ios::binary };
    world.files.add(path, std::string { std::istreambuf_iterator<char> { file }, {} });
}

/// The text of a file of the tool's file system.
[[nodiscard]] std::string fileText(ToolWorld& world, std::string path)
{
    return world.runtime.run(
        [](core::fs::IDescriptorFileSystem* files, std::string from) -> core::async::Task<std::string> {
            auto stream = co_await isoline::cli::openInputFile(files, std::move(from));
            if (!stream)
                co_return stream.error();
            auto text = std::string {};
            for (auto read = co_await (*stream)->read(4096); read && !read->bytes.empty();
                 read = co_await (*stream)->read(4096))
                text.append(reinterpret_cast<char const*>(read->bytes.data()), read->bytes.size());
            co_return text;
        }(&world.fileSystem, std::move(path)));
}

/// Debugs a program that nobody stops.
[[nodiscard]] DebugClient::End debugged(ToolWorld& world, json::Object launch)
{
    auto stream = MemoryStream {};
    auto server = Server { world, stream };
    auto client = clientOf(stream);
    static_cast<void>(client.launch(std::move(launch)));
    // A trap ends the program, as under `run`, where nobody asks to see it.
    CHECK(client.asks("setExceptionBreakpoints", json::Object { { "filters", json::Array {} } }));
    auto end = client.runToEnd();
    CHECK(server.join() == ExitCode::Success);
    return end;
}

/// What a launch that fails tells the person.
[[nodiscard]] std::string refusal(ToolWorld& world, json::Object launch)
{
    auto stream = MemoryStream {};
    auto server = Server { world, stream };
    auto client = clientOf(stream);
    client.initialize();
    auto const answer = client.ask("launch", std::move(launch));
    CHECK_FALSE(answer["success"].isTrue());
    static_cast<void>(client.event("terminated"));
    static_cast<void>(client.ask("disconnect"));
    CHECK(server.join() == ExitCode::Success);
    return json::write(answer);
}

/// `isoline run` of a program on the interpreter.
/// @param input Its path. @param invoke `--invoke`; none: not given. @param trailing Its arguments.
/// @return What it exits with; what it prints is the world's.
[[nodiscard]] ExitCode ran(ToolWorld& world,
                           std::string_view input,
                           std::optional<std::string> invoke,
                           std::vector<std::string> trailing)
{
    auto arguments =
        VerbArguments { .input = std::string { input }, .options = {}, .trailing = std::move(trailing) };
    arguments.options[static_cast<std::size_t>(VerbOption::Engine)] = "interpreter";
    arguments.options[static_cast<std::size_t>(VerbOption::Invoke)] = std::move(invoke);
    return world.runtime.run(isoline::cli::runVerb(world.context(), std::move(arguments)));
}

/// The launch keys that let a guest connect to itself.
constexpr auto NetworkKeys = std::to_array<std::string_view>({ "allowBind", "allowListen", "allowConnect" });

constexpr auto Arithmetic = std::string_view { R"((module
  (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))
  (func $inner unreachable)
  (func (export "fails") (call $inner))
  (func (export "divides") (param i32) (result i32) (i32.div_s (i32.const 1) (local.get 0)))
  (func $deep (export "deep") (call $deep))))" };

/// Its results differ with how it is run.
constexpr auto Effects = std::string_view { R"((module
  (memory 1 1 shared)
  (func (export "_start"))
  (func (export "results") (result i32) (i32.const 7))
  (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))
  (func (export "loops") (local $left i32)
    (local.set $left (i32.const 1000))
    (loop $again
      (br_if $again (local.tee $left (i32.sub (local.get $left) (i32.const 1))))))))" };

/// A command that exits with what it was granted: a variable counts 1, a directory 8, a working directory 32
/// and an argument 64.
constexpr auto Grants = std::string_view { R"((component
  (import "wasi:cli/environment@0.3.2" (instance $environment
    (export "get-environment" (func (result (list (tuple string string)))))
    (export "get-arguments" (func (result (list string))))
    (export "get-initial-cwd" (func (result (option string))))))
  (import "wasi:cli/exit@0.3.2" (instance $exit
    (export "exit-with-code" (func (param "status-code" u8)))))
  (import "wasi:filesystem/types@0.3.2" (instance $types (export "descriptor" (type $d (sub resource)))))
  (alias export $types "descriptor" (type $descriptor))
  (import "wasi:filesystem/preopens@0.3.2" (instance $preopens
    (export "descriptor" (type $pd (eq $descriptor)))
    (export "get-directories" (func (result (list (tuple (own $pd) string)))))))
  (alias export $environment "get-environment" (func $variables))
  (alias export $environment "get-arguments" (func $arguments))
  (alias export $environment "get-initial-cwd" (func $cwd))
  (alias export $exit "exit-with-code" (func $end))
  (alias export $preopens "get-directories" (func $directories))
  (core module $libc
    (memory (export "mem") 1)
    (global $next (mut i32) (i32.const 1024))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
      (global.set $next (i32.add (local.get $at) (local.get 3)))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $variables-l (canon lower (func $variables) (memory $mem) (realloc $realloc)))
  (core func $arguments-l (canon lower (func $arguments) (memory $mem) (realloc $realloc)))
  (core func $cwd-l (canon lower (func $cwd) (memory $mem) (realloc $realloc)))
  (core func $directories-l (canon lower (func $directories) (memory $mem) (realloc $realloc)))
  (core func $end-l (canon lower (func $end)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "variables" (func $variables (param i32)))
    (import "" "arguments" (func $arguments (param i32)))
    (import "" "cwd" (func $cwd (param i32)))
    (import "" "directories" (func $directories (param i32)))
    (import "" "end" (func $end (param i32)))
    (func (export "run")
      (call $variables (i32.const 0))
      (call $directories (i32.const 16))
      (call $cwd (i32.const 32))
      (call $arguments (i32.const 48))
      (call $end (i32.add
        (i32.add (i32.load (i32.const 4)) (i32.mul (i32.const 8) (i32.load (i32.const 20))))
        (i32.add (i32.mul (i32.const 32) (i32.load8_u (i32.const 32)))
                 (i32.mul (i32.const 64) (i32.load (i32.const 52))))))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "variables" (func $variables-l))
    (export "arguments" (func $arguments-l))
    (export "cwd" (func $cwd-l))
    (export "directories" (func $directories-l))
    (export "end" (func $end-l))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))" };

/// A command that binds a socket of the loopback, listens on it and connects another one to it. It exits with
/// the first of the three that it may not do, counted from 1, and with 0 where the connection stands.
constexpr auto Connecting = std::string_view { R"((component
  (type $ec (variant (case "access-denied") (case "not-supported") (case "invalid-argument")
    (case "out-of-memory") (case "timeout") (case "invalid-state") (case "address-not-bindable")
    (case "address-in-use") (case "remote-unreachable") (case "connection-refused") (case "connection-broken")
    (case "connection-reset") (case "connection-aborted") (case "datagram-too-large")
    (case "other" (option string))))
  (type $v4 (record (field "port" u16) (field "address" (tuple u8 u8 u8 u8))))
  (type $v6 (record (field "port" u16) (field "flow-info" u32)
    (field "address" (tuple u16 u16 u16 u16 u16 u16 u16 u16)) (field "scope-id" u32)))
  (type $family (enum "ipv4" "ipv6"))
  (import "wasi:sockets/types@0.3.2" (instance $types
    (export "tcp-socket" (type $tcp (sub resource)))
    (export "error-code" (type $e (eq $ec)))
    (export "ip-address-family" (type $f (eq $family)))
    (export "ipv4-socket-address" (type $a4 (eq $v4)))
    (export "ipv6-socket-address" (type $a6 (eq $v6)))
    (type $either (variant (case "ipv4" $a4) (case "ipv6" $a6)))
    (export "ip-socket-address" (type $a (eq $either)))
    (export "[static]tcp-socket.create"
      (func (param "address-family" $f) (result (result (own $tcp) (error $e)))))
    (export "[method]tcp-socket.bind"
      (func (param "self" (borrow $tcp)) (param "local-address" $a) (result (result (error $e)))))
    (export "[method]tcp-socket.listen"
      (func (param "self" (borrow $tcp)) (result (result (stream (own $tcp)) (error $e)))))
    (export "[method]tcp-socket.connect"
      (func async (param "self" (borrow $tcp)) (param "remote-address" $a) (result (result (error $e)))))
    (export "[method]tcp-socket.get-local-address"
      (func (param "self" (borrow $tcp)) (result (result $a (error $e)))))))
  (import "wasi:cli/exit@0.3.2" (instance $exit
    (export "exit-with-code" (func (param "status-code" u8)))))
  (alias export $types "[static]tcp-socket.create" (func $create))
  (alias export $types "[method]tcp-socket.bind" (func $bind))
  (alias export $types "[method]tcp-socket.listen" (func $listen))
  (alias export $types "[method]tcp-socket.connect" (func $connect))
  (alias export $types "[method]tcp-socket.get-local-address" (func $local))
  (alias export $exit "exit-with-code" (func $end))
  (core module $libc
    (memory (export "mem") 1)
    (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 1024)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $create-l (canon lower (func $create) (memory $mem) (realloc $realloc)))
  (core func $bind-l (canon lower (func $bind) (memory $mem) (realloc $realloc)))
  (core func $listen-l (canon lower (func $listen) (memory $mem) (realloc $realloc)))
  (core func $connect-l (canon lower (func $connect) (memory $mem) (realloc $realloc)))
  (core func $local-l (canon lower (func $local) (memory $mem) (realloc $realloc)))
  (core func $end-l (canon lower (func $end)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "create" (func $create (param i32 i32)))
    (import "" "bind" (func $bind (param i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32)))
    (import "" "listen" (func $listen (param i32 i32)))
    (import "" "connect" (func $connect (param i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32)))
    (import "" "local" (func $local (param i32 i32)))
    (import "" "end" (func $end (param i32)))
    ;; Every result is written to address 0: a byte that is 1 for an error, and behind it, at 4, the value.
    (func $check (param $step i32)
      (if (i32.load8_u (i32.const 0)) (then (call $end (local.get $step)))))
    (func $socket (result i32)
      (call $create (i32.const 0) (i32.const 0))
      (call $check (i32.const 9))
      (i32.load (i32.const 4)))
    (func (export "run") (local $server i32) (local $port i32)
      (local.set $server (call $socket))
      (call $bind (local.get $server) (i32.const 0) (local.get $port) (i32.const 127) (i32.const 0) (i32.const 0) (i32.const 1)
        (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0))
      (call $check (i32.const 1))
      (call $listen (local.get $server) (i32.const 0))
      (call $check (i32.const 2))
      (call $local (local.get $server) (i32.const 0))
      (call $check (i32.const 9))
      (local.set $port (i32.load16_u (i32.const 8)))
      (call $connect (call $socket) (i32.const 0) (local.get $port) (i32.const 127) (i32.const 0) (i32.const 0) (i32.const 1)
        (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0))
      (call $check (i32.const 3))
      (call $end (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "create" (func $create-l))
    (export "bind" (func $bind-l))
    (export "listen" (func $listen-l))
    (export "connect" (func $connect-l))
    (export "local" (func $local-l))
    (export "end" (func $end-l))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))" };

/// A command that fails where it may not look up a name, and succeeds whatever comes of it where it may.
constexpr auto Lookup = std::string_view { R"((component
  (type $v4 (tuple u8 u8 u8 u8))
  (type $v6 (tuple u16 u16 u16 u16 u16 u16 u16 u16))
  (type $ip (variant (case "ipv4" $v4) (case "ipv6" $v6)))
  (type $ec (variant (case "access-denied") (case "invalid-argument") (case "name-unresolvable")
    (case "temporary-resolver-failure") (case "permanent-resolver-failure") (case "other" (option string))))
  (import "wasi:sockets/types@0.3.2" (instance $types
    (export "ipv4-address" (type $a (eq $v4)))
    (export "ipv6-address" (type $b (eq $v6)))
    (type $made (variant (case "ipv4" $a) (case "ipv6" $b)))
    (export "ip-address" (type $c (eq $made)))))
  (alias export $types "ip-address" (type $address))
  (import "wasi:sockets/ip-name-lookup@0.3.2" (instance $lookup
    (export "ip-address" (type $a (eq $address)))
    (export "error-code" (type $e (eq $ec)))
    (export "resolve-addresses" (func async (param "name" string) (result (result (list $a) (error $e)))))))
  (alias export $lookup "resolve-addresses" (func $resolve))
  (core module $libc
    (memory (export "mem") 1)
    (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 1024)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $resolve-l (canon lower (func $resolve) (memory $mem) (realloc $realloc)))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "resolve" (func $resolve (param i32 i32 i32)))
    (import "" "return" (func $return (param i32)))
    (data (i32.const 64) "localhost")
    (func (export "run")
      (call $resolve (i32.const 64) (i32.const 9) (i32.const 0))
      ;; An error, whose code is the first, access-denied.
      (call $return (i32.and (i32.load8_u (i32.const 0)) (i32.eqz (i32.load8_u (i32.const 4)))))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "resolve" (func $resolve-l))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))" };

} // namespace

TEST_CASE("Debug.aModuleEndsAsUnderRun")
{
    struct Row
    {
        std::string invoke;
        std::vector<std::string> arguments;
    };
    for (auto const& [invoke, arguments]:
         { Row { "add", { "2", "3" } }, Row { "fails", {} }, Row { "divides", { "0" } }, Row { "deep", {} } })
    {
        CAPTURE(invoke);
        auto world = ToolWorld {};
        world.files.add("a.wat", Arithmetic);
        auto const code = ran(world, "a.wat", invoke, arguments);
        auto values = json::Array {};
        for (auto const& argument: arguments)
            values.emplace_back(argument);
        auto const end =
            debugged(world,
                     json::Object {
                         { "program", "a.wat" }, { "invoke", invoke }, { "invokeArgs", std::move(values) } });
        CHECK(end.exitCode == static_cast<int64_t>(code));
        CHECK(end.output == world.output.str());
        CHECK(end.error == world.diagnostics.str());
    }
}

TEST_CASE("Debug.aComponentEndsAsUnderRun")
{
    // `run` prints to the process's own streams, so its output is written out here.
    struct Row
    {
        std::string how;
        std::string_view output;
    };
    for (auto const& [how, output]:
         { Row { "none", "sum 6\n" }, Row { "sleep", "sum 7\n" }, Row { "exit", "" }, Row { "trap", "" } })
    {
        CAPTURE(how);
        auto world = ToolWorld {};
        addFile(world, "command.wasm", Command);
        auto const code = ran(world, "command.wasm", std::nullopt, { how });
        auto const end = debugged(
            world,
            json::Object { { "program", "command.wasm" }, { "args", json::Array { json::Value { how } } } });
        CHECK(end.exitCode == static_cast<int64_t>(code));
        CHECK(end.output == output);
        CHECK(end.error == world.diagnostics.str());
        // That wit-component's shim and fixup have no source is no news.
        CHECK_THAT(end.console, !ContainsSubstring("without its source"));
    }
}

TEST_CASE("Debug.aComponentStopsAtAFunctionAndGoesOn")
{
    auto world = ToolWorld {};
    addFile(world, "command.wasm", Command);
    auto stream = MemoryStream {};
    auto server = Server { world, stream };
    auto client = clientOf(stream);
    static_cast<void>(client.launch(
        json::Object { { "program", "command.wasm" }, { "args", json::Array { json::Value { "sleep" } } } }));
    auto const set = client.ask(
        "setFunctionBreakpoints",
        json::Object {
            { "breakpoints", json::Array { json::Value { json::Object { { "name", "waited" } } } } } });
    INFO(json::write(set));
    CHECK(set["success"].isTrue());
    static_cast<void>(client.ask("configurationDone"));
    CHECK(client.stopReason() == "function breakpoint");
    auto const stack = client.ask("stackTrace", json::Object { { "threadId", 1 } });
    CHECK_THAT(json::write(stack), ContainsSubstring("waited"));
    CHECK_THAT(json::write(stack), ContainsSubstring("command.c"));
    CHECK(client.asks("continue", json::Object { { "threadId", 1 } }));
    CHECK(client.exitCode() == 0);
    CHECK(client.outputOf("stdout") == "sum 7\n");
    static_cast<void>(client.ask("disconnect"));
    CHECK(server.join() == ExitCode::Success);
}

TEST_CASE("Debug.theGuestsStreamsAreFiles")
{
    auto world = ToolWorld {};
    addFile(world, "command.wasm", Command);
    world.fileSystem.addFile(ToolWorld::root() + "home/user/in", "x");
    auto const home = ToolWorld::home();
    auto const end = debugged(world,
                              json::Object { { "program", "command.wasm" },
                                             { "args", json::Array { json::Value { "read" } } },
                                             { "stdin", home + "/in" },
                                             { "stdout", home + "/out" } });
    CHECK(end.exitCode == 0);
    CHECK(end.output.empty());
    // One byte was read, where none is without the file.
    CHECK(fileText(world, ToolWorld::home() + "/out") == "sum 8\n");
    CHECK(debugged(world,
                   json::Object { { "program", "command.wasm" },
                                  { "args", json::Array { json::Value { "read" } } } })
              .output
          == "sum 7\n");
}

TEST_CASE("Debug.aModulesResultsGoToAFile")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Arithmetic);
    auto const end =
        debugged(world,
                 json::Object { { "program", "a.wat" },
                                { "invoke", "add" },
                                { "invokeArgs", json::Array { json::Value { "2" }, json::Value { "3" } } },
                                { "stdout", ToolWorld::home() + "/out" } });
    CHECK(end.exitCode == 0);
    CHECK(end.output.empty());
    CHECK(fileText(world, ToolWorld::home() + "/out") == "5\n");
}

TEST_CASE("Debug.aLaunchThatFailsSaysWhy")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Arithmetic);
    world.files.add("broken.wat", "(module");
    CHECK_THAT(refusal(world, json::Object {}), ContainsSubstring("`program`"));
    CHECK_THAT(refusal(world, json::Object { { "program", "none.wasm" } }), ContainsSubstring("none.wasm"));
    CHECK_THAT(refusal(world, json::Object { { "program", "broken.wat" } }),
               ContainsSubstring("broken.wat:1:"));
    CHECK_THAT(refusal(world, json::Object { { "program", "a.wat" } }), ContainsSubstring("_start"));
    CHECK_THAT(refusal(world, json::Object { { "program", "a.wat" }, { "stdin", "/none" } }),
               ContainsSubstring("cannot open /none"));
}

TEST_CASE("Debug.aRuleFileThatCannotBeUsedIsToldAndEndsNothing")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Arithmetic);
    world.files.add("broken.json", "{");
    auto const end = debugged(
        world,
        json::Object {
            { "program", "a.wat" },
            { "invoke", "add" },
            { "invokeArgs", json::Array { json::Value { "2" }, json::Value { "3" } } },
            { "builtInFormatters", false },
            { "formatters", json::Array { json::Value { "none.json" }, json::Value { "broken.json" } } } });
    CHECK(end.exitCode == 0);
    CHECK(end.output == "5\n");
    CHECK_THAT(end.console, ContainsSubstring("none.json: error: "));
    CHECK_THAT(end.console, ContainsSubstring("broken.json:1:"));
    CHECK_THAT(end.console, !ContainsSubstring("nobody knows"));
}

TEST_CASE("Debug.aModuleWithoutDebugInformationShowsTheMachine")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Arithmetic);
    auto stream = MemoryStream {};
    auto server = Server { world, stream };
    auto client = clientOf(stream);
    static_cast<void>(client.launch(
        json::Object { { "program", "a.wat" },
                       { "invoke", "add" },
                       { "invokeArgs", json::Array { json::Value { "2" }, json::Value { "3" } } } }));
    CHECK(
        client.asks("setFunctionBreakpoints",
                    json::Object { { "breakpoints",
                                     json::Array { json::Value { json::Object { { "name", "add" } } } } } }));
    CHECK(client.asks("configurationDone"));
    CHECK(client.stopReason() == "function breakpoint");
    auto const stack = client.ask("stackTrace", json::Object { { "threadId", 1 } });
    auto const frame = stack["body"]["stackFrames"].asArray()->front()["id"];
    auto const scopes = client.ask("scopes", json::Object { { "frameId", frame } });
    CHECK_THAT(json::write(scopes), ContainsSubstring("Locals"));
    auto const second =
        client.ask("evaluate", json::Object { { "expression", "local1" }, { "frameId", frame } });
    CHECK(second["body"]["result"].asString() == "3");
    CHECK(client.asks("continue", json::Object { { "threadId", 1 } }));
    CHECK(client.exitCode() == 0);
    CHECK(client.outputOf("stdout") == "5\n");
    static_cast<void>(client.ask("disconnect"));
    CHECK(server.join() == ExitCode::Success);
}

TEST_CASE("Debug.keysThatNothingReadAreNamed")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Arithmetic);
    world.files.add("other.wat", "(module)");
    addFile(world, "other.wasm", Command);
    auto const end = debugged(
        world,
        json::Object {
            { "program", "a.wat" }, { "invoke", "fails" }, { "args", json::Array {} }, { "typo", 1 } });
    CHECK_THAT(end.console, ContainsSubstring("`typo`"));
    CHECK_THAT(end.console, ContainsSubstring("`args`"));
    CHECK_THAT(end.console, !ContainsSubstring("`invoke`"));
}

TEST_CASE("Debug.aKeyThatSaysNothingToAModuleIsNamed")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Arithmetic);
    auto const end = debugged(world,
                              json::Object { { "program", "a.wat" },
                                             { "invoke", "fails" },
                                             { "env", json::Object {} },
                                             { "inheritNetwork", true } });
    CHECK_THAT(end.console, ContainsSubstring("`env` has no effect on a core module"));
    CHECK_THAT(end.console, ContainsSubstring("`inheritNetwork` has no effect on a core module"));
    CHECK_THAT(end.console, !ContainsSubstring("nobody knows"));
}

TEST_CASE("Debug.everyKeyHasItsEffect")
{
    // A key is taken away from a launch, and what a person sees of the program must change with it. A key
    // that is read and dropped fails here, and so does a new one without a row.
    struct Row
    {
        std::string_view key;
        json::Object launch; ///< With the key.
    };
    auto const home = ToolWorld::home();
    auto const strings = [](std::string text) {
        return json::Array { json::Value { std::move(text) } };
    };
    auto const command = [&](std::string_view key, json::Value value) {
        auto launch = json::Object { { "program", "command.wasm" }, { "args", strings("read") } };
        launch.set(std::string { key }, std::move(value));
        return Row { .key = key, .launch = std::move(launch) };
    };
    auto const with = [](std::string_view key, std::string_view program, json::Value value) {
        auto launch = json::Object { { "program", program } };
        launch.set(std::string { key }, std::move(value));
        return Row { .key = key, .launch = std::move(launch) };
    };
    auto const invoking = [](std::string_view key, std::string_view invoke, json::Value value) {
        auto launch = json::Object { { "program", "a.wat" }, { "invoke", invoke } };
        launch.set(std::string { key }, std::move(value));
        return Row { .key = key, .launch = std::move(launch) };
    };
    auto const connecting = [&](std::string_view key) {
        auto launch = json::Object { { "program", "connecting.wat" } };
        for (auto const each: NetworkKeys)
            launch.set(std::string { each }, strings("127.0.0.1:*"));
        return Row { .key = key, .launch = std::move(launch) };
    };
    auto const rows = std::vector<Row> {
        with("program", "grants.wat", "grants.wat"),
        with("cwd", "b.wat", "elsewhere"),
        with("args", "grants.wat", strings("x")),
        with("env", "grants.wat", json::Object { { "A", "1" } }),
        with("dir", "grants.wat", strings(home)),
        with("readOnlyDir", "grants.wat", strings(home)),
        with("guestCwd", "grants.wat", "/x"),
        with("wasiCallLog", "grants.wat", "log"),
        with("allowLookup", "lookup.wat", strings("*")),
        with("inheritNetwork", "lookup.wat", true),
        connecting("allowBind"),
        connecting("allowListen"),
        connecting("allowConnect"),
        // Refused by what makes the guest's TLS, which nothing but the option's value reaches.
        with("tlsTrust", "grants.wat", ""),
        command("stdin", home + "/in"),
        command("stdout", home + "/out"),
        command("stderr", home + "/none/err"),
        invoking("invoke", "results", "results"),
        invoking("invokeArgs", "add", json::Array { json::Value { "2" }, json::Value { "3" } }),
        invoking("features", "results", "wasm3"),
        invoking("maxSteps", "loops", 1),
        invoking("maxCompileBytes", "results", 1),
        invoking("formatters", "results", strings("none.json")),
        invoking("symbolFiles", "results", strings("other.wasm")),
        { .key = "sourceMap",
          .launch = { { "program", "command.wasm" },
                      { "sourceMap", json::Object { { "/guest", "/mine" } } } } },
    };
    auto const seen = [&](json::Object launch) {
        auto world = ToolWorld {};
        addFile(world, "command.wasm", Command);
        world.files.add("a.wat", Effects);
        world.files.add("elsewhere/b.wat", Grants);
        world.files.add("grants.wat", Grants);
        world.files.add("lookup.wat", Lookup);
        world.files.add("connecting.wat", Connecting);
        world.files.add("other.wasm", std::string_view { "\0asm\1\0\0\0", 8 });
        world.fileSystem.addFile(ToolWorld::root() + "home/user/in", "x");
        auto stream = MemoryStream {};
        auto server = Server { world, stream };
        auto client = clientOf(stream);
        auto text = std::string {};
        if (auto const refused = client.refusalOf(std::move(launch)); refused.has_value())
        {
            CHECK_FALSE((*refused)["success"].isTrue());
            text = json::write((*refused)["body"]);
            static_cast<void>(client.event("terminated"));
            static_cast<void>(client.ask("disconnect"));
        }
        else
        {
            auto const sources = client.ask("loadedSources");
            text = json::write(sources["body"]);
            CHECK(client.asks("setExceptionBreakpoints", json::Object { { "filters", json::Array {} } }));
            text += std::to_string(client.runToEnd().exitCode);
        }
        CHECK(server.join() == ExitCode::Success);
        for (auto const category: { "stdout", "stderr", "console" })
            text += client.outputOf(category);
        if (world.files.files.contains("log"))
            text += world.files.text("log");
        return text;
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.key);
        auto without = json::Object {};
        for (auto const& member: row.launch)
            if (member.name != row.key)
                without.set(std::string { member.name }, member.value);
        auto const text = seen(row.launch);
        INFO(text);
        auto const textWithout = seen(std::move(without));
        CHECK(text != textWithout);
        CHECK_THAT(text, !ContainsSubstring("has no effect"));
        CHECK_THAT(text, !ContainsSubstring("nobody knows"));
    }
    for (auto const& key: isoline::cli::launchKeys())
    {
        CAPTURE(key);
        // How the interpreter runs shows nowhere but in its speed; applyDebugSetup() alone hands it on.
        CHECK((key == "dispatch" || std::ranges::contains(rows, key, &Row::key)));
    }
}

TEST_CASE("Debug.aConnectionNeedsEachOfItsGrants")
{
    // What stops the guest is the one it was not given: it exits with that one's place.
    auto const endWithout = [](std::string_view missing) {
        auto world = ToolWorld {};
        world.files.add("connecting.wat", Connecting);
        auto launch = json::Object { { "program", "connecting.wat" } };
        for (auto const key: NetworkKeys)
            launch.set(std::string { key },
                       json::Array { json::Value { key == missing ? "127.0.0.2:*" : "127.0.0.1:*" } });
        return debugged(world, std::move(launch)).exitCode;
    };
    CHECK(endWithout("none") == 0);
    CHECK(endWithout("allowBind") == 1);
    CHECK(endWithout("allowListen") == 2);
    CHECK(endWithout("allowConnect") == 3);
}

TEST_CASE("Debug.aDirectoryIsGrantedWhateverItIsCalled")
{
    // One whose name is cut at `::` would be another one, which is there, too.
    auto const home = ToolWorld::home();
    auto const launchIn = [&](std::string const& there) {
        return json::Object { { "program", home + "/grants.wat" },
                              { "cwd", home + "/a::b" },
                              { "dir", json::Array { json::Value { there } } } };
    };
    auto world = ToolWorld {};
    world.files.add(home + "/grants.wat", Grants);
    world.fileSystem.addDirectory(ToolWorld::root() + "home/user/a");
    CHECK_THAT(refusal(world, launchIn("data")), ContainsSubstring("a::b"));
    world.fileSystem.addDirectory(ToolWorld::root() + "home/user/a::b/data");
    // One argument, one directory.
    CHECK(debugged(world, launchIn("data")).exitCode == 64 + 8);
}

TEST_CASE("Debug.aLaunchThatFailsLeavesTheOutputFilesAlone")
{
    auto const home = ToolWorld::home();
    auto world = ToolWorld {};
    world.files.add("a.wat", Arithmetic);
    world.fileSystem.addFile(ToolWorld::root() + "home/user/keep", "old");
    auto const launch = [&](std::string_view invoke, json::Object const& more) {
        auto object =
            json::Object { { "program", "a.wat" },
                           { "invoke", invoke },
                           { "invokeArgs", json::Array { json::Value { "2" }, json::Value { "3" } } },
                           { "stdout", home + "/keep" } };
        for (auto const& member: more)
            object.set(std::string { member.name }, member.value);
        return object;
    };
    CHECK_THAT(refusal(world, launch("none", {})), ContainsSubstring("none"));
    CHECK(fileText(world, home + "/keep") == "old");
    CHECK_THAT(refusal(world, launch("add", { { "stderr", home + "/none/err" } })),
               ContainsSubstring("cannot open"));
    CHECK(fileText(world, home + "/keep") == "old");
    CHECK(debugged(world, launch("add", {})).exitCode == 0);
    CHECK(fileText(world, home + "/keep") == "5\n");
}

TEST_CASE("Debug.nothingIsWrittenOverWhatIsRead")
{
    // Every key that names a file to be read, against every way to write one.
    constexpr auto Shared = std::string_view { "same" };
    auto world = ToolWorld {};
    auto const refusalWith = [&](std::string const& key, std::optional<std::string> const& written) {
        // The program is read itself, and is another file where a key names the one.
        world.files.add("a.wat", Arithmetic);
        world.files.add(std::string { Shared }, Arithmetic);
        auto launch = json::Object { { "program", "a.wat" }, { "invoke", "add" } };
        auto const isList = key == "formatters" || key == "symbolFiles";
        launch.set(key,
                   isList ? json::Value { json::Array { json::Value { Shared } } } : json::Value { Shared });
        if (written.has_value())
            launch.set(*written, Shared);
        return launch;
    };
    auto const reading = isoline::cli::launchKeysWith(isoline::cli::FileUse::Read);
    auto const writing = isoline::cli::launchKeysWith(isoline::cli::FileUse::Written);
    CHECK(std::ranges::contains(reading, std::string_view { "tlsTrust" }));
    CHECK(writing.size() == 3);
    for (auto const& key: reading)
    {
        CAPTURE(key);
        for (auto const& written: writing)
        {
            CAPTURE(written);
            CHECK_THAT(refusal(world, refusalWith(key, written)), ContainsSubstring("overwrite"));
        }
        // The log, which the command line names before anybody knows the program.
        auto const path = ToolWorld::home() + "/same";
        auto launch = refusalWith(key, std::nullopt);
        launch.set(key,
                   launch.find(key)->asArray() != nullptr
                       ? json::Value { json::Array { json::Value { path } } }
                       : json::Value { path });
        world.files.add(path, Arithmetic);
        auto arguments = Server::noArguments();
        arguments.options[static_cast<std::size_t>(VerbOption::Log)] = path;
        auto stream = MemoryStream {};
        auto server = Server { world, stream, arguments };
        auto client = clientOf(stream);
        auto const refused = client.refusalOf(std::move(launch));
        REQUIRE(refused.has_value());
        CHECK_THAT(json::write(*refused), ContainsSubstring("overwrite"));
        static_cast<void>(client.ask("disconnect"));
        CHECK(server.join() == ExitCode::ToolFailure);
        CHECK(world.files.text(path) == Arithmetic);
    }
}

TEST_CASE("Debug.standardInputMustBeReadableFromItsStart")
{
    auto world = ToolWorld {};
    addFile(world, "command.wasm", Command);
    // A directory stands for a pipe, which the model of a file system does not have.
    CHECK_THAT(refusal(world, json::Object { { "program", "command.wasm" }, { "stdin", ToolWorld::home() } }),
               ContainsSubstring("is no file that can be read from its start"));
}

TEST_CASE("Debug.aModuleTakesTheSymbolFileItNames")
{
    // A program whose debug information was split off, and the file it is in, both made of one debug guest.
    auto file = std::ifstream { ISOLINE_SOURCE_DIR "/tests/debug-guests/loops-o0-v4.wasm", std::ios::binary };
    auto const whole = std::string { std::istreambuf_iterator<char> { file }, {} };
    auto module =
        isoline::binary::decodeModule(std::as_bytes(std::span { whole }), isoline::FeatureSet::wasm3());
    REQUIRE(module.has_value());
    std::erase_if(module->customs, [](auto const& custom) { return custom.name.starts_with(".debug_"); });
    constexpr auto Name = std::string_view { "loops.debug.wasm" };
    auto named = isoline::binary::CustomSection { .name = "external_debug_info",
                                                  .bytes = { static_cast<std::byte>(Name.size()) } };
    std::ranges::copy(std::as_bytes(std::span { Name }), std::back_inserter(named.bytes));
    module->customs.push_back(std::move(named));
    auto const stripped = isoline::binary::encodeModule(*module);

    auto world = ToolWorld {};
    world.files.files["loops.wasm"] = stripped;
    world.files.add("symbols/loops.debug.wasm", whole);
    world.files.add("other.wasm", whole);
    auto const launched = [&](json::Array files) {
        auto stream = MemoryStream {};
        auto server = Server { world, stream };
        auto client = clientOf(stream);
        static_cast<void>(client.launch(json::Object {
            { "program", "loops.wasm" }, { "invoke", "run" }, { "symbolFiles", std::move(files) } }));
        auto const loaded = client.event("module");
        // To its end: what is said of the launch comes before that, but may come after the module's event.
        auto const end = client.runToEnd();
        CHECK(server.join() == ExitCode::Success);
        return std::pair { json::write(loaded), end.console };
    };
    auto const [with, nothing] = launched({ json::Value { "symbols/loops.debug.wasm" } });
    CHECK_THAT(with, ContainsSubstring("DWARF 4"));
    CHECK(nothing.empty());
    auto const [without, told] = launched({ json::Value { "other.wasm" } });
    CHECK_THAT(without, !ContainsSubstring("DWARF"));
    CHECK_THAT(told, ContainsSubstring("other.wasm: not used"));
}

TEST_CASE("Debug.aProgramThatWaitsIsEnded")
{
    // It sleeps for an hour: the case ends because terminate, or the client's going, ends it.
    constexpr auto Sleeper = std::string_view { R"((component
  (import "wasi:clocks/monotonic-clock@0.3.2" (instance $clock
    (export "wait-for" (func async (param "how-long" u64)))))
  (alias export $clock "wait-for" (func $wait-for))
  (core func $wait-for-l (canon lower (func $wait-for)))
  (core func $return (canon task.return (result (result))))
  (core module $m
    (import "" "wait-for" (func $wait-for (param i64)))
    (import "" "return" (func $return (param i32)))
    (func (export "run")
      (call $wait-for (i64.const 3600000000000))
      (call $return (i32.const 0))))
  (core instance $i (instantiate $m (with "" (instance
    (export "wait-for" (func $wait-for-l))
    (export "return" (func $return))))))
  (func $run async (result (result)) (canon lift (core func $i "run") async))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.3.2" (instance $run-instance))))" };
    auto world = ToolWorld {};
    world.files.add("sleeper.wat", Sleeper);
    auto stream = MemoryStream {};
    auto server = Server { world, stream };
    auto client = clientOf(stream);
    static_cast<void>(client.launch(json::Object { { "program", "sleeper.wat" } }));
    static_cast<void>(client.ask("configurationDone"));
    CHECK(client.asks("pause", json::Object { { "threadId", 1 } }));
    CHECK(client.stopReason() == "pause");
    SECTION("by terminate")
    {
        CHECK(client.asks("terminate"));
        CHECK(client.exitCode() == 1);
        static_cast<void>(client.ask("disconnect"));
    }
    SECTION("by a client that hangs up")
    {
        stream.finish();
    }
    CHECK(server.join() == ExitCode::Success);
    CHECK(client.outputOf("stderr").empty());
}

TEST_CASE("Debug.whatIsNoMessageIsToldToTheTerminal")
{
    auto world = ToolWorld {};
    auto const home = ToolWorld::home();
    auto arguments = Server::noArguments();
    SECTION("on standard error")
    {
        auto stream = MemoryStream {};
        auto server = Server { world, stream };
        stream.send("hello, is anybody there?\r\n\r\n");
        CHECK(server.join() == ExitCode::ToolFailure);
        CHECK_THAT(world.diagnostics.str(), ContainsSubstring("isoline debug: error: "));
    }
    SECTION("in the log")
    {
        arguments.options[static_cast<std::size_t>(VerbOption::Log)] = home + "/debug.log";
        auto stream = MemoryStream {};
        auto server = Server { world, stream, arguments };
        stream.send("hello, is anybody there?\r\n\r\n");
        CHECK(server.join() == ExitCode::ToolFailure);
        CHECK(world.diagnostics.str().empty());
        CHECK_THAT(world.files.text(home + "/debug.log"), ContainsSubstring("isoline debug: error: "));
    }
    SECTION("a log that would go to the client")
    {
        arguments.options[static_cast<std::size_t>(VerbOption::Log)] = "-";
        auto stream = MemoryStream {};
        auto server = Server { world, stream, arguments };
        CHECK(server.join() == ExitCode::ToolFailure);
        CHECK_THAT(world.diagnostics.str(), ContainsSubstring("--log"));
        CHECK_FALSE(world.files.files.contains("-"));
    }
    SECTION("a log that cannot be written")
    {
        arguments.options[static_cast<std::size_t>(VerbOption::Log)] = home + "/none/debug.log";
        auto stream = MemoryStream {};
        // Told before a session, so nobody has to hang up.
        auto server = Server { world, stream, arguments };
        CHECK(server.join() == ExitCode::ToolFailure);
        CHECK_THAT(world.diagnostics.str(), ContainsSubstring("debug.log"));
    }
    SECTION("a log that cannot be written in the end")
    {
        world.files.unwritable.insert(home + "/debug.log");
        arguments.options[static_cast<std::size_t>(VerbOption::Log)] = home + "/debug.log";
        auto stream = MemoryStream {};
        auto server = Server { world, stream, arguments };
        SECTION("of a session that failed")
        {
            stream.send("hello, is anybody there?\r\n\r\n");
            CHECK(server.join() == ExitCode::ToolFailure);
            CHECK_THAT(world.diagnostics.str(), ContainsSubstring("isoline debug: error: "));
        }
        SECTION("of one that did not")
        {
            stream.finish();
            CHECK(server.join() == ExitCode::ToolFailure);
            CHECK_THAT(world.diagnostics.str(), ContainsSubstring("debug.log"));
        }
    }
}

TEST_CASE("Debug.refusesWithoutAClient")
{
    auto world = ToolWorld {};
    CHECK(world.runtime.run(debugVerb(world.context(), Server::noArguments())) == ExitCode::ToolFailure);
    CHECK_THAT(world.diagnostics.str(), ContainsSubstring("internal error"));
}

TEST_CASE("Debug.overRealPipes")
{
    // As an editor starts it, and both of the editor's ends stay open after `disconnect`.
    isoline::cli::ignoreBrokenPipeSignal();
    auto const toServer = isoline::cli::testing::makeChannel(isoline::cli::testing::ChannelKind::Pipe);
    auto const toClient = isoline::cli::testing::makeChannel(isoline::cli::testing::ChannelKind::Pipe);
    auto const serverStream =
        isoline::cli::makeHandleStream({ .input = toServer.read.get(), .output = toClient.write.get() });
    auto const clientStream =
        isoline::cli::makeHandleStream({ .input = toClient.read.get(), .output = toServer.write.get() });
    auto world = ToolWorld {};
    addFile(world, "command.wasm", Command);
    auto server = Server { world, *serverStream };
    auto client =
        DebugClient { { .send =
                            [&](std::string_view bytes) {
                                REQUIRE(clientStream->write(std::as_bytes(std::span { bytes })).has_value());
                            },
                        .receive =
                            [&] {
                                auto buffer = std::vector<char>(4096);
                                auto const read =
                                    clientStream->read(std::as_writable_bytes(std::span { buffer }));
                                return read ? std::string { buffer.data(), *read } : std::string {};
                            } } };
    static_cast<void>(client.launch(json::Object { { "program", "command.wasm" } }));
    auto const end = client.runToEnd();
    CHECK(end.exitCode == 0);
    CHECK(end.output == "sum 6\n");
    CHECK(server.join() == ExitCode::Success);
}

namespace
{

/// A reactor: `_initialize` sets what `count` returns.
constexpr auto Reactor = std::string_view { R"((module
  (global $count (mut i32) (i32.const 0))
  (func $initialize (export "_initialize")
    (global.set $count (i32.add (global.get $count) (i32.const 1))))
  (func (export "count") (result i32) (global.get $count))))" };

} // namespace

TEST_CASE("Debug.aReactorIsInitializedAsUnderRun")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Reactor);
    CHECK(ran(world, "a.wat", "count", {}) == ExitCode::Success);
    CHECK(world.output.str() == "1\n");
    auto const end = debugged(world, json::Object { { "program", "a.wat" }, { "invoke", "count" } });
    CHECK(end.exitCode == 0);
    CHECK(end.output == "1\n");

    // A trap in it ends the program as under `run`.
    world.files.add("b.wat", R"((module
  (func (export "_initialize") unreachable)
  (func (export "count") (result i32) (i32.const 0))))");
    auto const code = ran(world, "b.wat", "count", {});
    auto const trapped = debugged(world, json::Object { { "program", "b.wat" }, { "invoke", "count" } });
    CHECK(trapped.exitCode == static_cast<int64_t>(code));
    CHECK_THAT(world.diagnostics.str(), ContainsSubstring(trapped.error));
}

TEST_CASE("Debug.aReactorStopsInItsInitialization")
{
    auto world = ToolWorld {};
    world.files.add("a.wat", Reactor);
    for (auto const* const reason: { "function breakpoint", "entry" })
    {
        CAPTURE(reason);
        auto const isOnEntry = std::string_view { reason } == "entry";
        auto stream = MemoryStream {};
        auto server = Server { world, stream };
        auto client = clientOf(stream);
        static_cast<void>(client.launch(
            json::Object { { "program", "a.wat" }, { "invoke", "count" }, { "stopOnEntry", isOnEntry } }));
        if (!isOnEntry)
            CHECK(client.asks("setFunctionBreakpoints",
                              json::Object { { "breakpoints",
                                               json::Array { json::Value {
                                                   json::Object { { "name", "initialize" } } } } } }));
        static_cast<void>(client.ask("configurationDone"));
        CHECK(client.stopReason() == reason);
        auto const stack = client.ask("stackTrace", json::Object { { "threadId", 1 } });
        CHECK_THAT(json::write(stack), ContainsSubstring("initialize"));
        CHECK(client.asks("continue", json::Object { { "threadId", 1 } }));
        CHECK(client.exitCode() == 0);
        CHECK(client.outputOf("stdout") == "1\n");
        static_cast<void>(client.ask("disconnect"));
        CHECK(server.join() == ExitCode::Success);
    }
}

TEST_CASE("Debug.aCxxReactorHasItsGlobalsConstructed")
{
    constexpr auto Guests = std::string_view { ISOLINE_SOURCE_DIR "/tests/debug-guests" };
    auto world = ToolWorld {};
    addFile(world, "containers.wasm", std::format("{}/containers-o0-v4.wasm", Guests));
    auto source = std::ifstream { std::format("{}/containers.cpp", Guests) };
    auto line = int64_t { 0 };
    auto found = false;
    for (auto text = std::string {}; !found && std::getline(source, text);)
    {
        ++line;
        found = text.contains("// stop: globals");
    }
    REQUIRE(found);

    auto stream = MemoryStream {};
    auto server = Server { world, stream };
    auto client = clientOf(stream);
    static_cast<void>(client.launch(json::Object { { "program", "containers.wasm" }, { "invoke", "run" } }));
    auto const set =
        client.ask("setBreakpoints",
                   json::Object { { "source", json::Object { { "path", "/guest/containers.cpp" } } },
                                  { "breakpoints",
                                    json::Array { json::Value { json::Object { { "line", line } } } } } });
    INFO(json::write(set));
    CHECK(set["success"].isTrue());
    static_cast<void>(client.ask("configurationDone"));
    CHECK(client.stopReason() == "breakpoint");
    auto const stack = client.ask("stackTrace", json::Object { { "threadId", 1 } });
    auto const frame = stack["body"]["stackFrames"].asArray()->front()["id"];
    auto const map =
        client.ask("evaluate", json::Object { { "expression", "globalMap" }, { "frameId", frame } });
    CHECK_THAT(json::write(map), ContainsSubstring("size 3"));
    CHECK(client.asks("continue", json::Object { { "threadId", 1 } }));
    CHECK(client.exitCode() == 0);
    CHECK(client.outputOf("stdout") == "63\n");
    static_cast<void>(client.ask("disconnect"));
    CHECK(server.join() == ExitCode::Success);
}

TEST_CASE("Debug.aComponentWithThreadsStopsInItsSecondThread")
{
    auto world = ToolWorld {};
    world.files.add("t.wat", isoline::cli::testing::threadedCommand(isoline::cli::testing::RecordingThread));
    auto stream = MemoryStream {};
    auto server = Server { world, stream };
    auto client = clientOf(stream);
    static_cast<void>(client.launch(json::Object { { "program", "t.wat" } }));
    CHECK(client.asks(
        "setFunctionBreakpoints",
        json::Object {
            { "breakpoints", json::Array { json::Value { json::Object { { "name", "record" } } } } } }));
    static_cast<void>(client.ask("configurationDone"));
    auto const stopped = client.event("stopped");
    CHECK(stopped["reason"].asString() == "function breakpoint");
    auto const stack = client.ask("stackTrace", json::Object { { "threadId", stopped["threadId"] } });
    CHECK_THAT(json::write(stack), ContainsSubstring("record"));
    CHECK(client.asks("continue", json::Object { { "threadId", stopped["threadId"] } }));
    CHECK(client.exitCode() == 0);
    static_cast<void>(client.ask("disconnect"));
    CHECK(server.join() == ExitCode::Success);
}
