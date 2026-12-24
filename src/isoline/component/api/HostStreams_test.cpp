// SPDX-License-Identifier: Apache-2.0
// Host streams and futures (P12 Task 7b, D11): producers and consumers the host gives a guest, through the
// guest's own buffers.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/AsyncHost.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/HostStreams.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/runtime/testing/Watchdog.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>
#include <isoline/runtime/testing/ReportedContractChecks.hpp>
#include <isoline/testing/JoiningThread.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::component::api::ComponentCallFailure;
using isoline::component::api::ComponentInstance;
using isoline::component::api::ComponentStore;
using isoline::component::api::Destination;
using isoline::component::api::Finish;
using isoline::component::api::FunctionTypeSpec;
using isoline::component::api::FuturePending;
using isoline::component::api::HostComponentContext;
using isoline::component::api::HostFuture;
using isoline::component::api::HostStream;
using isoline::component::api::IAsyncHostComponentFunction;
using isoline::component::api::IFutureConsumer;
using isoline::component::api::IFutureProducer;
using isoline::component::api::IHostCompletion;
using isoline::component::api::IStreamConsumer;
using isoline::component::api::IStreamProducer;
using isoline::component::api::Linker;
using isoline::component::api::Progress;
using isoline::component::api::Source;
using isoline::component::api::Waker;
using isoline::component::api::testing::ApiHarness;
using isoline::component::api::testing::hostFunction;
using isoline::component::api::testing::instanceOf;
using isoline::component::api::testing::lookup;
using isoline::component::api::testing::require;
using isoline::component::api::typed::TypeOf;
using isoline::component::api::typed::Unit;
using isoline::component::canonical::TrapCode;
using isoline::component::canonical::ValueBuilder;
using isoline::component::canonical::Values;
using isoline::component::types::DefinedType;
using isoline::component::types::TypeArena;
using isoline::component::types::ValueKind;
using HostFailure = isoline::runtime::HostFailure;
using isoline::component::runtime::testing::Watchdog;
using isoline::testing::JoiningThread;

namespace
{

/// The longest a test waits for a store's loop before it fails (Watchdog).
constexpr auto Deadline = std::chrono::seconds { 5 };

/// Whether @p Buffer offers writeDirect() or readDirect(): only an integer row's does, on a little-endian
/// host (HostStreams.hpp's IsDirectRow); a float's, whose NaNs are canonicalized as they cross, does not.
template <typename Buffer>
concept HasDirect = requires(Buffer& buffer) {
    buffer.writeDirect([](std::span<std::byte>) { return uint32_t { 0 }; });
} || requires(Buffer& buffer) {
    buffer.readDirect([](std::span<std::byte const>) { return uint32_t { 0 }; });
};

/// Whether this host offers direct buffers at all: on a little-endian host alone, whose integers' bytes are
/// the guest's (HostStreams.hpp's IsDirectRow).
constexpr auto HostHasDirectBuffers = std::endian::native == std::endian::little;

/// Why a test of the direct buffers themselves skips on a big-endian host (CTest's SKIP_REGULAR_EXPRESSION of
/// a contract test that runs one alone matches it too).
constexpr auto NoDirectBuffers = "no direct buffers on a big-endian host";

/// Skips the running test where the host offers no direct buffers (HostHasDirectBuffers).
void requireDirectBuffers()
{
    if constexpr (!HostHasDirectBuffers)
        SKIP(NoDirectBuffers);
}

/// Writes @p text into @p destination, as much as the guest takes: through its direct bytes where the host
/// offers them, else by lowering its elements, which a u8's byte order does not change. A template, so that
/// the branch a host does not take is never instantiated.
/// @return How much it wrote.
template <typename Buffer>
[[nodiscard]] uint32_t writeText(Buffer& destination, std::string_view text)
{
    if constexpr (HasDirect<Buffer>)
        return destination.writeDirect([text](std::span<std::byte> bytes) {
            auto const count = std::min(bytes.size(), text.size());
            std::memcpy(bytes.data(), text.data(), count);
            return static_cast<uint32_t>(count);
        });
    else
    {
        auto const elements = std::vector<uint8_t>(text.begin(), text.end());
        return destination.write(std::span<uint8_t const> { elements }).value_or(0);
    }
}

/// Reads every element @p source offers into @p received: through its direct bytes where the host offers
/// them, else by lifting them (as writeText()).
template <typename Buffer>
void readInto(Buffer& source, std::vector<uint8_t>& received)
{
    if constexpr (HasDirect<Buffer>)
        std::ignore = source.readDirect([&received](std::span<std::byte const> bytes) {
            for (auto const byte: bytes)
                received.push_back(static_cast<uint8_t>(byte));
            return static_cast<uint32_t>(bytes.size());
        });
    else if (auto const elements = source.read(source.remaining()))
        received.insert(received.end(), elements->begin(), elements->end());
}

/// A guest over the host's `get: func() -> stream<u8>`, `get-future: func() -> future`,
/// `take: func(s: stream<u8>)`, `ignore: func(s: stream<u8>)`, `ignore-async: async func(s: stream<u8>)`,
/// `nest: func(s: stream<u8>) -> u32` and `take-future: func(f: future<u32>)`. Its exports, each sync-typed:
/// `read(n)` reads n bytes of a stream `get` gives into address 0 and returns the read's payload, waiting
/// for the event when it is blocked; `read-cancel(n)` cancels the read when it is blocked and returns the
/// cancel's payload; `read-again` reads 1 more of the last stream and returns its payload, waiting;
/// `byte(i)` loads the byte at i; `write` makes a stream, gives its readable end to `take`, writes the bytes
/// 1, 2, 3 and returns the write's payload (`write-ignored` and `write-ignored-async` give it to `ignore` and
/// `ignore-async` instead); `nest` passes a stream `get` gives to `nest`; `fread` reads a future
/// `get-future` gives and returns its payload, waiting; `fwrite` makes a future<u32>, gives its readable end
/// to `take-future`, writes 5 and returns the write's payload; `cancel-again` and `cancel-again-sync` cancel
/// the last stream's read, asynchronously and synchronously, and return the cancel's payload; `grow` grows
/// the memory by a page and returns memory.grow's result; `write-cancel` writes as `write` does and cancels
/// the write when it is blocked, returning the cancel's payload; `fread-cancel` reads a future `get-future`
/// gives and cancels the read when it is blocked, returning its payload; `drop-again` drops the last stream's
/// readable end; `forward-hosts` forwards a stream `get` gives into a stream whose readable end it gave
/// `take`; `read-beside(n)` reads n bytes of a stream `get` gives, as `read` does, with a second thread of
/// its own ready beside it, which cancels the last stream's read synchronously and stores the cancel's
/// payload at address 100, and returns the read's payload without waiting (`read-beside-sync(n)` reads
/// synchronously); `fwrite-cancel` makes a future<u32>, writes 5 to it while it still holds the readable
/// end, gives that end to `take-future` and cancels the write, returning the cancel's payload.
constexpr auto Guest = std::string_view { R"((component
  (type $s (stream u8))
  (type $f (future))
  (type $fu (future u32))
  (import "get" (func $get (result $s)))
  (import "get-future" (func $get-future (result $f)))
  (import "take" (func $take (param "s" $s)))
  (import "ignore" (func $ignore (param "s" $s)))
  (import "ignore-async" (func $ignore-async async (param "s" $s)))
  (import "nest" (func $nest (param "s" $s) (result u32)))
  (import "take-future" (func $take-future (param "f" $fu)))
  (core module $libc (memory (export "mem") 1) (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core type $start (func (param i32)))
  (core func $get (canon lower (func $get)))
  (core func $get-future (canon lower (func $get-future)))
  (core func $take (canon lower (func $take)))
  (core func $ignore (canon lower (func $ignore)))
  (core func $ignore-async (canon lower (func $ignore-async)))
  (core func $nest (canon lower (func $nest)))
  (core func $take-future (canon lower (func $take-future)))
  (core func $new (canon stream.new $s))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $read-sync (canon stream.read $s (memory $mem)))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $cancel-read (canon stream.cancel-read $s async))
  (core func $cancel-read-sync (canon stream.cancel-read $s))
  (core func $cancel-write (canon stream.cancel-write $s async))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $forward (canon stream.forward $s))
  (core func $fcancel-read (canon future.cancel-read $f async))
  (core func $fread (canon future.read $f async (memory $mem)))
  (core func $fnew (canon future.new $fu))
  (core func $fwrite (canon future.write $fu async (memory $mem)))
  (core func $fcancel-write (canon future.cancel-write $fu async))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core func $thread-new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "t" (table 1 funcref))
    (import "" "get" (func $get (result i32)))
    (import "" "get-future" (func $get-future (result i32)))
    (import "" "take" (func $take (param i32)))
    (import "" "ignore" (func $ignore (param i32)))
    (import "" "ignore-async" (func $ignore-async (param i32)))
    (import "" "nest" (func $nest (param i32) (result i32)))
    (import "" "take-future" (func $take-future (param i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "read-sync" (func $read-sync (param i32 i32 i32) (result i32)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "cancel-read" (func $cancel-read (param i32) (result i32)))
    (import "" "cancel-read-sync" (func $cancel-read-sync (param i32) (result i32)))
    (import "" "cancel-write" (func $cancel-write (param i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "forward" (func $forward (param i32 i32)))
    (import "" "fcancel-read" (func $fcancel-read (param i32) (result i32)))
    (import "" "fread" (func $fread (param i32 i32) (result i32)))
    (import "" "fnew" (func $fnew (result i64)))
    (import "" "fwrite" (func $fwrite (param i32 i32) (result i32)))
    (import "" "fcancel-write" (func $fcancel-write (param i32) (result i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (import "" "thread-new" (func $thread-new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (global $end (mut i32) (i32.const 0))
    (elem (i32.const 0) func $canceller)
    (func $canceller (param $c i32)
      (i32.store (i32.const 100) (call $cancel-read-sync (global.get $end))))
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 64)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 68)))
    (func (export "read") (param $n i32) (result i32)
      (global.set $end (call $get))
      (call $await (global.get $end) (call $read (global.get $end) (i32.const 0) (local.get $n))))
    (func (export "read-beside") (param $n i32) (result i32)
      (global.set $end (call $get))
      (call $resume-later (call $thread-new (i32.const 0) (i32.const 0)))
      (call $read (global.get $end) (i32.const 0) (local.get $n)))
    (func (export "read-beside-sync") (param $n i32) (result i32)
      (global.set $end (call $get))
      (call $resume-later (call $thread-new (i32.const 0) (i32.const 0)))
      (call $read-sync (global.get $end) (i32.const 0) (local.get $n)))
    (func (export "read-cancel") (param $n i32) (result i32)
      (local $status i32)
      (global.set $end (call $get))
      (local.set $status (call $read (global.get $end) (i32.const 0) (local.get $n)))
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (call $cancel-read (global.get $end)))
    (func (export "read-again") (result i32)
      (call $await (global.get $end) (call $read (global.get $end) (i32.const 0) (i32.const 1))))
    (func (export "cancel-again") (result i32)
      (call $cancel-read (global.get $end)))
    (func (export "cancel-again-sync") (result i32)
      (call $cancel-read-sync (global.get $end)))
    (func (export "grow") (result i32)
      (memory.grow (i32.const 1)))
    (func (export "byte") (param $at i32) (result i32)
      (i32.load8_u (local.get $at)))
    (func (export "write") (result i32)
      (local $pair i64) (local $w i32)
      (local.set $pair (call $new))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $take (i32.wrap_i64 (local.get $pair)))
      (i32.store8 (i32.const 0) (i32.const 1))
      (i32.store8 (i32.const 1) (i32.const 2))
      (i32.store8 (i32.const 2) (i32.const 3))
      (call $await (local.get $w) (call $write (local.get $w) (i32.const 0) (i32.const 3))))
    (func (export "write-cancel") (result i32)
      (local $pair i64) (local $w i32) (local $status i32)
      (local.set $pair (call $new))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $take (i32.wrap_i64 (local.get $pair)))
      (i32.store8 (i32.const 0) (i32.const 1))
      (i32.store8 (i32.const 1) (i32.const 2))
      (i32.store8 (i32.const 2) (i32.const 3))
      (local.set $status (call $write (local.get $w) (i32.const 0) (i32.const 3)))
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (call $cancel-write (local.get $w)))
    (func (export "fread-cancel") (result i32)
      (local $f i32) (local $status i32)
      (local.set $f (call $get-future))
      (local.set $status (call $fread (local.get $f) (i32.const 0)))
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (call $fcancel-read (local.get $f)))
    (func (export "drop-again")
      (call $drop-readable (global.get $end)))
    (func (export "forward-hosts")
      (local $pair i64)
      (local.set $pair (call $new))
      (call $take (i32.wrap_i64 (local.get $pair)))
      (call $forward (call $get) (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32)))))
    (func (export "write-ignored") (result i32)
      (local $pair i64) (local $w i32)
      (local.set $pair (call $new))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $ignore (i32.wrap_i64 (local.get $pair)))
      (call $await (local.get $w) (call $write (local.get $w) (i32.const 0) (i32.const 3))))
    (func (export "write-ignored-async") (result i32)
      (local $pair i64) (local $w i32)
      (local.set $pair (call $new))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $ignore-async (i32.wrap_i64 (local.get $pair)))
      (call $await (local.get $w) (call $write (local.get $w) (i32.const 0) (i32.const 3))))
    (func (export "nest") (result i32)
      (call $nest (call $get)))
    (func (export "fread") (result i32)
      (local $f i32)
      (local.set $f (call $get-future))
      (call $await (local.get $f) (call $fread (local.get $f) (i32.const 0))))
    (func (export "fwrite") (result i32)
      (local $pair i64) (local $w i32)
      (local.set $pair (call $fnew))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $take-future (i32.wrap_i64 (local.get $pair)))
      (i32.store (i32.const 0) (i32.const 5))
      (call $await (local.get $w) (call $fwrite (local.get $w) (i32.const 0))))
    (func (export "fwrite-cancel") (result i32)
      (local $pair i64) (local $w i32) (local $status i32)
      (local.set $pair (call $fnew))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (i32.store (i32.const 0) (i32.const 5))
      (local.set $status (call $fwrite (local.get $w) (i32.const 0)))
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (call $take-future (i32.wrap_i64 (local.get $pair)))
      (call $fcancel-write (local.get $w))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "t" (table $libc "t"))
    (export "get" (func $get))
    (export "get-future" (func $get-future))
    (export "take" (func $take))
    (export "ignore" (func $ignore))
    (export "ignore-async" (func $ignore-async))
    (export "nest" (func $nest))
    (export "take-future" (func $take-future))
    (export "new" (func $new))
    (export "read" (func $read))
    (export "read-sync" (func $read-sync))
    (export "write" (func $write))
    (export "cancel-read" (func $cancel-read))
    (export "cancel-read-sync" (func $cancel-read-sync))
    (export "cancel-write" (func $cancel-write))
    (export "drop-readable" (func $drop-readable))
    (export "forward" (func $forward))
    (export "fcancel-read" (func $fcancel-read))
    (export "fread" (func $fread))
    (export "fnew" (func $fnew))
    (export "fwrite" (func $fwrite))
    (export "fcancel-write" (func $fcancel-write))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))
    (export "thread-new" (func $thread-new))
    (export "resume-later" (func $resume-later))))))
  (func (export "read") (param "n" u32) (result u32) (canon lift (core func $i "read")))
  (func (export "read-beside") (param "n" u32) (result u32) (canon lift (core func $i "read-beside")))
  (func (export "read-beside-sync") (param "n" u32) (result u32)
    (canon lift (core func $i "read-beside-sync")))
  (func (export "read-cancel") (param "n" u32) (result u32) (canon lift (core func $i "read-cancel")))
  (func (export "read-again") (result u32) (canon lift (core func $i "read-again")))
  (func (export "cancel-again") (result u32) (canon lift (core func $i "cancel-again")))
  (func (export "cancel-again-sync") (result u32) (canon lift (core func $i "cancel-again-sync")))
  (func (export "grow") (result u32) (canon lift (core func $i "grow")))
  (func (export "byte") (param "at" u32) (result u32) (canon lift (core func $i "byte")))
  (func (export "write") (result u32) (canon lift (core func $i "write")))
  (func (export "write-cancel") (result u32) (canon lift (core func $i "write-cancel")))
  (func (export "fread-cancel") (result u32) (canon lift (core func $i "fread-cancel")))
  (func (export "drop-again") (canon lift (core func $i "drop-again")))
  (func (export "forward-hosts") (canon lift (core func $i "forward-hosts")))
  (func (export "write-ignored") (result u32) (canon lift (core func $i "write-ignored")))
  (func (export "write-ignored-async") (result u32) (canon lift (core func $i "write-ignored-async")))
  (func (export "nest") (result u32) (canon lift (core func $i "nest")))
  (func (export "fread") (result u32) (canon lift (core func $i "fread")))
  (func (export "fwrite") (result u32) (canon lift (core func $i "fwrite")))
  (func (export "fwrite-cancel") (result u32) (canon lift (core func $i "fwrite-cancel"))))
)" };

/// The bytes of the component @p source gives as text; the text must compile.
[[nodiscard]] std::vector<std::byte> componentText(std::string_view source)
{
    auto bytes =
        isoline::text::compileText(source, isoline::text::TextLimits {}, isoline::component::text::Forms);
    if (!bytes)
        UNSCOPED_INFO(std::format("{}:{}", bytes.error().position.line, bytes.error().position.column));
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// What one produce() was asked.
struct Ask
{
    uint32_t remaining = 0; ///< Destination::remaining().
    Finish finish {};       ///< The finish it was asked for.
};

/// A stream<u8> producer whose answers a test writes; it counts its calls, its asks and its destruction.
class Producer final: public IStreamProducer<uint8_t>
{
  public:
    using Body =
        std::function<std::expected<Progress, HostFailure>(Destination<uint8_t>&, Finish, Waker const&)>;

    explicit Producer(Body body, uint32_t* destroyed = nullptr):
        _body { std::move(body) }, _destroyed { destroyed }
    {
    }
    Producer(Producer const&) = delete;
    Producer& operator=(Producer const&) = delete;
    Producer(Producer&&) = delete;
    Producer& operator=(Producer&&) = delete;
    ~Producer() override
    {
        if (_destroyed != nullptr)
            ++*_destroyed;
    }

    [[nodiscard]] std::expected<Progress, HostFailure> produce(HostComponentContext&,
                                                               Destination<uint8_t>& destination,
                                                               Finish finish,
                                                               Waker const& waker) noexcept override
    {
        ++calls;
        asks.push_back(Ask { .remaining = destination.remaining(), .finish = finish });
        return _body(destination, finish, waker);
    }

    uint32_t calls = 0;       ///< How often it was asked.
    std::vector<Ask> asks {}; ///< What it was asked, in order.

  private:
    Body _body;
    uint32_t* _destroyed;
};

/// How a Rig defines `get` and `get-future`.
enum class Route : uint8_t
{
    Values, ///< By the Values route: `get` writes what Rig::makeStream makes.
    Typed,  ///< As typed host functions returning HostStream<uint8_t> and HostFuture<Unit>.
};

/// Charges @p store's live bytes until @p room are left.
/// @return What it charged, to release again.
[[nodiscard]] uint64_t fillBudget(ComponentStore& store, uint64_t room)
{
    auto& budget = *store.runtime().liveBytes();
    auto const taken = budget.available() - std::min(budget.available(), room);
    REQUIRE(budget.charge(taken).has_value());
    return taken;
}

/// The failure an embedder's host function reports in the rigs: @p code.
[[nodiscard]] HostFailure embedderFailure(uint32_t code)
{
    return HostFailure { .kind = isoline::runtime::HostFailureKind::Embedder,
                         .code = code,
                         .mismatch = std::nullopt };
}

/// A store of Guest: its `get` hands out a stream of the rig's producer, `get-future` a future of its
/// future producer, `take` pipes into its consumer, `take-future` into its future consumer.
struct Rig
{
    explicit Rig(Producer::Body body,
                 isoline::component::ComponentLimits const& limits = {},
                 Route route = Route::Values):
        store { std::make_unique<ComponentStore>(harness.store(limits)) },
        producer { std::make_shared<Producer>(std::move(body), &destroyed) }
    {
        auto& types = linker.types();
        auto const u8 = types.primitive(ValueKind::U8);
        auto const u32 = types.primitive(ValueKind::U32);
        auto const stream = types.intern(DefinedType { .kind = ValueKind::Stream, .children = { u8 } });
        auto const future = types.intern(DefinedType { .kind = ValueKind::Future, .children = {} });
        auto const futureU32 = types.intern(DefinedType { .kind = ValueKind::Future, .children = { u32 } });
        REQUIRE((stream && future && futureU32));
        using Result = std::expected<void, HostFailure>;
        if (route == Route::Typed)
            defineTypedGets();
        else
        {
            require(linker.defineFunction(
                "get",
                FunctionTypeSpec { .params = {}, .result = *stream },
                hostFunction(
                    [this](HostComponentContext& context, Values const&, ValueBuilder& results) -> Result {
                        auto made = makeStream(context);
                        if (!made)
                            return std::unexpected { made.error() };
                        results.endValue(*made);
                        return {};
                    })));
            require(linker.defineFunction(
                "get-future",
                FunctionTypeSpec { .params = {}, .result = *future },
                hostFunction(
                    [this](HostComponentContext& context, Values const&, ValueBuilder& results) -> Result {
                        auto made = HostFuture<Unit>::create(context.store(), futureProducer);
                        if (!made)
                            return std::unexpected { embedderFailure(1) };
                        results.endValue(made->handOver());
                        return {};
                    })));
        }
        auto streamSpec = FunctionTypeSpec { .params = {}, .result = std::nullopt };
        streamSpec.params.emplace_back("s", *stream);
        require(linker.defineFunction(
            "take",
            streamSpec,
            hostFunction([this](HostComponentContext& context, Values const& args, ValueBuilder&) -> Result {
                auto taken = HostStream<uint8_t>::adopt(context.store(), args.root(0).endValue());
                if (!taken)
                    return std::unexpected { HostFailure { .kind =
                                                               isoline::runtime::HostFailureKind::Embedder,
                                                           .code = 2,
                                                           .mismatch = std::nullopt } };
                auto piped = HostStream<uint8_t>::pipe(*taken, consumer);
                if (!piped)
                    return std::unexpected { HostFailure { .kind =
                                                               isoline::runtime::HostFailureKind::Embedder,
                                                           .code = 2,
                                                           .mismatch = std::nullopt } };
                return {};
            })));
        require(linker.defineFunction(
            "ignore",
            streamSpec,
            hostFunction([](HostComponentContext&, Values const&, ValueBuilder&) -> Result { return {}; })));
        auto nestSpec = FunctionTypeSpec { .params = {}, .result = u32 };
        nestSpec.params.emplace_back("s", *stream);
        require(linker.defineFunction(
            "nest",
            nestSpec,
            hostFunction(
                [this](HostComponentContext& context, Values const& args, ValueBuilder& results) -> Result {
                    // A call of its own first, whose argument end goes with it; then this call's end, still
                    // held.
                    auto const inner = call("write-ignored");
                    nestedAdopted =
                        HostStream<uint8_t>::adopt(context.store(), args.root(0).endValue()).has_value();
                    results.scalar(inner.value_or(0));
                    return {};
                })));
        auto asyncSpec = streamSpec;
        asyncSpec.asyncness = isoline::component::binary::Asyncness::Async;
        require(linker.defineAsyncFunction("ignore-async", asyncSpec, std::make_shared<AsyncIgnore>(*this)));
        auto futureSpec = FunctionTypeSpec { .params = {}, .result = std::nullopt };
        futureSpec.params.emplace_back("f", *futureU32);
        require(linker.defineFunction(
            "take-future",
            futureSpec,
            hostFunction([this](HostComponentContext& context, Values const& args, ValueBuilder&) -> Result {
                auto taken = HostFuture<uint32_t>::adopt(context.store(), args.root(0).endValue());
                if (!taken)
                    return std::unexpected { HostFailure { .kind =
                                                               isoline::runtime::HostFailureKind::Embedder,
                                                           .code = 2,
                                                           .mismatch = std::nullopt } };
                auto piped = HostFuture<uint32_t>::pipe(*taken, futureConsumer);
                if (!piped)
                    return std::unexpected { HostFailure { .kind =
                                                               isoline::runtime::HostFailureKind::Embedder,
                                                           .code = 2,
                                                           .mismatch = std::nullopt } };
                return {};
            })));
        instance = instanceOf(store->instantiate(component, linker));
    }

    /// Defines `get` and `get-future` as typed host functions, whose results are HostStream and HostFuture
    /// rows.
    void defineTypedGets()
    {
        using isoline::component::api::typed::functionType;
        using isoline::component::api::typed::makeTypedHostFunction;
        auto const streamSpec = functionType<HostStream<uint8_t>()>(linker);
        auto const futureSpec = functionType<HostFuture<Unit>()>(linker);
        REQUIRE((streamSpec && futureSpec));
        require(linker.defineFunction("get",
                                      *streamSpec,
                                      makeTypedHostFunction<HostStream<uint8_t>()>(
                                          [this](HostComponentContext& context) noexcept
                                              -> std::expected<HostStream<uint8_t>, HostFailure> {
                                              auto made =
                                                  HostStream<uint8_t>::create(context.store(), producer);
                                              if (!made)
                                                  return std::unexpected { embedderFailure(1) };
                                              return std::move(*made);
                                          })));
        require(linker.defineFunction(
            "get-future",
            *futureSpec,
            makeTypedHostFunction<HostFuture<Unit>()>([this](HostComponentContext& context) noexcept
                                                          -> std::expected<HostFuture<Unit>, HostFailure> {
                auto made = HostFuture<Unit>::create(context.store(), futureProducer);
                if (!made)
                    return std::unexpected { embedderFailure(1) };
                return std::move(*made);
            })));
    }

    /// Calls the export @p name with @p args (u32 each).
    [[nodiscard]] std::expected<uint32_t, isoline::component::api::ComponentCallError> call(
        std::string_view name, std::vector<uint32_t> const& args = {})
    {
        auto const function = lookup(*instance, name);
        REQUIRE(function.has_value());
        auto builder = instance->argumentsFor(*function);
        REQUIRE(builder.has_value());
        for (auto const arg: args)
            builder->scalar(arg);
        auto built = builder->finish();
        REQUIRE(built.has_value());
        auto const called = instance->call(*function, *built);
        if (!called)
            return std::unexpected { called.error() };
        return called->root(0).scalar<uint32_t>();
    }

    /// The guest's byte at @p at.
    [[nodiscard]] uint32_t byte(uint32_t at)
    {
        auto const loaded = call("byte", { at });
        REQUIRE(loaded.has_value());
        return *loaded;
    }

    /// `ignore-async`: runs the rig's asyncIgnore.
    class AsyncIgnore final: public IAsyncHostComponentFunction
    {
      public:
        explicit AsyncIgnore(Rig& rig) noexcept: _rig { &rig } {}

        [[nodiscard]] std::expected<void, HostFailure> start(
            HostComponentContext& context,
            Values args,
            std::shared_ptr<IHostCompletion> completion) noexcept override
        {
            return _rig->asyncIgnore(context, std::move(args), std::move(completion));
        }

      private:
        Rig* _rig;
    };

    /// A stream<u8> consumer that keeps what it reads directly, or answers as its body does.
    class Consumer final: public IStreamConsumer<uint8_t>
    {
      public:
        using Body =
            std::function<std::expected<Progress, HostFailure>(Source<uint8_t>&, Finish, Waker const&)>;

        [[nodiscard]] std::expected<Progress, HostFailure> consume(HostComponentContext&,
                                                                   Source<uint8_t>& source,
                                                                   Finish finish,
                                                                   Waker const& waker) noexcept override
        {
            asks.push_back(Ask { .remaining = source.remaining(), .finish = finish });
            if (body)
                return body(source, finish, waker);
            readInto(source, received);
            return Progress::Completed;
        }

        std::vector<uint8_t> received {}; ///< What it read.
        std::vector<Ask> asks {};         ///< What it was asked, in order.
        Body body {};                     ///< Its answers, when set.
    };

    /// A future producer that resolves at once, or answers as its body does.
    class UnitProducer final: public IFutureProducer<Unit>
    {
      public:
        using Answer =
            std::expected<std::variant<FuturePending, Unit, isoline::component::api::FutureCancelled>,
                          HostFailure>;
        using Body = std::function<Answer(Finish, Waker const&)>;

        [[nodiscard]] Answer produce(HostComponentContext&,
                                     Finish finish,
                                     Waker const& waker) noexcept override
        {
            ++calls;
            if (body)
                return body(finish, waker);
            return Unit {};
        }

        uint32_t calls = 0; ///< How often it was asked.
        Body body {};       ///< Its answers, when set.
    };

    /// A future<u32> consumer that keeps what it takes.
    class ValueConsumer final: public IFutureConsumer<uint32_t>
    {
      public:
        [[nodiscard]] std::expected<void, HostFailure> consume(HostComponentContext&,
                                                               uint32_t value) noexcept override
        {
            taken = value;
            return {};
        }

        std::optional<uint32_t> taken {}; ///< What it took.
    };

    ApiHarness harness {};
    Linker linker { isoline::component::api::ComponentConfig {} };
    isoline::component::api::Component component { harness.load(
        componentText(Guest),
        isoline::component::api::ComponentConfig {
            .features =
                isoline::component::runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Reference)
                    .features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins)
                    .with(isoline::component::ComponentFeature::Forward)
                    .with(isoline::component::ComponentFeature::Threading) }) };
    std::unique_ptr<ComponentStore> store;
    uint32_t destroyed = 0;     ///< How often the producer was destroyed.
    bool nestedAdopted = false; ///< Whether `nest` adopted its argument's end after its inner call.
    std::shared_ptr<Producer> producer;
    std::shared_ptr<Consumer> consumer = std::make_shared<Consumer>();
    std::shared_ptr<UnitProducer> futureProducer = std::make_shared<UnitProducer>();
    std::shared_ptr<ValueConsumer> futureConsumer = std::make_shared<ValueConsumer>();
    std::optional<ComponentInstance> instance {};
    /// What `get` hands out, by the Values route: by default a stream of the producer.
    std::function<std::expected<isoline::component::canonical::EndValue, HostFailure>(HostComponentContext&)>
        makeStream = [producer = this->producer](HostComponentContext& context)
        -> std::expected<isoline::component::canonical::EndValue, HostFailure> {
        auto made = HostStream<uint8_t>::create(context.store(), producer);
        if (!made)
            return std::unexpected { embedderFailure(1) };
        return made->handOver();
    };
    /// `ignore-async`'s body: by default it resolves at once, the end it is passed ignored.
    std::function<std::expected<void, HostFailure>(
        HostComponentContext&, Values, std::shared_ptr<IHostCompletion>)>
        asyncIgnore = [](HostComponentContext&, Values, std::shared_ptr<IHostCompletion> const& completion) {
            completion->resolve([](ValueBuilder&) -> std::expected<void, HostFailure> { return {}; });
            return std::expected<void, HostFailure> {};
        };
};

/// The trap code of @p called's failure; none when it did not trap.
[[nodiscard]] std::optional<isoline::component::canonical::TrapCode> trapCodeOf(
    std::expected<uint32_t, isoline::component::api::ComponentCallError> const& called)
{
    if (called.has_value())
        return std::nullopt;
    auto const* const trap = std::get_if<isoline::component::canonical::Trap>(&called.error().detail);
    if (trap == nullptr)
        return std::nullopt;
    return trap->code;
}

/// A copy's payload: @p result with @p progress above it.
[[nodiscard]] constexpr uint32_t payload(uint32_t result, uint32_t progress)
{
    return result | (progress << 4U);
}

} // namespace

TEST_CASE("HostStreams.producerFillsGuestRead")
{
    auto rig = Rig {
        [](Destination<uint8_t>& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            std::ignore = writeText(destination, "hello");
            return Progress::Completed;
        }
    };
    CHECK(rig.call("read", { 8 }) == payload(0, 5));
    auto text = std::string {};
    for (auto const at: std::views::iota(uint32_t { 0 }, uint32_t { 5 }))
        text.push_back(static_cast<char>(rig.byte(at)));
    CHECK(text == "hello");
}

TEST_CASE("HostStreams.producerAskedForAtMostRemaining")
{
    auto accepted = std::optional<uint32_t> {};
    auto rig = Rig {
        [&](Destination<uint8_t>& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            auto const elements = std::array<uint8_t, 5> { 1, 2, 3, 4, 5 };
            auto const written = destination.write(elements);
            if (written)
                accepted = *written;
            return Progress::Completed;
        }
    };
    CHECK(rig.call("read", { 3 }) == payload(0, 3));
    REQUIRE(rig.producer->asks.size() == 1);
    CHECK(rig.producer->asks[0].remaining == 3);
    CHECK(accepted == 3);
    CHECK(rig.byte(2) == 3);
}

TEST_CASE("HostStreams.pendingThenWakeFromThread", "[threading]")
{
    auto buffered = std::make_shared<std::atomic<bool>>(false);
    auto waker = std::optional<Waker> {};
    auto thread = JoiningThread {};
    auto rig = Rig { [&](Destination<uint8_t>& destination,
                         Finish,
                         Waker const& given) -> std::expected<Progress, HostFailure> {
        if (!buffered->load())
        {
            waker = given;
            thread = JoiningThread { [buffered, given] {
                std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
                buffered->store(true);
                given.wake();
            } };
            return Progress::Pending;
        }
        auto const nine = std::array<uint8_t, 1> { 9 };
        std::ignore = destination.write(nine);
        return Progress::Completed;
    } };
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    CHECK(rig.call("read", { 4 }) == payload(0, 1));
    CHECK(rig.producer->calls == 2);
    CHECK(rig.byte(0) == 9);
}

TEST_CASE("HostStreams.zeroLengthReadProbe")
{
    auto rig = Rig {
        [](Destination<uint8_t>& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            CHECK(destination.remaining() == 0);
            return Progress::Completed;
        }
    };
    CHECK(rig.call("read", { 0 }) == 0);
    CHECK(rig.producer->calls == 1);
}

TEST_CASE("HostStreams.cancelAsksFinish")
{
    auto rig =
        Rig { [](Destination<uint8_t>&, Finish finish, Waker const&) -> std::expected<Progress, HostFailure> {
            return finish == Finish::Yes ? Progress::Cancelled : Progress::Pending;
        } };
    CHECK(rig.call("read-cancel", { 4 }) == payload(2, 0));
    REQUIRE(rig.producer->asks.size() == 2);
    CHECK(rig.producer->asks[1].finish == Finish::Yes);
}

TEST_CASE("HostStreams.cancelWhilePendingIsImmediate")
{
    auto waker = std::optional<Waker> {};
    auto rig =
        Rig { [&](Destination<uint8_t>&, Finish, Waker const& given) -> std::expected<Progress, HostFailure> {
            waker = given;
            return Progress::Pending;
        } };
    CHECK(rig.call("read-cancel", { 4 }) == payload(2, 0));
    REQUIRE(waker.has_value());
    waker->wake();
    auto const ticked = rig.store->tick();
    CHECK(ticked.has_value());
    CHECK(rig.producer->calls == 2);
}

TEST_CASE("HostStreams.cancelledUnaskedIsResultMismatch")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Cancelled;
    } };
    auto const called = rig.call("read", { 4 });
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<HostFailure>(&called.error().detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::runtime::HostFailureKind::ResultMismatch);
}

TEST_CASE("HostStreams.droppedEndsStream")
{
    auto rig = Rig {
        [](Destination<uint8_t>& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            std::ignore = writeText(destination, "ab");
            return Progress::Dropped;
        }
    };
    CHECK(rig.call("read", { 8 }) == payload(1, 2));
    // The reader is Done: a read of it traps.
    CHECK_FALSE(rig.call("read-again").has_value());
    CHECK(rig.producer->calls == 1);
}

TEST_CASE("HostStreams.consumerReadsGuestWrite")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    CHECK(rig.call("write") == payload(0, 3));
    CHECK(rig.consumer->received == std::vector<uint8_t> { 1, 2, 3 });
}

TEST_CASE("HostStreams.ignoredArgumentEndIsDropped")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    // The host function neither adopts nor returns the end it is passed: it is dropped as it returns, so the
    // guest's write finds its reader gone (DROPPED, nothing written) rather than waiting for the store's end.
    auto const status = rig.call("write-ignored");
    REQUIRE(status.has_value());
    CHECK(*status == 1U);
}

TEST_CASE("HostStreams.argumentEndsSettledPerCall")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    // `nest` is passed an end and, before it settles it, makes a call of its own whose host function ignores
    // the end it is passed. Each call settles its own argument ends: the inner one's is dropped as it returns
    // (its guest's write finds its reader gone), and the outer one's is still the host's to adopt.
    auto const status = rig.call("nest");
    REQUIRE(status.has_value());
    CHECK(*status == 1U);
    CHECK(rig.nestedAdopted);
}

TEST_CASE("HostStreams.ignoredAsyncArgumentEndIsDropped")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    // The async host function settles on the store's next turn, not in its start, and never adopts the end
    // it is passed: the end is dropped once the call settles, so the guest's write finds its reader gone.
    auto deferred = std::optional<std::expected<void, isoline::component::canonical::Trap>> {};
    rig.asyncIgnore =
        [&deferred](HostComponentContext& context,
                    Values,
                    std::shared_ptr<IHostCompletion> completion) -> std::expected<void, HostFailure> {
        deferred = context.deferToNextTurn(
            [completion = std::move(completion)](HostComponentContext&) -> std::expected<void, HostFailure> {
                completion->resolve([](ValueBuilder&) -> std::expected<void, HostFailure> { return {}; });
                return {};
            });
        return {};
    };
    auto const status = rig.call("write-ignored-async");
    REQUIRE(deferred.has_value());
    CHECK(deferred->has_value());
    REQUIRE(status.has_value());
    CHECK(*status == 1U);
}

TEST_CASE("HostStreams.produceReentersStore")
{
    // produce() runs inside the guest's stream.read, and calls back into the store synchronously: a plain
    // export runs, and the guest's own stream.read on the end being served traps.
    Rig* self = nullptr;
    auto nested = std::optional<std::expected<uint32_t, isoline::component::api::ComponentCallError>> {};
    auto reread = std::optional<std::expected<uint32_t, isoline::component::api::ComponentCallError>> {};
    auto rig =
        Rig { [&](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            nested = self->call("byte", { 0 });
            reread = self->call("read-again");
            return Progress::Completed;
        } };
    self = &rig;
    std::ignore = rig.call("read", { 4 });
    REQUIRE(nested.has_value());
    CHECK(nested->has_value());
    REQUIRE(reread.has_value());
    REQUIRE_FALSE(reread->has_value());
    auto const* const trap = std::get_if<isoline::component::canonical::Trap>(&reread->error().detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == isoline::component::canonical::TrapCode::ConcurrentFutureStreamOp);
}

TEST_CASE("HostStreams.nestedCancelOfServedReadIsLeftToTheServe")
{
    // produce() calls an export that cancels the very read it serves (C1's first path). The serve is never
    // re-entered: the cancel returns BLOCKED, produce() goes on writing into the guest's buffer, which is
    // still there, and once it answered Pending it is asked to finish, after it returned, not inside it.
    Rig* self = nullptr;
    auto depth = 0U;
    auto deepest = 0U;
    auto nested = std::optional<std::expected<uint32_t, isoline::component::api::ComponentCallError>> {};
    auto rig = Rig { [&](Destination<uint8_t>& destination,
                         Finish finish,
                         Waker const&) -> std::expected<Progress, HostFailure> {
        ++depth;
        deepest = std::max(deepest, depth);
        auto progress = Progress::Cancelled;
        if (finish == Finish::No)
        {
            nested = self->call("cancel-again");
            std::ignore = writeText(destination, "ab");
            progress = Progress::Pending;
        }
        --depth;
        return progress;
    } };
    self = &rig;
    CHECK(rig.call("read", { 4 }) == payload(2, 2));
    REQUIRE(nested.has_value());
    CHECK(nested->value_or(0) == 0xFFFF'FFFFU); // BLOCKED
    CHECK(deepest == 1U);
    REQUIRE(rig.producer->asks.size() == 2);
    CHECK(rig.producer->asks[1].finish == Finish::Yes);
    CHECK(rig.producer->asks[1].remaining == 2U);
    CHECK(rig.byte(1) == static_cast<uint32_t>('b'));
}

TEST_CASE("HostStreams.nestedSyncCancelOfServedReadCannotWait")
{
    // produce() calls an export that cancels the very read it serves synchronously: the cancel waits for the
    // serve's answer, which waits for the export to return. Nothing can make progress, and the export's
    // sync-callee loop traps (D10), as it would for any wait nothing can end.
    Rig* self = nullptr;
    auto nested = std::optional<std::expected<uint32_t, isoline::component::api::ComponentCallError>> {};
    auto rig = Rig {
        [&](Destination<uint8_t>& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            if (!nested)
                nested = self->call("cancel-again-sync");
            std::ignore = writeText(destination, "a");
            return Progress::Completed;
        }
    };
    self = &rig;
    std::ignore = rig.call("read", { 4 });
    REQUIRE(nested.has_value());
    REQUIRE_FALSE(nested->has_value());
    auto const* const trap = std::get_if<isoline::component::canonical::Trap>(&nested->error().detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == isoline::component::canonical::TrapCode::BlockSync);
    CHECK(rig.producer->calls == 1U);
}

TEST_CASE("HostStreams.syncCancelFromAnotherStackWaitsForTheServe")
{
    // produce() calls an export that blocks until the store's next turn; that call's loop runs the reading
    // instance's other thread, whose synchronous cancel of the read being served runs on a stack of its own,
    // not the serve's: it waits (as definitions.py's sync cancel_copy, and Wasmtime 51's, do), the serve asks
    // the producer to finish once it answered, and the cancel returns what the copy ended with. An
    // asynchronous read, whose event is the cancel's, returns BLOCKED; a synchronous one would wait beside
    // the cancel for that one event, and traps.
    auto const name = GENERATE(as<std::string_view> {}, "read-beside", "read-beside-sync");
    CAPTURE(name);
    Rig* self = nullptr;
    auto nested = std::optional<std::expected<uint32_t, isoline::component::api::ComponentCallError>> {};
    auto rig = Rig { [&](Destination<uint8_t>& destination,
                         Finish finish,
                         Waker const&) -> std::expected<Progress, HostFailure> {
        if (finish == Finish::Yes)
            return Progress::Cancelled;
        nested = self->call("write-ignored-async");
        std::ignore = writeText(destination, "ab");
        return Progress::Pending;
    } };
    self = &rig;
    rig.asyncIgnore = [](HostComponentContext& context,
                         Values,
                         std::shared_ptr<IHostCompletion> completion) -> std::expected<void, HostFailure> {
        auto deferred = context.deferToNextTurn(
            [completion = std::move(completion)](HostComponentContext&) -> std::expected<void, HostFailure> {
                completion->resolve([](ValueBuilder&) -> std::expected<void, HostFailure> { return {}; });
                return {};
            });
        CHECK(deferred.has_value());
        return {};
    };
    auto const read = rig.call(name, { 4 });
    REQUIRE(nested.has_value());
    CHECK(nested->has_value());
    REQUIRE(rig.producer->asks.size() == 2);
    CHECK(rig.producer->asks[1].finish == Finish::Yes);
    if (name == "read-beside-sync")
    {
        CHECK(trapCodeOf(read) == isoline::component::canonical::TrapCode::ConcurrentFutureStreamOp);
        return;
    }
    CHECK(read == 0xFFFF'FFFFU); // BLOCKED
    REQUIRE(rig.store->tick().has_value());
    CHECK_FALSE(rig.store->isLockedDown());
    CHECK(rig.byte(100) == payload(2, 2));
}

TEST_CASE("HostStreams.selfWakeDrainedInsideBlockingExportIsLeftToTheServe")
{
    // produce() wakes its own end, then calls an export that blocks until the store's next turn, whose loop
    // drains the wake (C1's second path). The serve is never re-entered: the wake is remembered, and once
    // produce() answered Pending it is asked again, after it returned.
    Rig* self = nullptr;
    auto depth = 0U;
    auto deepest = 0U;
    auto nested = std::optional<std::expected<uint32_t, isoline::component::api::ComponentCallError>> {};
    auto rig = Rig { [&](Destination<uint8_t>& destination,
                         Finish,
                         Waker const& waker) -> std::expected<Progress, HostFailure> {
        ++depth;
        deepest = std::max(deepest, depth);
        auto progress = Progress::Completed;
        if (!nested)
        {
            waker.wake();
            nested = self->call("write-ignored-async");
            std::ignore = writeText(destination, "ab");
            progress = Progress::Pending;
        }
        else
            std::ignore = writeText(destination, "c");
        --depth;
        return progress;
    } };
    self = &rig;
    rig.asyncIgnore = [](HostComponentContext& context,
                         Values,
                         std::shared_ptr<IHostCompletion> completion) -> std::expected<void, HostFailure> {
        auto deferred = context.deferToNextTurn(
            [completion = std::move(completion)](HostComponentContext&) -> std::expected<void, HostFailure> {
                completion->resolve([](ValueBuilder&) -> std::expected<void, HostFailure> { return {}; });
                return {};
            });
        CHECK(deferred.has_value());
        return {};
    };
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    CHECK(rig.call("read", { 4 }) == payload(0, 3));
    REQUIRE(nested.has_value());
    CHECK(nested->has_value());
    CHECK(deepest == 1U);
    REQUIRE(rig.producer->asks.size() == 2);
    CHECK(rig.producer->asks[1].finish == Finish::No);
    CHECK(rig.producer->asks[1].remaining == 2U);
    CHECK(rig.byte(2) == static_cast<uint32_t>('c'));
}

TEST_CASE("HostStreams.directBytesWithStoreEntryIsAContractViolation", "[.contract]")
{
    // writeDirect()'s bytes cannot go stale: guest code could grow and move the memory under them, so the
    // store may not be entered while its callable runs (runtime::NoStoreEntry), here by an export that grows
    // the memory. Hidden: CTest runs it alone and expects the report
    // (isoline_component_contract_host_stream_direct_reenters).
    requireDirectBuffers();
    isoline::runtime::testing::ReportedContractChecks const checks;
    Rig* self = nullptr;
    // Generic, so that the direct call is instantiated only where the host offers it.
    auto rig = Rig { [&]<typename Buffer>(
                         Buffer& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        if constexpr (HasDirect<Buffer>)
            std::ignore = destination.writeDirect([&](std::span<std::byte> bytes) {
                std::ignore = self->call("grow");
                bytes[0] = std::byte { 1 };
                return uint32_t { 1 };
            });
        return Progress::Completed;
    } };
    self = &rig;
    std::ignore = rig.call("read", { 4 });
    FAIL("a host's direct bytes outlived a call into the store");
}

TEST_CASE("HostStreams.hostEndsCappedByMaxHostOwns")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
                        return Progress::Completed;
                    },
                     isoline::component::ComponentLimits { .maxHostOwns = 2 } };
    auto const first = HostStream<uint8_t>::create(*rig.store, rig.producer);
    auto const second = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE((first.has_value() && second.has_value()));
    auto const third = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE_FALSE(third.has_value());
    CHECK(third.error().failure == ComponentCallFailure::ResourceExhausted);
}

TEST_CASE("HostStreams.argumentEndsCappedByMaxHostOwns")
{
    // The ends lifted into a host call's arguments are the host's, within maxHostOwns as its owns and its own
    // ends are. A host stream takes the one place there is; `write` passes its stream's readable end to
    // `take`: past the cap no one holds it, so it is dropped and the call fails ResourceExhausted.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
                        return Progress::Completed;
                    },
                     isoline::component::ComponentLimits { .maxHostOwns = 1 } };
    auto const held = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE(held.has_value());
    auto const called = rig.call("write");
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure == ComponentCallFailure::ResourceExhausted);
    CHECK(rig.consumer->received.empty());
}

TEST_CASE("HostStreams.closeFreesItsPlace")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
                        return Progress::Completed;
                    },
                     isoline::component::ComponentLimits { .maxHostOwns = 1 } };
    auto first = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE(first.has_value());
    CHECK(first->close().has_value());
    CHECK(first->isEmpty());
    auto const again = first->close();
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().failure == ComponentCallFailure::ArgumentMismatch);
    CHECK(HostStream<uint8_t>::create(*rig.store, rig.producer).has_value());
}

TEST_CASE("HostStreams.destructionCloses")
{
    auto destroyed = uint32_t { 0 };
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
                        return Progress::Completed;
                    },
                     isoline::component::ComponentLimits { .maxHostOwns = 1 } };
    {
        auto producer = std::make_shared<Producer>(
            [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
                return Progress::Completed;
            },
            &destroyed);
        auto const stream = HostStream<uint8_t>::create(*rig.store, std::move(producer));
        REQUIRE(stream.has_value());
        CHECK(destroyed == 0);
    }
    // The handle dropped its end, whose writer in the host's place went with it, and freed its place.
    CHECK(destroyed == 1);
    CHECK(HostStream<uint8_t>::create(*rig.store, rig.producer).has_value());
}

TEST_CASE("HostStreams.movedFromHoldsNothing")
{
    auto destroyed = uint32_t { 0 };
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto producer = std::make_shared<Producer>(
        [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            return Progress::Completed;
        },
        &destroyed);
    auto made = HostStream<uint8_t>::create(*rig.store, std::move(producer));
    REQUIRE(made.has_value());
    auto const end = made->end();
    auto& source = *made;
    auto moved = std::move(source);
    // The moved-from handle holds nothing, so its destruction drops nothing.
    CHECK(made->isEmpty());
    CHECK(moved.end() == end);
    CHECK(destroyed == 0);
    auto target = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE(target.has_value());
    *target = std::move(moved); // drops target's own end, takes moved's
    CHECK(target->end() == end);
    CHECK(destroyed == 0);
    CHECK(target->close().has_value());
    CHECK(destroyed == 1);
}

TEST_CASE("HostStreams.storeEndsFirst")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto stream = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE(stream.has_value());
    rig.store.reset();
    // The store ended the end: the handle does nothing as it goes, and close() says why.
    auto const closed = stream->close();
    REQUIRE_FALSE(closed.has_value());
    CHECK(closed.error().failure == ComponentCallFailure::StoreDeleted);
}

TEST_CASE("HostStreams.storeDropDestroysHostEnds")
{
    auto destroyed = uint32_t { 0 };
    {
        auto rig =
            Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
                return Progress::Completed;
            } };
        auto producer = std::make_shared<Producer>(
            [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
                return Progress::Completed;
            },
            &destroyed);
        auto const stream = HostStream<uint8_t>::create(*rig.store, std::move(producer));
        REQUIRE(stream.has_value());
        CHECK(destroyed == 0);
        rig.store.reset();
        CHECK(destroyed == 1);
    }
    CHECK(destroyed == 1);
}

TEST_CASE("HostFutures.unitFutureResolvesOnRead")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    CHECK(rig.call("fread") == 0);
}

TEST_CASE("HostFutures.consumerGetsValue")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    CHECK(rig.call("fwrite") == 0);
    CHECK(rig.futureConsumer->taken == 5);
}

TEST_CASE("Typed.hostStreamRowMatchesStreamType")
{
    auto arena = TypeArena { isoline::component::ComponentLimits {} };
    auto const u8 = arena.primitive(ValueKind::U8);
    auto const u16 = arena.primitive(ValueKind::U16);
    auto const ofU8 = arena.intern(DefinedType { .kind = ValueKind::Stream, .children = { u8 } });
    auto const ofU16 = arena.intern(DefinedType { .kind = ValueKind::Stream, .children = { u16 } });
    auto const futureOfU8 = arena.intern(DefinedType { .kind = ValueKind::Future, .children = { u8 } });
    REQUIRE((ofU8 && ofU16 && futureOfU8));
    CHECK(TypeOf<HostStream<uint8_t>>::matches(arena, *ofU8));
    CHECK_FALSE(TypeOf<HostStream<uint8_t>>::matches(arena, *ofU16));
    CHECK_FALSE(TypeOf<HostStream<uint8_t>>::matches(arena, *futureOfU8));
    CHECK(TypeOf<HostFuture<uint8_t>>::matches(arena, *futureOfU8));
}

TEST_CASE("Typed.hostFutureOfUnitRowHasNoPayload")
{
    // A future of no payload has no child: its row interns one, and matches it, not a future<u8>.
    auto linker = Linker { isoline::component::api::ComponentConfig {} };
    auto const spec = isoline::component::api::typed::functionType<HostFuture<Unit>()>(linker);
    REQUIRE(spec.has_value());
    REQUIRE(spec->result.has_value());
    auto const& types = linker.types();
    CHECK(types[*spec->result].kind == ValueKind::Future);
    CHECK(types[*spec->result].children.empty());
    auto arena = TypeArena { isoline::component::ComponentLimits {} };
    auto const unit = arena.intern(DefinedType { .kind = ValueKind::Future });
    auto const ofU8 = arena.intern(
        DefinedType { .kind = ValueKind::Future, .children = { arena.primitive(ValueKind::U8) } });
    REQUIRE((unit && ofU8));
    CHECK(TypeOf<HostFuture<Unit>>::matches(arena, *unit));
    CHECK_FALSE(TypeOf<HostFuture<Unit>>::matches(arena, *ofU8));
    CHECK_FALSE(TypeOf<HostFuture<uint8_t>>::matches(arena, *unit));
}

namespace
{

/// A guest of streams whose elements are not numbers, over the host's resource types `r` and `q` and its
/// `get-owns: func() -> stream<own<r>>`, `get-wrong: func() -> stream<own<q>>`, `take-owns: func(s:
/// stream<own<r>>)`, `get-strings: func() -> stream<string>` and `take-strings: func(s: stream<string>)`.
/// Its exports: `read(n)` reads n owns of `get-owns` into address 0 and returns the read's payload, waiting;
/// `read-wrong` reads 1 element of `get-wrong`; `drop-at(i)` drops the own at slot i; `relay(n)` reads n
/// owns of `get-owns`, gives a new stream's readable end to `take-owns` and writes them to it, returning the
/// write's payload; `relay-strings(n)` does the same for n strings of `get-strings` and `take-strings`.
constexpr auto ElementGuest = std::string_view { R"((component
  (import "r" (type $r (sub resource)))
  (import "q" (type $q (sub resource)))
  (type $s (stream (own $r)))
  (type $sq (stream (own $q)))
  (type $ss (stream string))
  (import "get-owns" (func $get-owns (result $s)))
  (import "get-wrong" (func $get-wrong (result $sq)))
  (import "take-owns" (func $take-owns (param "s" $s)))
  (import "get-strings" (func $get-strings (result $ss)))
  (import "take-strings" (func $take-strings (param "s" $ss)))
  (core module $libc
    (memory (export "mem") 1)
    (global $next (mut i32) (i32.const 1024))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (global.get $next))
      (global.set $next (i32.add (global.get $next) (local.get 3)))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $get-owns (canon lower (func $get-owns)))
  (core func $get-wrong (canon lower (func $get-wrong)))
  (core func $take-owns (canon lower (func $take-owns)))
  (core func $get-strings (canon lower (func $get-strings)))
  (core func $take-strings (canon lower (func $take-strings)))
  (core func $new (canon stream.new $s))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $read-q (canon stream.read $sq async (memory $mem)))
  (core func $new-s (canon stream.new $ss))
  (core func $read-s (canon stream.read $ss async (memory $mem) (realloc $realloc)))
  (core func $write-s (canon stream.write $ss async (memory $mem)))
  (core func $drop (canon resource.drop $r))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "get-owns" (func $get-owns (result i32)))
    (import "" "get-wrong" (func $get-wrong (result i32)))
    (import "" "take-owns" (func $take-owns (param i32)))
    (import "" "get-strings" (func $get-strings (result i32)))
    (import "" "take-strings" (func $take-strings (param i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "read-q" (func $read-q (param i32 i32 i32) (result i32)))
    (import "" "new-s" (func $new-s (result i64)))
    (import "" "read-s" (func $read-s (param i32 i32 i32) (result i32)))
    (import "" "write-s" (func $write-s (param i32 i32 i32) (result i32)))
    (import "" "drop" (func $drop (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 64)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 68)))
    (func (export "read") (param $n i32) (result i32)
      (local $e i32)
      (local.set $e (call $get-owns))
      (call $await (local.get $e) (call $read (local.get $e) (i32.const 0) (local.get $n))))
    (func (export "read-wrong") (result i32)
      (local $e i32)
      (local.set $e (call $get-wrong))
      (call $await (local.get $e) (call $read-q (local.get $e) (i32.const 0) (i32.const 1))))
    (func (export "drop-at") (param $i i32)
      (call $drop (i32.load (i32.mul (local.get $i) (i32.const 4)))))
    (func (export "relay") (param $n i32) (result i32)
      (local $e i32) (local $pair i64) (local $w i32)
      (local.set $e (call $get-owns))
      (drop (call $await (local.get $e) (call $read (local.get $e) (i32.const 0) (local.get $n))))
      (local.set $pair (call $new))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $take-owns (i32.wrap_i64 (local.get $pair)))
      (call $await (local.get $w) (call $write (local.get $w) (i32.const 0) (local.get $n))))
    (func (export "relay-strings") (param $n i32) (result i32)
      (local $e i32) (local $pair i64) (local $w i32)
      (local.set $e (call $get-strings))
      (drop (call $await (local.get $e) (call $read-s (local.get $e) (i32.const 0) (local.get $n))))
      (local.set $pair (call $new-s))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $take-strings (i32.wrap_i64 (local.get $pair)))
      (call $await (local.get $w) (call $write-s (local.get $w) (i32.const 0) (local.get $n)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "get-owns" (func $get-owns))
    (export "get-wrong" (func $get-wrong))
    (export "take-owns" (func $take-owns))
    (export "get-strings" (func $get-strings))
    (export "take-strings" (func $take-strings))
    (export "new" (func $new))
    (export "read" (func $read))
    (export "write" (func $write))
    (export "read-q" (func $read-q))
    (export "new-s" (func $new-s))
    (export "read-s" (func $read-s))
    (export "write-s" (func $write-s))
    (export "drop" (func $drop))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func (export "read") (param "n" u32) (result u32) (canon lift (core func $i "read")))
  (func (export "read-wrong") (result u32) (canon lift (core func $i "read-wrong")))
  (func (export "drop-at") (param "i" u32) (canon lift (core func $i "drop-at")))
  (func (export "relay") (param "n" u32) (result u32) (canon lift (core func $i "relay")))
  (func (export "relay-strings") (param "n" u32) (result u32) (canon lift (core func $i "relay-strings"))))
)" };

/// The host resource type `r` (and `q`, which no Own of the host's names).
struct Pane
{
};

/// Counts each resource's destructions, by representation.
class CountingDestructor final: public isoline::component::runtime::IHostResourceDestructor
{
  public:
    void destroy(uint32_t rep) noexcept override { ++destroyed[rep]; }

    std::map<uint32_t, uint32_t> destroyed {}; ///< How often each was destroyed.
};

/// A producer of the elements it was given: it writes as many as the guest takes, then keeps the rest.
template <typename T>
class ListProducer final: public IStreamProducer<T>
{
  public:
    [[nodiscard]] std::expected<Progress, HostFailure> produce(HostComponentContext&,
                                                               Destination<T>& destination,
                                                               Finish,
                                                               Waker const&) noexcept override
    {
        if (beforeWrite)
            beforeWrite();
        wrote = destination.write(std::span { elements });
        if (afterWrite)
            afterWrite();
        return Progress::Completed;
    }

    std::vector<T> elements {};           ///< What it writes; an Own the guest took is left empty.
    std::function<void()> beforeWrite {}; ///< Runs as it is asked, before it writes.
    std::function<void()> afterWrite {};  ///< Runs once it wrote.
    /// What its last write answered.
    std::optional<std::expected<uint32_t, isoline::component::canonical::Trap>> wrote {};
};

/// A consumer that keeps every element it reads.
template <typename T>
class ListConsumer final: public IStreamConsumer<T>
{
  public:
    [[nodiscard]] std::expected<Progress, HostFailure> consume(HostComponentContext&,
                                                               Source<T>& source,
                                                               Finish,
                                                               Waker const&) noexcept override
    {
        if (beforeRead)
            beforeRead();
        auto read = source.read(source.remaining());
        if (read)
            for (auto& element: *read)
                received.push_back(std::move(element));
        failure = source.failure();
        if (afterRead)
            afterRead();
        return Progress::Completed;
    }

    std::vector<T> received {};                                    ///< What it read.
    std::function<void()> beforeRead {};                           ///< Runs as it is asked, before it reads.
    std::function<void()> afterRead {};                            ///< Runs once it read.
    std::optional<isoline::component::canonical::Trap> failure {}; ///< The trap its last read ended in.
};

/// A store of ElementGuest: `get-owns` and `get-wrong` hand out streams of the owns producer (made by
/// `fill`, with owns of reps 1, 2 and 3), `take-owns` pipes into the owns consumer, `get-strings` hands out a
/// stream of the strings producer, `take-strings` pipes into the strings consumer.
struct ElementRig
{
    using Result = std::expected<void, HostFailure>;
    using OwnPane = isoline::component::api::typed::Own<Pane>;

    explicit ElementRig(isoline::component::ComponentLimits const& limits = {}):
        store { std::make_unique<ComponentStore>(harness.store(limits)) }
    {
        auto& types = linker.types();
        require(linker.defineResource("r", pane));
        require(linker.defineResource("q", other));
        auto const own = linker.ownType(pane);
        auto const ownQ = linker.ownType(other);
        REQUIRE((own && ownQ));
        auto const string = types.primitive(ValueKind::String);
        auto const owns = types.intern(DefinedType { .kind = ValueKind::Stream, .children = { *own } });
        auto const wrong = types.intern(DefinedType { .kind = ValueKind::Stream, .children = { *ownQ } });
        auto const strings = types.intern(DefinedType { .kind = ValueKind::Stream, .children = { string } });
        REQUIRE((owns && wrong && strings));
        auto const handOut = [](auto make) {
            return hostFunction(
                [make](HostComponentContext& context, Values const&, ValueBuilder& results) -> Result {
                    auto made = make(context.store());
                    if (!made)
                        return std::unexpected { failure() };
                    results.endValue(made->handOver());
                    return {};
                });
        };
        auto const makeOwns = [this](ComponentStore& target) {
            fill(target);
            return HostStream<OwnPane>::create(target, ownsProducer);
        };
        require(linker.defineFunction(
            "get-owns", FunctionTypeSpec { .params = {}, .result = *owns }, handOut(makeOwns)));
        require(linker.defineFunction(
            "get-wrong", FunctionTypeSpec { .params = {}, .result = *wrong }, handOut(makeOwns)));
        require(linker.defineFunction("get-strings",
                                      FunctionTypeSpec { .params = {}, .result = *strings },
                                      handOut([this](ComponentStore& target) {
                                          return HostStream<std::string>::create(target, stringsProducer);
                                      })));
        auto const takeInto = []<typename T>(std::shared_ptr<ListConsumer<T>> const& consumer) {
            return hostFunction(
                [consumer](HostComponentContext& context, Values const& args, ValueBuilder&) -> Result {
                    auto taken = HostStream<T>::adopt(context.store(), args.root(0).endValue());
                    if (!taken || !HostStream<T>::pipe(*taken, consumer))
                        return std::unexpected { failure() };
                    return {};
                });
        };
        auto ownsSpec = FunctionTypeSpec { .params = {}, .result = std::nullopt };
        ownsSpec.params.emplace_back("s", *owns);
        require(linker.defineFunction("take-owns", ownsSpec, takeInto(ownsConsumer)));
        auto stringsSpec = FunctionTypeSpec { .params = {}, .result = std::nullopt };
        stringsSpec.params.emplace_back("s", *strings);
        require(linker.defineFunction("take-strings", stringsSpec, takeInto(stringsConsumer)));
        instance = instanceOf(store->instantiate(component, linker));
    }

    /// The host failure a host function of the rig fails with.
    [[nodiscard]] static HostFailure failure()
    {
        return HostFailure { .kind = isoline::runtime::HostFailureKind::Embedder,
                             .code = 3,
                             .mismatch = std::nullopt };
    }

    /// Gives the owns producer owns of the reps 1, 2 and 3.
    void fill(ComponentStore& target)
    {
        for (auto const rep: { 1U, 2U, 3U })
        {
            auto own = isoline::component::api::typed::hostOwn<Pane>(target, resources, rep);
            REQUIRE(own.has_value());
            ownsProducer->elements.push_back(std::move(*own));
        }
    }

    /// Calls the export @p name with @p args (u32 each); its result, if it has one.
    [[nodiscard]] std::expected<uint32_t, isoline::component::api::ComponentCallError> call(
        std::string_view name, std::vector<uint32_t> const& args = {})
    {
        auto const function = lookup(*instance, name);
        REQUIRE(function.has_value());
        auto builder = instance->argumentsFor(*function);
        REQUIRE(builder.has_value());
        for (auto const arg: args)
            builder->scalar(arg);
        auto built = builder->finish();
        REQUIRE(built.has_value());
        auto const called = instance->call(*function, *built);
        if (!called)
            return std::unexpected { called.error() };
        return called->rootCount() == 0 ? 0U : called->root(0).scalar<uint32_t>();
    }

    /// Ends the store: what the host still holds is destroyed.
    void endStore()
    {
        instance.reset();
        store.reset();
    }

    std::shared_ptr<CountingDestructor> destructor = std::make_shared<CountingDestructor>();
    isoline::component::api::HostResourceType pane { "pane", destructor };
    isoline::component::api::HostResourceType other { "other", destructor };
    isoline::component::api::typed::ResourceTypes<Pane> resources { pane };
    ApiHarness harness {};
    Linker linker { isoline::component::api::ComponentConfig {} };
    isoline::component::api::Component component { harness.load(
        componentText(ElementGuest),
        isoline::component::api::ComponentConfig {
            .features =
                isoline::component::runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Reference)
                    .features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins) }) };
    std::unique_ptr<ComponentStore> store;
    std::shared_ptr<ListProducer<OwnPane>> ownsProducer = std::make_shared<ListProducer<OwnPane>>();
    std::shared_ptr<ListConsumer<OwnPane>> ownsConsumer = std::make_shared<ListConsumer<OwnPane>>();
    std::shared_ptr<ListProducer<std::string>> stringsProducer =
        std::make_shared<ListProducer<std::string>>();
    std::shared_ptr<ListConsumer<std::string>> stringsConsumer =
        std::make_shared<ListConsumer<std::string>>();
    std::optional<ComponentInstance> instance {};
};

} // namespace

TEST_CASE("HostStreams.producerOwnsHandedBackOnce")
{
    auto rig = ElementRig {};
    // The guest takes 2 of the 3 owns: those leave the host (their elements emptied), the third stays the
    // producer's. The guest drops its two; the store's end destroys the one the host still holds.
    CHECK(rig.call("read", { 2 }) == payload(0, 2));
    auto& elements = rig.ownsProducer->elements;
    REQUIRE(elements.size() == 3);
    CHECK(elements[0].isEmpty());
    CHECK(elements[1].isEmpty());
    CHECK_FALSE(elements[2].isEmpty());
    REQUIRE(rig.call("drop-at", { 0 }).has_value());
    REQUIRE(rig.call("drop-at", { 1 }).has_value());
    CHECK(rig.destructor->destroyed == std::map<uint32_t, uint32_t> { { 1, 1 }, { 2, 1 } });
    rig.endStore();
    CHECK(rig.destructor->destroyed == std::map<uint32_t, uint32_t> { { 1, 1 }, { 2, 1 }, { 3, 1 } });
}

TEST_CASE("HostStreams.producerOwnsBackWhenLoweringTraps")
{
    auto rig = ElementRig {};
    // An own of `r` into a stream of `q`'s owns: its lowering traps, the guest takes none, and the owns are
    // the host's again, so the store's end destroys each once.
    auto const read = rig.call("read-wrong");
    REQUIRE_FALSE(read.has_value());
    CHECK_FALSE(rig.ownsProducer->elements.front().isEmpty());
    CHECK(rig.destructor->destroyed.empty());
    rig.endStore();
    CHECK(rig.destructor->destroyed == std::map<uint32_t, uint32_t> { { 1, 1 }, { 2, 1 }, { 3, 1 } });
}

TEST_CASE("HostStreams.consumerHoldsReadOwns")
{
    auto rig = ElementRig {};
    // The guest relays 2 owns back to the host: the consumer holds them, and drops one; the store's end
    // destroys the other, and the producer's third, once each.
    CHECK(rig.call("relay", { 2 }) == payload(0, 2));
    auto& received = rig.ownsConsumer->received;
    REQUIRE(received.size() == 2);
    CHECK(received[0].rep() == 1);
    CHECK(isoline::component::api::typed::drop(*rig.store, received[0]).has_value());
    CHECK(rig.destructor->destroyed == std::map<uint32_t, uint32_t> { { 1, 1 } });
    rig.endStore();
    CHECK(rig.destructor->destroyed == std::map<uint32_t, uint32_t> { { 1, 1 }, { 2, 1 }, { 3, 1 } });
}

TEST_CASE("HostStreams.nonIntegerUsesLiftLower")
{
    static_assert(!HasDirect<Destination<std::string>>);
    static_assert(!HasDirect<Source<std::string>>);
    static_assert(!HasDirect<Destination<float>>);
    static_assert(!HasDirect<Source<double>>);
    static_assert(HasDirect<Destination<uint8_t>> == HostHasDirectBuffers);
    static_assert(HasDirect<Source<uint8_t>> == HostHasDirectBuffers);
    auto rig = ElementRig {};
    rig.stringsProducer->elements = { "ab", "", "cde" };
    // The strings go to the guest by lowering (its realloc) and come back by lifting.
    CHECK(rig.call("relay-strings", { 3 }) == payload(0, 3));
    CHECK(rig.stringsConsumer->received == std::vector<std::string> { "ab", "", "cde" });
}

TEST_CASE("HostStreams.writeOfNothingWritesNothing")
{
    auto rig = ElementRig {};
    rig.stringsProducer->elements = {};
    std::ignore = rig.call("relay-strings", { 1 });
    REQUIRE(rig.stringsProducer->wrote.has_value());
    CHECK(*rig.stringsProducer->wrote == 0U);

    auto owns = ElementRig {};
    owns.ownsProducer->beforeWrite = [&] {
        owns.ownsProducer->elements.clear();
    };
    std::ignore = owns.call("read", { 1 });
    REQUIRE(owns.ownsProducer->wrote.has_value());
    CHECK(*owns.ownsProducer->wrote == 0U);
}

TEST_CASE("HostStreams.writeOfAnEmptyOwnTraps")
{
    // An own taken already is none to write: the copy traps, and the elements beside it stay the host's.
    auto rig = ElementRig {};
    rig.ownsProducer->beforeWrite = [&] {
        rig.ownsProducer->elements[1] = ElementRig::OwnPane {};
    };
    CHECK_FALSE(rig.call("read", { 3 }).has_value());
    REQUIRE(rig.ownsProducer->wrote.has_value());
    REQUIRE_FALSE(rig.ownsProducer->wrote->has_value());
    CHECK(rig.ownsProducer->wrote->error().code == TrapCode::HostEndFailed);
    CHECK_FALSE(rig.ownsProducer->elements.front().isEmpty());
}

TEST_CASE("HostStreams.writeWithoutRoomForTheElementsTraps")
{
    // The elements' values are charged to the store's live bytes: with no room for them, none is written.
    auto rig = ElementRig {};

    SECTION("strings")
    {
        auto taken = uint64_t { 0 };
        rig.stringsProducer->elements = { std::string(4096, 'x') };
        rig.stringsProducer->beforeWrite = [&] {
            taken = fillBudget(*rig.store, 16);
        };
        rig.stringsProducer->afterWrite = [&] {
            rig.store->runtime().liveBytes()->release(taken);
        };
        CHECK_FALSE(rig.call("relay-strings", { 1 }).has_value());
        REQUIRE(rig.stringsProducer->wrote.has_value());
        REQUIRE_FALSE(rig.stringsProducer->wrote->has_value());
        CHECK(rig.stringsProducer->wrote->error().code == TrapCode::HostEndFailed);
    }

    SECTION("owns, which the host keeps")
    {
        auto taken = uint64_t { 0 };
        rig.ownsProducer->beforeWrite = [&] {
            taken = fillBudget(*rig.store, 0);
        };
        rig.ownsProducer->afterWrite = [&] {
            rig.store->runtime().liveBytes()->release(taken);
        };
        CHECK_FALSE(rig.call("read", { 3 }).has_value());
        REQUIRE(rig.ownsProducer->wrote.has_value());
        REQUIRE_FALSE(rig.ownsProducer->wrote->has_value());
        CHECK(rig.ownsProducer->wrote->error().code == TrapCode::HostEndFailed);
        CHECK_FALSE(rig.ownsProducer->elements.front().isEmpty());
    }
}

TEST_CASE("HostStreams.writeOfAnOwnTheHostDroppedTraps")
{
    // The producer's handle still names the own, but the host let go of it: there is none to hand over.
    auto rig = ElementRig {};
    rig.ownsProducer->beforeWrite = [&] {
        using isoline::component::api::typed::detail::HandleAccess;
        auto const own = rig.store->hostResource(rig.pane, 9, isoline::component::canonical::Ownership::Own);
        REQUIRE(own.has_value());
        rig.ownsProducer->elements.front() = HandleAccess::own<Pane>(*own);
        REQUIRE(rig.store->drop(*own).has_value());
    };
    CHECK_FALSE(rig.call("read", { 1 }).has_value());
    REQUIRE(rig.ownsProducer->wrote.has_value());
    REQUIRE_FALSE(rig.ownsProducer->wrote->has_value());
    CHECK(rig.ownsProducer->wrote->error().code == TrapCode::HostEndFailed);
    CHECK(rig.destructor->destroyed == std::map<uint32_t, uint32_t> { { 9, 1 } });
}

TEST_CASE("HostStreams.readWithoutRoomForTheElementsTraps")
{
    auto rig = ElementRig {};
    auto taken = uint64_t { 0 };
    rig.stringsProducer->elements = { std::string(4096, 'x') };
    rig.stringsConsumer->beforeRead = [&] {
        taken = fillBudget(*rig.store, 16);
    };
    rig.stringsConsumer->afterRead = [&] {
        rig.store->runtime().liveBytes()->release(taken);
    };
    CHECK_FALSE(rig.call("relay-strings", { 1 }).has_value());
    CHECK(rig.stringsConsumer->received.empty());
    REQUIRE(rig.stringsConsumer->failure.has_value());
    CHECK(rig.stringsConsumer->failure->code == TrapCode::LiveValueBytes);
}

TEST_CASE("HostStreams.readOwnsPastMaxHostOwnsTrap")
{
    // The owns a consumer reads join the host's: past its cap the read traps, and the store, locked down,
    // destroys them, once each.
    auto rig = ElementRig { isoline::component::ComponentLimits { .maxHostOwns = 4 } };
    rig.ownsConsumer->beforeRead = [&] {
        for (auto const rep: std::views::iota(10U, 20U))
            if (!rig.store->hostResource(rig.pane, rep, isoline::component::canonical::Ownership::Own))
                return;
    };
    CHECK_FALSE(rig.call("relay", { 2 }).has_value());
    CHECK(rig.ownsConsumer->received.empty());
    REQUIRE(rig.ownsConsumer->failure.has_value());
    CHECK(rig.ownsConsumer->failure->code == TrapCode::HostOwns);
    CHECK(rig.store->isLockedDown());
    rig.endStore();
    for (auto const rep: { 1U, 2U, 3U })
        CHECK(rig.destructor->destroyed[rep] == 1);
}

TEST_CASE("HostStreams.aStoreGoneOrLockedDownRefusesEachOperation")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto stream = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE(stream.has_value());
    auto const end = stream->end();

    SECTION("locked down")
    {
        rig.store->runtime().lockDown();
        auto const failures = std::vector {
            HostStream<uint8_t>::create(*rig.store, rig.producer).error().failure,
            HostStream<uint8_t>::adopt(*rig.store, end).error().failure,
            HostStream<uint8_t>::pipe(*stream, rig.consumer).error().failure,
            stream->close().error().failure,
        };
        CHECK(failures == std::vector(4, ComponentCallFailure::LockedDown));
    }

    SECTION("moved from")
    {
        auto const moved = ComponentStore { std::move(*rig.store) };
        CHECK(HostStream<uint8_t>::create(*rig.store, rig.producer).error().failure
              == ComponentCallFailure::StoreDeleted);
        CHECK(HostStream<uint8_t>::adopt(*rig.store, end).error().failure
              == ComponentCallFailure::StoreDeleted);
        // The untyped half, which the templates above call with a store they checked, checks it too.
        using isoline::component::api::HostEndAccess;
        using isoline::component::runtime::WaitableKind;
        CHECK(HostEndAccess::adopt(*rig.store, end, WaitableKind::ReadableStream).error().failure
              == ComponentCallFailure::StoreDeleted);
    }

    SECTION("gone")
    {
        rig.store.reset();
        CHECK(HostStream<uint8_t>::pipe(*stream, rig.consumer).error().failure
              == ComponentCallFailure::StoreDeleted);
        // Written to a value, the handle still names its end, though no store holds it.
        CHECK(isoline::component::api::HostEndAccess::handOverOf(*stream) == end);
    }
}

TEST_CASE("HostStreams.onlyAHeldEndIsAdoptedOrPiped")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto stream = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE(stream.has_value());
    // A handle holds the end: no second one adopts it.
    CHECK(HostStream<uint8_t>::adopt(*rig.store, stream->end()).error().failure
          == ComponentCallFailure::ArgumentMismatch);
    REQUIRE(stream->close().has_value());
    CHECK(HostStream<uint8_t>::pipe(*stream, rig.consumer).error().failure
          == ComponentCallFailure::ArgumentMismatch);
}

TEST_CASE("HostStreams.createWithoutRoomMakesNothing")
{
    // Whichever charge of the pair and its host side finds the budget full, nothing stays made.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto& budget = *rig.store->runtime().liveBytes();
    auto refusals = 0;
    for (auto const room: std::views::iota(uint64_t { 0 }, uint64_t { 128 }))
    {
        auto const taken = fillBudget(*rig.store, room * 8);
        auto const before = budget.live();
        auto made = HostStream<uint8_t>::create(*rig.store, rig.producer);
        if (!made)
        {
            ++refusals;
            CHECK(made.error().failure == ComponentCallFailure::ResourceExhausted);
            CHECK(budget.live() == before);
        }
        budget.release(taken);
        if (made)
            break;
    }
    CHECK(refusals > 1);
    CHECK(HostStream<uint8_t>::create(*rig.store, rig.producer).has_value());
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("HostStreams.pipeWithoutRoomLeavesTheEndHeld")
{
    isoline::fiber::testing::requireFiberBackends();
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto refused = std::optional<ComponentCallFailure> {};
    auto heldStill = false;
    auto piped = false;
    rig.asyncIgnore =
        [&](HostComponentContext& context,
            Values args,
            std::shared_ptr<IHostCompletion> const& completion) -> std::expected<void, HostFailure> {
        auto taken = HostStream<uint8_t>::adopt(context.store(), args.root(0).endValue());
        if (!taken)
            return std::unexpected { embedderFailure(2) };
        auto const filled = fillBudget(context.store(), 0);
        auto const first = HostStream<uint8_t>::pipe(*taken, rig.consumer);
        context.store().runtime().liveBytes()->release(filled);
        if (!first)
            refused = first.error().failure;
        heldStill = !taken->isEmpty();
        piped = HostStream<uint8_t>::pipe(*taken, rig.consumer).has_value();
        completion->resolve([](ValueBuilder&) -> std::expected<void, HostFailure> { return {}; });
        return {};
    };
    CHECK(rig.call("write-ignored-async") == payload(0, 3));
    CHECK(refused == ComponentCallFailure::ResourceExhausted);
    CHECK(heldStill);
    CHECK(piped);
}

TEST_CASE("HostStreams.staleEndsDoNotCountAgainstHostOwns")
{
    // The host's owns and ends share maxHostOwns. `read` makes 3 owns and a stream (4 of 4), and the guest
    // takes the stream and 2 owns: 1 is left. The stream the guest holds is not the host's any more, so 3
    // more owns fit exactly, the last at the cap.
    auto rig = ElementRig { isoline::component::ComponentLimits { .maxHostOwns = 4 } };
    CHECK(rig.call("read", { 2 }) == payload(0, 2));
    auto owns = std::vector<ElementRig::OwnPane> {};
    for (auto const rep: { 10U, 11U, 12U })
    {
        auto own = isoline::component::api::typed::hostOwn<Pane>(*rig.store, rig.resources, rep);
        REQUIRE(own.has_value());
        owns.push_back(std::move(*own));
    }
    CHECK_FALSE(isoline::component::api::typed::hostOwn<Pane>(*rig.store, rig.resources, 13).has_value());
}

namespace
{

/// A guest that hands the host the ends of its own streams and futures, over the host's `get: func() ->
/// stream<u8>`, `get-kept: func() -> stream<u8>`, `ignore: func(s: stream<u8>)` and `keep: func(s:
/// stream<u8>)`. Its exports: `make` returns a new stream's readable end and keeps its writer, which `send`
/// writes the bytes 1, 2, 3 to, returning the write's payload, waiting; `orphan` returns a new stream's
/// readable end, its writer dropped first; `make-future` returns a new future<u32>'s readable end and keeps
/// its writer, which `fsend` writes 5 to; `round-trip` passes the stream `get` gives on to `ignore`, and
/// `stale` the one `get-kept` gives on to `keep`.
constexpr auto ResultGuest = std::string_view { R"((component
  (type $s (stream u8))
  (type $f (future u32))
  (import "get" (func $get (result $s)))
  (import "get-kept" (func $get-kept (result $s)))
  (import "ignore" (func $ignore (param "s" $s)))
  (import "keep" (func $keep (param "s" $s)))
  (core module $libc (memory (export "mem") 1))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core func $get (canon lower (func $get)))
  (core func $get-kept (canon lower (func $get-kept)))
  (core func $ignore (canon lower (func $ignore)))
  (core func $keep (canon lower (func $keep)))
  (core func $new (canon stream.new $s))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $drop-w (canon stream.drop-writable $s))
  (core func $fnew (canon future.new $f))
  (core func $fwrite (canon future.write $f async (memory $mem)))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "get" (func $get (result i32)))
    (import "" "get-kept" (func $get-kept (result i32)))
    (import "" "ignore" (func $ignore (param i32)))
    (import "" "keep" (func $keep (param i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "drop-w" (func $drop-w (param i32)))
    (import "" "fnew" (func $fnew (result i64)))
    (import "" "fwrite" (func $fwrite (param i32 i32) (result i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (global $w (mut i32) (i32.const 0))
    (global $fw (mut i32) (i32.const 0))
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 64)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 68)))
    (func (export "make") (result i32)
      (local $pair i64)
      (local.set $pair (call $new))
      (global.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (i32.wrap_i64 (local.get $pair)))
    (func (export "send") (result i32)
      (i32.store8 (i32.const 0) (i32.const 1))
      (i32.store8 (i32.const 1) (i32.const 2))
      (i32.store8 (i32.const 2) (i32.const 3))
      (call $await (global.get $w) (call $write (global.get $w) (i32.const 0) (i32.const 3))))
    (func (export "orphan") (result i32)
      (local $pair i64)
      (local.set $pair (call $new))
      (call $drop-w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (i32.wrap_i64 (local.get $pair)))
    (func (export "make-future") (result i32)
      (local $pair i64)
      (local.set $pair (call $fnew))
      (global.set $fw (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (i32.wrap_i64 (local.get $pair)))
    (func (export "fsend") (result i32)
      (i32.store (i32.const 0) (i32.const 5))
      (call $await (global.get $fw) (call $fwrite (global.get $fw) (i32.const 0))))
    (func (export "round-trip")
      (call $ignore (call $get)))
    (func (export "stale")
      (call $keep (call $get-kept))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "get" (func $get))
    (export "get-kept" (func $get-kept))
    (export "ignore" (func $ignore))
    (export "keep" (func $keep))
    (export "new" (func $new))
    (export "write" (func $write))
    (export "drop-w" (func $drop-w))
    (export "fnew" (func $fnew))
    (export "fwrite" (func $fwrite))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func (export "make") (result $s) (canon lift (core func $i "make")))
  (func (export "send") (result u32) (canon lift (core func $i "send")))
  (func (export "orphan") (result $s) (canon lift (core func $i "orphan")))
  (func (export "make-future") (result $f) (canon lift (core func $i "make-future")))
  (func (export "fsend") (result u32) (canon lift (core func $i "fsend")))
  (func (export "round-trip") (canon lift (core func $i "round-trip")))
  (func (export "stale") (canon lift (core func $i "stale"))))
)" };

/// A stream<u8> consumer that keeps what it reads and counts its destruction.
class CountedConsumer final: public IStreamConsumer<uint8_t>
{
  public:
    explicit CountedConsumer(uint32_t& destroyed) noexcept: _destroyed { &destroyed } {}
    CountedConsumer(CountedConsumer const&) = delete;
    CountedConsumer& operator=(CountedConsumer const&) = delete;
    CountedConsumer(CountedConsumer&&) = delete;
    CountedConsumer& operator=(CountedConsumer&&) = delete;
    ~CountedConsumer() override { ++*_destroyed; }

    [[nodiscard]] std::expected<Progress, HostFailure> consume(HostComponentContext&,
                                                               Source<uint8_t>& source,
                                                               Finish,
                                                               Waker const&) noexcept override
    {
        readInto(source, received);
        return Progress::Completed;
    }

    std::vector<uint8_t> received {}; ///< What it read.

  private:
    uint32_t* _destroyed;
};

/// A store of ResultGuest: `get` hands out a stream of the rig's producer, `get-kept` one whose handle the
/// rig keeps (kept), handing the guest only the end the handle names; `ignore` ignores its end, and `keep`
/// adopts its end into adopted.
struct ResultRig
{
    using Result = std::expected<void, HostFailure>;

    explicit ResultRig(isoline::component::ComponentLimits const& limits = {}):
        store { std::make_unique<ComponentStore>(harness.store(limits)) }
    {
        auto& types = linker.types();
        auto const stream = types.intern(
            DefinedType { .kind = ValueKind::Stream, .children = { types.primitive(ValueKind::U8) } });
        REQUIRE(stream.has_value());
        auto const failure = [] {
            return HostFailure { .kind = isoline::runtime::HostFailureKind::Embedder,
                                 .code = 4,
                                 .mismatch = std::nullopt };
        };
        require(linker.defineFunction("get",
                                      FunctionTypeSpec { .params = {}, .result = *stream },
                                      hostFunction([this, failure](HostComponentContext& context,
                                                                   Values const&,
                                                                   ValueBuilder& results) -> Result {
                                          auto made = HostStream<uint8_t>::create(context.store(), producer);
                                          if (!made)
                                              return std::unexpected { failure() };
                                          results.endValue(made->handOver());
                                          return {};
                                      })));
        require(linker.defineFunction("get-kept",
                                      FunctionTypeSpec { .params = {}, .result = *stream },
                                      hostFunction([this, failure](HostComponentContext& context,
                                                                   Values const&,
                                                                   ValueBuilder& results) -> Result {
                                          auto made = HostStream<uint8_t>::create(context.store(), producer);
                                          if (!made)
                                              return std::unexpected { failure() };
                                          // The end goes to the guest; the handle stays the rig's, naming it
                                          // still.
                                          results.endValue(made->end());
                                          kept.emplace(std::move(*made));
                                          return {};
                                      })));
        auto streamSpec = FunctionTypeSpec { .params = {}, .result = std::nullopt };
        streamSpec.params.emplace_back("s", *stream);
        require(linker.defineFunction(
            "ignore",
            streamSpec,
            hostFunction([](HostComponentContext&, Values const&, ValueBuilder&) -> Result { return {}; })));
        require(linker.defineFunction(
            "keep",
            streamSpec,
            hostFunction(
                [this, failure](HostComponentContext& context, Values const& args, ValueBuilder&) -> Result {
                    auto taken = HostStream<uint8_t>::adopt(context.store(), args.root(0).endValue());
                    if (!taken)
                        return std::unexpected { failure() };
                    adopted.emplace(std::move(*taken));
                    return {};
                })));
        instance = instanceOf(store->instantiate(component, linker));
    }

    /// The function the export @p name is.
    [[nodiscard]] isoline::component::api::ComponentFunction function(std::string_view name) const
    {
        auto found = lookup(*instance, name);
        REQUIRE(found.has_value());
        return std::move(*found);
    }

    /// Calls the export @p name, which takes no argument.
    [[nodiscard]] std::expected<Values, isoline::component::api::ComponentCallError> call(
        std::string_view name)
    {
        auto const exported = function(name);
        auto builder = instance->argumentsFor(exported);
        REQUIRE(builder.has_value());
        auto built = builder->finish();
        REQUIRE(built.has_value());
        return instance->call(exported, *built);
    }

    /// Calls the export @p name, which returns a u32.
    [[nodiscard]] uint32_t u32(std::string_view name)
    {
        auto const called = call(name);
        REQUIRE(called.has_value());
        return called->root(0).scalar<uint32_t>();
    }

    /// Calls the export @p name, which returns an end, and adopts it as @p Handle.
    template <typename Handle>
    [[nodiscard]] Handle adoptResult(std::string_view name)
    {
        auto const called = call(name);
        REQUIRE(called.has_value());
        auto handle = Handle::adopt(*store, called->root(0).endValue());
        REQUIRE(handle.has_value());
        return std::move(*handle);
    }

    ApiHarness harness {};
    Linker linker { isoline::component::api::ComponentConfig {} };
    isoline::component::api::Component component { harness.load(
        componentText(ResultGuest),
        isoline::component::api::ComponentConfig {
            .features =
                isoline::component::runtime::testing::asyncOptions(isoline::api::ExecutionEngine::Reference)
                    .features.with(isoline::component::ComponentFeature::MoreAsyncBuiltins) }) };
    std::unique_ptr<ComponentStore> store;
    std::shared_ptr<Producer> producer = std::make_shared<Producer>(
        [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            return Progress::Completed;
        });
    std::optional<HostStream<uint8_t>> kept {};    ///< The handle `get-kept` kept.
    std::optional<HostStream<uint8_t>> adopted {}; ///< The handle `keep` adopted.
    std::optional<ComponentInstance> instance {};
};

} // namespace

TEST_CASE("HostStreams.exportResultStreamPipesToConsumer")
{
    // Declared before the rig: the store's end destroys a consumer it still holds.
    auto destroyed = uint32_t { 0 };
    auto rig = ResultRig {};
    auto consumer = std::make_shared<CountedConsumer>(destroyed);
    auto readable = rig.adoptResult<HostStream<uint8_t>>("make");
    REQUIRE(HostStream<uint8_t>::pipe(readable, consumer).has_value());
    CHECK(readable.isEmpty());
    CHECK(rig.u32("send") == payload(0, 3));
    CHECK(consumer->received == std::vector<uint8_t> { 1, 2, 3 });
}

TEST_CASE("HostStreams.exportResultStreamDropTellsWriter")
{
    auto rig = ResultRig {};
    {
        auto readable = rig.adoptResult<HostStream<uint8_t>>("make");
    }
    // The handle's end dropped with it: the guest's write finds its reader gone.
    CHECK(rig.u32("send") == payload(1, 0));
}

TEST_CASE("HostStreams.exportResultEndCountsAgainstMaxHostOwns")
{
    auto rig = ResultRig { isoline::component::ComponentLimits { .maxHostOwns = 1 } };
    auto const made = rig.call("make");
    REQUIRE(made.has_value());
    // The returned end is the host's, held for no handle: the one place maxHostOwns leaves is taken.
    auto const refused = HostStream<uint8_t>::create(*rig.store, rig.producer);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().failure == ComponentCallFailure::ResourceExhausted);
    auto readable = HostStream<uint8_t>::adopt(*rig.store, made->root(0).endValue());
    REQUIRE(readable.has_value());
    REQUIRE(readable->close().has_value());
    auto const own = HostStream<uint8_t>::create(*rig.store, rig.producer);
    CHECK(own.has_value());
    // The place taken, a call that returns an end fails, and locks the store down.
    auto const past = rig.call("make");
    REQUIRE_FALSE(past.has_value());
    CHECK(past.error().failure == ComponentCallFailure::ResourceExhausted);
    CHECK(rig.store->isLockedDown());
}

TEST_CASE("HostStreams.exportResultStreamHeldThroughTakeResults")
{
    auto destroyed = uint32_t { 0 };
    auto rig = ResultRig {};
    auto const exported = rig.function("make");
    auto builder = rig.instance->argumentsFor(exported);
    REQUIRE(builder.has_value());
    auto built = builder->finish();
    REQUIRE(built.has_value());
    auto started = rig.store->callAsync(exported, *built);
    REQUIRE(started.has_value());
    auto const ran = rig.store->runUntil(*started);
    REQUIRE(ran.has_value());
    auto const results = started->takeResults();
    REQUIRE(results.has_value());
    auto readable = HostStream<uint8_t>::adopt(*rig.store, results->root(0).endValue());
    REQUIRE(readable.has_value());
    auto consumer = std::make_shared<CountedConsumer>(destroyed);
    REQUIRE(HostStream<uint8_t>::pipe(*readable, consumer).has_value());
    CHECK(rig.u32("send") == payload(0, 3));
    CHECK(consumer->received == std::vector<uint8_t> { 1, 2, 3 });
}

TEST_CASE("HostStreams.abandonedCallDropsItsResultEnds")
{
    // A PendingCall dropped without takeResults(): the end its call returns is dropped, returned already or
    // once it returns, so the guest's write finds its reader gone, as an argument's end the host never
    // adopted is; no end is held by nobody beside maxHostOwns.
    auto const returned = GENERATE(true, false);
    CAPTURE(returned);
    auto rig = ResultRig { isoline::component::ComponentLimits { .maxHostOwns = 1 } };
    auto const exported = rig.function("make");
    auto builder = rig.instance->argumentsFor(exported);
    REQUIRE(builder.has_value());
    auto built = builder->finish();
    REQUIRE(built.has_value());
    {
        auto started = rig.store->callAsync(exported, *built);
        REQUIRE(started.has_value());
        if (returned)
            REQUIRE(rig.store->runUntil(*started).has_value());
    }
    if (!returned)
        REQUIRE(rig.store->tick().has_value());
    CHECK(rig.u32("send") == payload(1, 0));
    CHECK_FALSE(rig.store->isLockedDown());
    // The one place maxHostOwns leaves is free.
    auto readable = rig.adoptResult<HostStream<uint8_t>>("make");
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("HostFutures.exportResultFuturePipesToConsumer")
{
    auto rig = ResultRig {};
    auto consumer = std::make_shared<Rig::ValueConsumer>();
    auto readable = rig.adoptResult<HostFuture<uint32_t>>("make-future");
    REQUIRE(HostFuture<uint32_t>::pipe(readable, consumer).has_value());
    CHECK(rig.u32("fsend") == 0);
    CHECK(consumer->taken == 5);
}

TEST_CASE("HostStreams.pipeOntoDroppedWriterEndsConsumerAtOnce")
{
    // Declared before the rig: the store's end destroys a consumer it still holds.
    auto destroyed = uint32_t { 0 };
    auto rig = ResultRig {};
    auto readable = rig.adoptResult<HostStream<uint8_t>>("orphan");
    REQUIRE(HostStream<uint8_t>::pipe(readable, std::make_shared<CountedConsumer>(destroyed)).has_value());
    // Its writer is gone already: the consumer, whose destruction is the end of its stream, goes now, not
    // with the store.
    CHECK(destroyed == 1);
    CHECK(rig.store->runtime().ends().live() == 0);
}

TEST_CASE("HostStreams.roundTripLeavesTheBudgetAsItWas")
{
    auto rig = ResultRig {};
    auto const& budget = *rig.store->runtime().liveBytes();
    // A stream the host made goes to the guest and back to a host function, which ignores it: what holding
    // it cost is released each time.
    REQUIRE(rig.call("round-trip").has_value());
    auto const before = budget.live();
    REQUIRE(rig.call("round-trip").has_value());
    REQUIRE(rig.call("round-trip").has_value());
    CHECK(budget.live() == before);
    CHECK(rig.store->runtime().ends().hostHeld() == 0);
}

TEST_CASE("HostStreams.staleHoldEndsWithTheRoundTrip")
{
    auto rig = ResultRig {};
    // `get-kept` hands the guest its end but keeps the handle; the guest passes the end on to `keep`, which
    // adopts it. The kept handle's hold ended as the guest took the end: it claims nothing now.
    REQUIRE(rig.call("stale").has_value());
    REQUIRE(rig.kept.has_value());
    REQUIRE(rig.adopted.has_value());
    auto const closed = rig.kept->close();
    REQUIRE_FALSE(closed.has_value());
    CHECK(closed.error().failure == ComponentCallFailure::ArgumentMismatch);
    CHECK(rig.adopted->close().has_value());
}

TEST_CASE("HostStreams.cancelWhilePendingReportsProgressWritten")
{
    // D11 (Ruling 560/572): the producer writes 2 of 4 and answers Pending; the guest's cancel asks it to
    // finish, and its Pending again cancels the read at once with the 2 already written, not 0.
    auto rig = Rig { [](Destination<uint8_t>& destination,
                        Finish finish,
                        Waker const&) -> std::expected<Progress, HostFailure> {
        if (finish == Finish::No)
            std::ignore = writeText(destination, "ab");
        return Progress::Pending;
    } };
    CHECK(rig.call("read-cancel", { 4 }) == payload(2, 2));
    REQUIRE(rig.producer->asks.size() == 2);
    CHECK(rig.producer->asks[1].finish == Finish::Yes);
    CHECK(rig.producer->asks[1].remaining == 2U);
    CHECK(rig.byte(0) == static_cast<uint32_t>('a'));
    CHECK(rig.byte(1) == static_cast<uint32_t>('b'));
}

TEST_CASE("HostStreams.completedWithNothingWrittenIsResultMismatch")
{
    // Asked for 4, it moves none and answers Completed: the guest would read again and spin. Wasmtime 51
    // fails it; so does the call here, as a ResultMismatch.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto const called = rig.call("read", { 4 });
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<HostFailure>(&called.error().detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::runtime::HostFailureKind::ResultMismatch);
}

TEST_CASE("HostStreams.producerFailureIsTheCallsHostFailure")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return std::unexpected { embedderFailure(7) };
    } };
    auto const called = rig.call("read", { 4 });
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure == ComponentCallFailure::HostFailure);
    auto const* const failure = std::get_if<HostFailure>(&called.error().detail);
    REQUIRE(failure != nullptr);
    CHECK(failure->kind == isoline::runtime::HostFailureKind::Embedder);
    CHECK(failure->code == 7U);
    CHECK(rig.store->isLockedDown());
}

TEST_CASE("HostStreams.consumerCancelAsksFinish")
{
    // A consumer reads 2 of the guest's 3 bytes and answers Pending; the guest cancels its write, the
    // consumer is asked to finish and answers Cancelled: the write ends Cancelled with the 2 it took.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    rig.consumer->body =
        [&rig](Source<uint8_t>& source, Finish finish, Waker const&) -> std::expected<Progress, HostFailure> {
        if (finish == Finish::Yes)
            return Progress::Cancelled;
        auto read = source.read(2);
        REQUIRE(read.has_value());
        rig.consumer->received.insert(rig.consumer->received.end(), read->begin(), read->end());
        return Progress::Pending;
    };
    CHECK(rig.call("write-cancel") == payload(2, 2));
    REQUIRE(rig.consumer->asks.size() == 2);
    CHECK(rig.consumer->asks[0].finish == Finish::No);
    CHECK(rig.consumer->asks[1].finish == Finish::Yes);
    CHECK(rig.consumer->asks[1].remaining == 1U);
    CHECK(rig.consumer->received == std::vector<uint8_t> { 1, 2 });
}

TEST_CASE("HostStreams.consumerCompletesFinishAfterPartialPending")
{
    // A consumer reads 2 of the guest's 3 bytes and answers Pending; asked to finish, it answers Completed
    // without reading more. The copy moved 2, so it is a completion, not ResultMismatch: Wasmtime 51 counts
    // the whole copy, not the last ask (futures_and_streams.rs:2926-2939). The cancelled write ends Cancelled
    // with the 2 taken, as every cancelled copy does.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    rig.consumer->body =
        [&rig](Source<uint8_t>& source, Finish finish, Waker const&) -> std::expected<Progress, HostFailure> {
        if (finish == Finish::Yes)
            return Progress::Completed;
        auto read = source.read(2);
        REQUIRE(read.has_value());
        rig.consumer->received.insert(rig.consumer->received.end(), read->begin(), read->end());
        return Progress::Pending;
    };
    CHECK(rig.call("write-cancel") == payload(2, 2));
    REQUIRE(rig.consumer->asks.size() == 2);
    CHECK(rig.consumer->asks[1].finish == Finish::Yes);
    CHECK(rig.consumer->received == std::vector<uint8_t> { 1, 2 });
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("HostStreams.producerCompletesFinishAfterPartialPending")
{
    // A producer writes 2 of 4 and answers Pending; asked to finish, it answers Completed without writing
    // more. The copy moved 2, so it is a completion, not ResultMismatch (futures_and_streams.rs:2779-2792);
    // the cancelled read ends Cancelled with the 2 written.
    auto rig = Rig { [](Destination<uint8_t>& destination,
                        Finish finish,
                        Waker const&) -> std::expected<Progress, HostFailure> {
        if (finish == Finish::Yes)
            return Progress::Completed;
        std::ignore = writeText(destination, "ab");
        return Progress::Pending;
    } };
    CHECK(rig.call("read-cancel", { 4 }) == payload(2, 2));
    REQUIRE(rig.producer->asks.size() == 2);
    CHECK(rig.producer->asks[1].finish == Finish::Yes);
    CHECK_FALSE(rig.store->isLockedDown());
    CHECK(rig.byte(1) == static_cast<uint32_t>('b'));
}

TEST_CASE("HostFutures.pendingThenWakeFromThread", "[threading]")
{
    // The future's producer answers Pending and wakes from another thread: the guest's read, waiting in its
    // waitable set, is answered once the store asks again.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto ready = std::make_shared<std::atomic<bool>>(false);
    auto thread = JoiningThread {};
    rig.futureProducer->body = [&](Finish, Waker const& waker) -> Rig::UnitProducer::Answer {
        if (!ready->load())
        {
            thread = JoiningThread { [ready, waker] {
                std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
                ready->store(true);
                waker.wake();
            } };
            return FuturePending {};
        }
        return Unit {};
    };
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    CHECK(rig.call("fread") == 0);
    CHECK(rig.futureProducer->calls == 2U);
}

TEST_CASE("HostFutures.cancelWhilePendingIsFutureCancelled")
{
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto finishes = std::vector<Finish> {};
    rig.futureProducer->body = [&finishes](Finish finish, Waker const&) -> Rig::UnitProducer::Answer {
        finishes.push_back(finish);
        if (finish == Finish::Yes)
            return isoline::component::api::FutureCancelled {};
        return FuturePending {};
    };
    CHECK(rig.call("fread-cancel") == 2U); // CANCELLED
    CHECK(finishes == std::vector<Finish> { Finish::No, Finish::Yes });
}

TEST_CASE("HostFutures.unaskedFutureCancelledIsRefused")
{
    // An answer of FutureCancelled to a read nobody cancelled is refused as a result mismatch (Wasmtime 51
    // refuses it too), where under Finish::Yes it ends the read Cancelled.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    rig.futureProducer->body = [](Finish, Waker const&) -> Rig::UnitProducer::Answer {
        return isoline::component::api::FutureCancelled {};
    };
    auto const called = rig.call("fread");
    REQUIRE_FALSE(called.has_value());
    CHECK(called.error().failure == ComponentCallFailure::HostFailure);
}

TEST_CASE("HostFutures.consumerAskedToFinishTakesNothing")
{
    // The guest writes a future while it still holds the readable end, so the write waits; it hands that end
    // to `take-future`, whose pipe posts the consumer's serve for the store's next turn, and cancels the
    // write before that turn. The consumer is asked to finish a copy it was never asked to serve (Finish::Yes
    // on the first ask): it takes nothing, and the write ends Cancelled.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    CHECK(rig.call("fwrite-cancel") == 2U); // CANCELLED
    CHECK_FALSE(rig.futureConsumer->taken.has_value());
    CHECK_FALSE(rig.store->isLockedDown());
}

TEST_CASE("HostStreams.typedRowsHandTheirEndsOver")
{
    // `get` and `get-future` are typed host functions returning the handles: each row hands its end on, and
    // the handle it leaves behind drops nothing as it goes.
    auto rig = Rig {
        [](Destination<uint8_t>& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            std::ignore = writeText(destination, "xyz");
            return Progress::Completed;
        },
        {},
        Route::Typed
    };
    CHECK(rig.call("read", { 4 }) == payload(0, 3));
    CHECK(rig.byte(2) == static_cast<uint32_t>('z'));
    CHECK(rig.call("fread") == 0);
    CHECK(rig.store->runtime().ends().hostHeld() == 0);
}

namespace
{

/// A stream<u16> producer that is never asked.
class WideProducer final: public IStreamProducer<uint16_t>
{
  public:
    [[nodiscard]] std::expected<Progress, HostFailure> produce(HostComponentContext&,
                                                               Destination<uint16_t>&,
                                                               Finish,
                                                               Waker const&) noexcept override
    {
        return Progress::Pending;
    }
};

} // namespace

TEST_CASE("HostStreams.wronglyTypedEndTrapsLowerWrongEnd")
{
    // `get`'s type says stream<u8>, but its Values-route body hands out a stream<u16>: the lowering, where
    // the guest's type meets the end, traps (Minor 1's ruling), and the stream's producer goes with the
    // store.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    rig.makeStream = [](HostComponentContext& context)
        -> std::expected<isoline::component::canonical::EndValue, HostFailure> {
        auto made = HostStream<uint16_t>::create(context.store(), std::make_shared<WideProducer>());
        if (!made)
            return std::unexpected { embedderFailure(1) };
        return made->handOver();
    };
    auto const watchdog = Watchdog { rig.store->interrupter(), Deadline };
    auto const called = rig.call("read", { 4 });
    CHECK(trapCodeOf(called) == isoline::component::canonical::TrapCode::LowerWrongEnd);
}

TEST_CASE("HostStreams.forwardBetweenHostsTraps")
{
    // A host producer's stream forwarded into a stream a host consumer reads: no serve would move the data,
    // so the forward traps rather than leave both idle until the store ends.
    auto rig = Rig { [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
        return Progress::Completed;
    } };
    auto const called = rig.call("forward-hosts");
    CHECK(trapCodeOf(called) == isoline::component::canonical::TrapCode::ForwardHostToHost);
    CHECK(rig.producer->calls == 0U);
    CHECK(rig.consumer->asks.empty());
}

TEST_CASE("HostStreams.pipeOfHostsOwnStreamIsRefused")
{
    // A host's own stream is not piped to the host, even one that went through a guest and came back, typed
    // by the guest's lowering: no host serves another (as forward, above). The consumer goes with the
    // refusal.
    auto consumers = uint32_t { 0 }; // before the rig, whose store may outlive a consumer it took
    auto rig = ResultRig {};
    REQUIRE(rig.call("stale").has_value());
    REQUIRE(rig.adopted.has_value());
    auto const piped = HostStream<uint8_t>::pipe(*rig.adopted, std::make_shared<CountedConsumer>(consumers));
    REQUIRE_FALSE(piped.has_value());
    CHECK(piped.error().failure == ComponentCallFailure::ArgumentMismatch);
    CHECK_FALSE(rig.adopted->isEmpty());
    CHECK(consumers == 1U);
}

TEST_CASE("HostStreams.nestedDropOfServedEndTraps")
{
    // produce() calls an export that drops the very end it serves: a drop of a busy end traps, and the
    // serve on the stack is not freed under it.
    Rig* self = nullptr;
    auto nested = std::optional<std::expected<uint32_t, isoline::component::api::ComponentCallError>> {};
    auto rig = Rig {
        [&](Destination<uint8_t>& destination, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            if (!nested)
            {
                auto const function = lookup(*self->instance, "drop-again");
                REQUIRE(function.has_value());
                auto builder = self->instance->argumentsFor(*function);
                REQUIRE(builder.has_value());
                auto built = builder->finish();
                REQUIRE(built.has_value());
                auto const dropped = self->instance->call(*function, *built);
                nested = dropped.has_value()
                             ? std::expected<uint32_t, isoline::component::api::ComponentCallError> { 0U }
                             : std::unexpected { dropped.error() };
            }
            std::ignore = writeText(destination, "a");
            return Progress::Completed;
        }
    };
    self = &rig;
    std::ignore = rig.call("read", { 4 });
    REQUIRE(nested.has_value());
    CHECK(trapCodeOf(*nested) == isoline::component::canonical::TrapCode::RemoveBusyStream);
    CHECK(rig.producer->calls == 1U);
}

namespace
{

/// A guest that re-exports the host's `get: func() -> stream<u8>`, at the top and in an instance `inner`:
/// no lift or lower of its own ever names the stream type of those exports (carry 3).
constexpr auto ReexportGuest = std::string_view { R"((component
  (type $s (stream u8))
  (import "get" (func $get (result $s)))
  (instance $inner (export "get" (func $get)))
  (export "get" (func $get))
  (export "inner" (instance $inner)))
)" };

} // namespace

TEST_CASE("HostStreams.reexportedHostFunctionIdentifiesItsEnds")
{
    auto harness = ApiHarness {};
    auto linker = Linker { isoline::component::api::ComponentConfig {} };
    auto destroyed = uint32_t { 0 };
    auto producer = std::make_shared<Producer>(
        [](Destination<uint8_t>&, Finish, Waker const&) -> std::expected<Progress, HostFailure> {
            return Progress::Pending;
        },
        &destroyed);
    auto const spec = isoline::component::api::typed::functionType<HostStream<uint8_t>()>(linker);
    REQUIRE(spec.has_value());
    require(linker.defineFunction(
        "get",
        *spec,
        isoline::component::api::typed::makeTypedHostFunction<HostStream<uint8_t>()>(
            [&producer](
                HostComponentContext& context) noexcept -> std::expected<HostStream<uint8_t>, HostFailure> {
                auto made = HostStream<uint8_t>::create(context.store(), producer);
                if (!made)
                    return std::unexpected { embedderFailure(1) };
                return std::move(*made);
            })));
    auto component = harness.load(componentText(ReexportGuest),
                                  isoline::component::api::ComponentConfig {
                                      .features = isoline::component::runtime::testing::asyncOptions(
                                                      isoline::api::ExecutionEngine::Reference)
                                                      .features });
    auto store = harness.store({});
    auto instance = instanceOf(store.instantiate(component, linker));
    for (auto const* const path: { "get", "inner#get" })
    {
        CAPTURE(path);
        auto const function = lookup(instance, path);
        REQUIRE(function.has_value());
        auto arguments = instance.argumentsFor(*function);
        REQUIRE(arguments.has_value());
        auto built = arguments->finish();
        REQUIRE(built.has_value());
        auto const called = instance.call(*function, *built);
        REQUIRE(called.has_value());
        // The end comes back to the host, held for no handle: it adopts it as a stream<u8>, and closes it.
        auto adopted = HostStream<uint8_t>::adopt(store, called->root(0).endValue());
        REQUIRE(adopted.has_value());
        CHECK(adopted->close().has_value());
    }
    CHECK(store.runtime().ends().hostHeld() == 0);
}
