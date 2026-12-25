// SPDX-License-Identifier: Apache-2.0
// The stream and future built-ins (P12 Task 6c): stream.new, read, write, cancel-read, cancel-write,
// drop-readable, drop-writable, forward and their future counterparts, run by guests on every engine.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <cstdint>
#include <string>
#include <string_view>

#include <isoline/api/Types.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/StreamBuiltins.hpp>
#include <isoline/component/runtime/Streams.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/fiber/testing/SystemFiberStacks.hpp>

using isoline::component::ComponentFeature;
using isoline::component::canonical::TrapCode;
using isoline::component::runtime::BufferMaxLength;
using isoline::component::runtime::CopyBlocked;
using isoline::component::runtime::testing::asyncOptions;
using isoline::component::runtime::testing::call;
using isoline::component::runtime::testing::CallOutcome;
using isoline::component::runtime::testing::componentOfText;
using isoline::component::runtime::testing::Engines;
using isoline::component::runtime::testing::Harness;
using isoline::component::runtime::testing::HarnessOptions;
using isoline::component::runtime::testing::trapCodeOf;
using isoline::component::runtime::testing::u32Result;

namespace
{

/// The options of a harness of every feature the stream and future built-ins and their tests need: staged
/// async, threading, the more async built-ins (the synchronous copies) and forward, on @p engine.
[[nodiscard]] HarnessOptions streamOptions(isoline::api::ExecutionEngine engine)
{
    auto options = asyncOptions(engine);
    options.features = options.features.with(ComponentFeature::Threading)
                           .with(ComponentFeature::MoreAsyncBuiltins)
                           .with(ComponentFeature::Forward);
    return options;
}

/// A component whose export `f`, sync-typed and lifted without `async`, runs @p body, an i32 expression, over
/// the locals $p (i64) and $x, $y (i32). Its one memory has a page; its core module imports, of `(stream
/// u8)`: $new, $read and $write (async), $read-sync and $write-sync, $cancel-read and $cancel-write (async),
/// $cancel-read-sync, $drop-readable, $drop-writable, $forward; of `(stream u32)`: $new32 and $read32; of
/// `(stream bool)`: $newb, $readb and $writeb; of `(stream)`: $new0, $read0 and $write0; of `(future u8)`:
/// $fnew, $fread, $fwrite, $fcancel-read, $fdrop-readable, $fdrop-writable and $fforward; then $set-new,
/// $join, $thread-new (over table slot 0, which holds $start, running @p start) and $resume-later.
/// $pair, $pair32, $pairb, $pair0 and $fpair make a pair of their type, its readable end's index in global
/// $r and its writable end's in $w; $r2 and $w2 keep a first pair's. Global $a is free; export `read`
/// returns it. Export `g` runs `f`'s body too, then @p post as its post-return, over the parameter $r of the
/// result, where definitions.py clears may_leave.
[[nodiscard]] std::string streamComponent(std::string_view body,
                                          std::string_view start = "",
                                          std::string_view post = "")
{
    return std::string { R"((component
  (core module $libc (memory (export "mem") 1) (table (export "t") 1 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core type $start (func (param i32)))
  (type $s (stream u8))
  (type $s32 (stream u32))
  (type $sb (stream bool))
  (type $s0 (stream))
  (type $f (future u8))
  (core func $new (canon stream.new $s))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $read-sync (canon stream.read $s (memory $mem)))
  (core func $write-sync (canon stream.write $s (memory $mem)))
  (core func $cancel-read (canon stream.cancel-read $s async))
  (core func $cancel-write (canon stream.cancel-write $s async))
  (core func $cancel-read-sync (canon stream.cancel-read $s))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $drop-writable (canon stream.drop-writable $s))
  (core func $forward (canon stream.forward $s))
  (core func $new32 (canon stream.new $s32))
  (core func $read32 (canon stream.read $s32 async (memory $mem)))
  (core func $newb (canon stream.new $sb))
  (core func $readb (canon stream.read $sb async (memory $mem)))
  (core func $writeb (canon stream.write $sb async (memory $mem)))
  (core func $new0 (canon stream.new $s0))
  (core func $read0 (canon stream.read $s0 async))
  (core func $write0 (canon stream.write $s0 async))
  (core func $fnew (canon future.new $f))
  (core func $fread (canon future.read $f async (memory $mem)))
  (core func $fwrite (canon future.write $f async (memory $mem)))
  (core func $fcancel-read (canon future.cancel-read $f async))
  (core func $fdrop-readable (canon future.drop-readable $f))
  (core func $fdrop-writable (canon future.drop-writable $f))
  (core func $fforward (canon future.forward $f))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $thread-new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "t" (table 1 funcref))
    (import "" "new" (func $new (result i64)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "read-sync" (func $read-sync (param i32 i32 i32) (result i32)))
    (import "" "write-sync" (func $write-sync (param i32 i32 i32) (result i32)))
    (import "" "cancel-read" (func $cancel-read (param i32) (result i32)))
    (import "" "cancel-write" (func $cancel-write (param i32) (result i32)))
    (import "" "cancel-read-sync" (func $cancel-read-sync (param i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "drop-writable" (func $drop-writable (param i32)))
    (import "" "forward" (func $forward (param i32 i32)))
    (import "" "new32" (func $new32 (result i64)))
    (import "" "read32" (func $read32 (param i32 i32 i32) (result i32)))
    (import "" "newb" (func $newb (result i64)))
    (import "" "readb" (func $readb (param i32 i32 i32) (result i32)))
    (import "" "writeb" (func $writeb (param i32 i32 i32) (result i32)))
    (import "" "new0" (func $new0 (result i64)))
    (import "" "read0" (func $read0 (param i32 i32 i32) (result i32)))
    (import "" "write0" (func $write0 (param i32 i32 i32) (result i32)))
    (import "" "fnew" (func $fnew (result i64)))
    (import "" "fread" (func $fread (param i32 i32) (result i32)))
    (import "" "fwrite" (func $fwrite (param i32 i32) (result i32)))
    (import "" "fcancel-read" (func $fcancel-read (param i32) (result i32)))
    (import "" "fdrop-readable" (func $fdrop-readable (param i32)))
    (import "" "fdrop-writable" (func $fdrop-writable (param i32)))
    (import "" "fforward" (func $fforward (param i32 i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "thread-new" (func $thread-new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (global $r (mut i32) (i32.const 0))
    (global $w (mut i32) (i32.const 0))
    (global $r2 (mut i32) (i32.const 0))
    (global $w2 (mut i32) (i32.const 0))
    (global $a (mut i32) (i32.const 0))
    (elem (i32.const 0) func $start)
    (func $split (param $p i64)
      (global.set $r2 (global.get $r))
      (global.set $w2 (global.get $w))
      (global.set $r (i32.wrap_i64 (local.get $p)))
      (global.set $w (i32.wrap_i64 (i64.shr_u (local.get $p) (i64.const 32)))))
    (func $pair (call $split (call $new)))
    (func $pair32 (call $split (call $new32)))
    (func $pairb (call $split (call $newb)))
    (func $pair0 (call $split (call $new0)))
    (func $fpair (call $split (call $fnew)))
    (func $start (param $c i32) )" }
           + std::string { start } + R"()
    (func (export "f") (result i32) (local $p i64) (local $x i32) (local $y i32) )"
           + std::string { body } + R"()
    (func (export "post") (param $ret i32) )"
           + std::string { post } + R"()
    (func (export "read") (result i32) (global.get $a)))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "t" (table $libc "t"))
    (export "new" (func $new))
    (export "read" (func $read))
    (export "write" (func $write))
    (export "read-sync" (func $read-sync))
    (export "write-sync" (func $write-sync))
    (export "cancel-read" (func $cancel-read))
    (export "cancel-write" (func $cancel-write))
    (export "cancel-read-sync" (func $cancel-read-sync))
    (export "drop-readable" (func $drop-readable))
    (export "drop-writable" (func $drop-writable))
    (export "forward" (func $forward))
    (export "new32" (func $new32))
    (export "read32" (func $read32))
    (export "newb" (func $newb))
    (export "readb" (func $readb))
    (export "writeb" (func $writeb))
    (export "new0" (func $new0))
    (export "read0" (func $read0))
    (export "write0" (func $write0))
    (export "fnew" (func $fnew))
    (export "fread" (func $fread))
    (export "fwrite" (func $fwrite))
    (export "fcancel-read" (func $fcancel-read))
    (export "fdrop-readable" (func $fdrop-readable))
    (export "fdrop-writable" (func $fdrop-writable))
    (export "fforward" (func $fforward))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "thread-new" (func $thread-new))
    (export "resume-later" (func $resume-later))))))
  (func (export "f") (result u32) (canon lift (core func $i "f")))
  (func (export "read") (result u32) (canon lift (core func $i "read")))
  (func (export "g") (result u32) (canon lift (core func $i "f") (post-return (core func $i "post")))))
)";
}

/// The outcome of a call of `f` of streamComponent(@p body, @p start) on @p engine.
[[nodiscard]] CallOutcome callStreams(std::string_view body,
                                      isoline::api::ExecutionEngine engine,
                                      std::string_view start = "")
{
    auto harness = Harness { componentOfText(streamComponent(body, start)), streamOptions(engine) };
    return call(*harness.store, harness.instance(), "f");
}

} // namespace

TEST_CASE("StreamBuiltins.streamNewPacksIndices")
{
    // canon_stream_new: the readable end is added first, so in an empty table it is 1 and the writable end 2,
    // packed as readable | writable << 32. A future's pair takes the next two.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callStreams(R"(
      (local.set $p (call $new))
      (i32.and (i64.eq (local.get $p) (i64.const 0x2_0000_0001))
               (i64.eq (call $fnew) (i64.const 0x4_0000_0003))))",
                                engine))
          == 1);
}

TEST_CASE("StreamBuiltins.asyncReadReturnsBlocked")
{
    // copy: no writer has a copy pending, so an `async` read returns BLOCKED and waits.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(
              callStreams("(call $pair) (call $read (global.get $r) (i32.const 16) (i32.const 4))", engine))
          == CopyBlocked);
}

TEST_CASE("StreamBuiltins.syncReadInWaitableSetTraps")
{
    // copy: trap_if(end.in_waitable_set() and not opts.async_), in Wasmtime 51's words.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $join (global.get $r) (call $set-new))
      (call $read-sync (global.get $r) (i32.const 16) (i32.const 4)))",
                                 engine))
          == TrapCode::WaitableSyncAndAsync);
}

TEST_CASE("StreamBuiltins.bufferPastMaxLengthTraps")
{
    // GuestBuffer.__init__: trap_if(length > Buffer.MAX_LENGTH), before its range is checked; at the maximum,
    // the range is checked (a page holds no 2^28 - 1 bytes).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const readOf = [&](uint32_t length) {
        return callStreams("(call $pair) (call $read (global.get $r) (i32.const 0) (i32.const "
                               + std::to_string(length) + "))",
                           engine);
    };
    CHECK(trapCodeOf(readOf(BufferMaxLength + 1)) == TrapCode::StreamOpTooBig);
    CHECK(trapCodeOf(readOf(0xffff'ffffU)) == TrapCode::StreamOpTooBig);
    CHECK(trapCodeOf(readOf(BufferMaxLength)) == TrapCode::OutOfBounds);
}

TEST_CASE("StreamBuiltins.maximumLengthCopyOfNoPayload")
{
    // A stream of no payload has no memory to check: a copy of Buffer.MAX_LENGTH elements completes at once
    // on both sides, its count filling the payload's 28 bits.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const maximum = std::to_string(BufferMaxLength);
    CHECK(u32Result(callStreams("(call $pair0)"
                                "(drop (call $read0 (global.get $r) (i32.const 0) (i32.const "
                                    + maximum
                                    + ")))"
                                      "(call $write0 (global.get $w) (i32.const 0) (i32.const "
                                    + maximum + "))",
                                engine))
          == BufferMaxLength << 4U);
}

TEST_CASE("StreamBuiltins.dropBusyStreamTraps")
{
    // drop: trap_if(end.copying_or_cancelling()), as Wasmtime 51 words it: a writable end's handle is
    // dropped, a readable end's removed (drop-stream.wast:158-160).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (drop (call $write (global.get $w) (i32.const 16) (i32.const 4)))
      (call $drop-writable (global.get $w))
      (i32.const 0))",
                                 engine))
          == TrapCode::DropBusyStream);
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (call $drop-readable (global.get $r))
      (i32.const 0))",
                                 engine))
          == TrapCode::RemoveBusyStream);
    // Once its event is taken, the end is idle and drops; its handle is gone.
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (drop (call $cancel-read (global.get $r)))
      (call $drop-readable (global.get $r))
      (call $drop-readable (global.get $r))
      (i32.const 0))",
                                 engine))
          == TrapCode::UnknownHandle);
}

TEST_CASE("StreamBuiltins.syncWriteBlocksUntilRead")
{
    // copy: a synchronous write with no reader pending waits (wait_for_pending_event) on its thread's fiber.
    // Thread B, made ready by resume-later, reads 4 while it waits: B's read completes at once, A resumes,
    // and both see COMPLETED with a progress of 4.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callStreams(
              R"(
      (call $pair)
      (i32.store (i32.const 16) (i32.const 0x04030201))
      (call $resume-later (call $thread-new (i32.const 0) (i32.const 0)))
      (local.set $x (call $write-sync (global.get $w) (i32.const 16) (i32.const 4)))
      (i32.or (local.get $x)
        (i32.or (i32.shl (global.get $a) (i32.const 8))
                (i32.shl (i32.eq (i32.load (i32.const 32)) (i32.const 0x04030201)) (i32.const 16)))))",
              engine,
              "(global.set $a (call $read (global.get $r) (i32.const 32) (i32.const 4)))"))
          == (0x40U | (0x40U << 8U) | (1U << 16U)));
}

TEST_CASE("StreamBuiltins.cancelWithoutCopyTraps")
{
    // cancel_copy: trap_if(end.state != COPYING), in Wasmtime 51's words; an end Done is not copying either.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams("(call $pair) (call $cancel-read (global.get $r))", engine))
          == TrapCode::CancelWithoutCopy);
    CHECK(trapCodeOf(callStreams("(call $pair) (call $cancel-write (global.get $w))", engine))
          == TrapCode::CancelWithoutCopy);
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $drop-writable (global.get $w))
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (call $cancel-read (global.get $r)))",
                                 engine))
          == TrapCode::CancelWithoutCopy);
}

TEST_CASE("StreamBuiltins.cancelReportsCancelledOrTheRaceWinner")
{
    // End.cancel under DETERMINISTIC_PROFILE (D9): a pending read is cancelled at once (CANCELLED, 0). A
    // cancel racing completion, whose event is pending already, delivers that event with the progress it
    // made; the pin's stream_event reads the state when the event is taken, so the result is CANCELLED
    // (0x32, three copied), while the writer, whose event was taken before, got COMPLETED (0x30). The end is
    // idle again either way.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callStreams(R"(
      (call $pair)
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (local.set $x (call $cancel-read (global.get $r)))
      (local.set $y (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (i32.or (local.get $x) (i32.shl (i32.eq (local.get $y) (i32.const -1)) (i32.const 8))))",
                                engine))
          == (2U | (1U << 8U)));
    CHECK(u32Result(callStreams(R"(
      (call $pair)
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (local.set $y (call $write (global.get $w) (i32.const 32) (i32.const 3)))
      (i32.or (call $cancel-read (global.get $r)) (i32.shl (local.get $y) (i32.const 8))))",
                                engine))
          == (0x32U | (0x30U << 8U)));
}

TEST_CASE("StreamBuiltins.cancelChecksTheWaiterAndTheSet")
{
    // cancel_copy: trap_if(end.has_sync_waiter), then trap_if(end.in_waitable_set() and not async_). Thread B
    // cancels the read thread A waits on synchronously; A's own synchronous cancel of a read in a set traps.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $resume-later (call $thread-new (i32.const 0) (i32.const 0)))
      (call $read-sync (global.get $r) (i32.const 16) (i32.const 4)))",
                                 engine,
                                 "(global.set $a (call $cancel-read (global.get $r)))"))
          == TrapCode::ConcurrentFutureStreamOp);
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (call $join (global.get $r) (call $set-new))
      (call $cancel-read-sync (global.get $r)))",
                                 engine))
          == TrapCode::WaitableSyncAndAsync);
}

TEST_CASE("StreamBuiltins.postReturnMayNotLeave")
{
    // Every stream and future built-in checks may_leave first (definitions.py's copy, cancel_copy, drop,
    // forward and stream.new): a post-return, where it is cleared, traps CannotLeave before the handle is
    // looked at, as the suite's values/post-return.wast asserts of the built-ins.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const post = GENERATE(as<std::string_view> {},
                               "(drop (call $new))",
                               "(drop (call $read (i32.const 9) (i32.const 16) (i32.const 4)))",
                               "(drop (call $write-sync (i32.const 9) (i32.const 16) (i32.const 4)))",
                               "(drop (call $fread (i32.const 9) (i32.const 16)))",
                               "(drop (call $cancel-read (i32.const 9)))",
                               "(drop (call $fcancel-read (i32.const 9)))",
                               "(call $drop-writable (i32.const 9))",
                               "(call $fdrop-readable (i32.const 9))",
                               "(call $forward (i32.const 9) (i32.const 9))",
                               "(call $fforward (i32.const 9) (i32.const 9))");
    CAPTURE(post);
    auto harness =
        Harness { componentOfText(streamComponent("(i32.const 0)", "", post)), streamOptions(engine) };
    CHECK(trapCodeOf(call(*harness.store, harness.instance(), "g")) == TrapCode::CannotLeave);
}

TEST_CASE("StreamBuiltins.zeroLengthCopiesOnBothEnds")
{
    // End.copy: a zero-length read with a writer pending is a readiness probe, completed at once with no
    // progress, the writer still pending; a zero-length write to a pending reader likewise. A copy of a
    // length then completes against the one still pending.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callStreams(R"(
      (call $pair)
      (i32.store (i32.const 16) (i32.const 0x04030201))
      (drop (call $write (global.get $w) (i32.const 16) (i32.const 4)))
      (local.set $x (call $read (global.get $r) (i32.const 32) (i32.const 0)))
      (local.set $y (call $read (global.get $r) (i32.const 32) (i32.const 4)))
      (i32.or (local.get $x)
        (i32.or (i32.shl (local.get $y) (i32.const 8))
                (i32.shl (i32.eq (i32.load (i32.const 32)) (i32.const 0x04030201)) (i32.const 16)))))",
                                engine))
          == ((0x40U << 8U) | (1U << 16U)));
    CHECK(u32Result(callStreams(R"(
      (call $pair)
      (drop (call $read (global.get $r) (i32.const 32) (i32.const 4)))
      (local.set $x (call $write (global.get $w) (i32.const 16) (i32.const 0)))
      (local.set $y (call $write (global.get $w) (i32.const 16) (i32.const 2)))
      (i32.or (local.get $x) (i32.shl (local.get $y) (i32.const 8))))",
                                engine))
          == (0x20U << 8U));
}

TEST_CASE("StreamBuiltins.buffersOutsideMemoryTrap")
{
    // GuestBuffer.__init__: a buffer past the memory's end, or misaligned for its elements, traps before any
    // copy, a zero-length one too (component-model 36b9b95).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams("(call $pair) (call $read (global.get $r) (i32.const 65534) (i32.const 4))",
                                 engine))
          == TrapCode::OutOfBounds);
    CHECK(trapCodeOf(
              callStreams("(call $pair) (call $write (global.get $w) (i32.const -1) (i32.const 2))", engine))
          == TrapCode::OutOfBounds);
    CHECK(trapCodeOf(callStreams("(call $pair32) (call $read32 (global.get $r) (i32.const 2) (i32.const 1))",
                                 engine))
          == TrapCode::UnalignedPointer);
    CHECK(trapCodeOf(
              callStreams("(call $pair) (call $read (global.get $r) (i32.const -1) (i32.const 0))", engine))
          == TrapCode::OutOfBounds);
    CHECK(trapCodeOf(callStreams("(call $pair32) (call $read32 (global.get $r) (i32.const 2) (i32.const 0))",
                                 engine))
          == TrapCode::UnalignedPointer);
    CHECK(u32Result(callStreams("(call $pair) (call $read (global.get $r) (i32.const 65536) (i32.const 0))",
                                engine))
          == CopyBlocked);
}

TEST_CASE("StreamBuiltins.overlappingBufferReadsBeforeWriting")
{
    // One instance's stream<u8>: the writer at [16, 24) and the reader at [20, 28) of one memory. The reader
    // gets the writer's bytes as they were before the copy, as the reference's read-then-write does.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callStreams(R"(
      (call $pair)
      (i64.store (i32.const 16) (i64.const 0x0706_0504_0302_0100))
      (drop (call $write (global.get $w) (i32.const 16) (i32.const 8)))
      (local.set $x (call $read (global.get $r) (i32.const 20) (i32.const 8)))
      (i32.or (local.get $x)
        (i32.shl (i64.eq (i64.load (i32.const 20)) (i64.const 0x0706_0504_0302_0100)) (i32.const 8))))",
                                engine))
          == (0x80U | (1U << 8U)));
}

TEST_CASE("StreamBuiltins.handlesOfTheWrongKindTrap")
{
    // copy, cancel_copy, drop: trap_if(not isinstance(end, EndT)), trap_if(end.t != t), as Wasmtime 51 words
    // them: an end of the other direction, of another element type, of a future, or no end; or no handle.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const outcomeOf = [&](std::string_view body) {
        return trapCodeOf(callStreams(body, engine));
    };
    CHECK(outcomeOf("(call $pair) (call $read (global.get $w) (i32.const 16) (i32.const 4))")
          == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $pair) (call $read32 (global.get $r) (i32.const 16) (i32.const 1))")
          == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $fpair) (call $read (global.get $r) (i32.const 16) (i32.const 1))")
          == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $read (call $set-new) (i32.const 16) (i32.const 1))")
          == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $read (i32.const 7) (i32.const 16) (i32.const 1))") == TrapCode::UnknownHandle);
    CHECK(outcomeOf("(call $pair) (call $cancel-write (global.get $r))") == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $pair) (call $drop-readable (global.get $w)) (i32.const 0)")
          == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $pair32) (call $drop-readable (global.get $r)) (i32.const 0)")
          == TrapCode::WrongHandleType);
}

TEST_CASE("StreamBuiltins.sameOwnerNonNumericTraps")
{
    // End.copy: both ends held by one instance move numbers only; bool is not one.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams(R"(
      (call $pairb)
      (drop (call $writeb (global.get $w) (i32.const 16) (i32.const 1)))
      (call $readb (global.get $r) (i32.const 32) (i32.const 1)))",
                                 engine))
          == TrapCode::IntraComponentNonNumeric);
}

TEST_CASE("StreamBuiltins.dropTellsTheOtherEnd")
{
    // End.drop: a pending reader is told DROPPED, which its cancel delivers, and is Done: a later read traps
    // as one from a dropped stream; a writer told so likewise.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (call $drop-writable (global.get $w))
      (global.set $a (call $cancel-read (global.get $r)))
      (call $read (global.get $r) (i32.const 16) (i32.const 4)))",
                                 engine))
          == TrapCode::ReadFromDroppedStream);
    CHECK(u32Result(callStreams(R"(
      (call $pair)
      (call $drop-readable (global.get $r))
      (call $write (global.get $w) (i32.const 16) (i32.const 4)))",
                                engine))
          == 1);
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $drop-readable (global.get $r))
      (drop (call $write (global.get $w) (i32.const 16) (i32.const 4)))
      (call $write (global.get $w) (i32.const 16) (i32.const 4)))",
                                 engine))
          == TrapCode::WriteToDroppedStream);
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $drop-writable (global.get $w))
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (call $read (global.get $r) (i32.const 16) (i32.const 4)))",
                                 engine))
          == TrapCode::ReadFromDroppedStream);
}

TEST_CASE("StreamBuiltins.futuresCopyOnce")
{
    // FutureEnd: a pending read is completed by the write (COMPLETED, no progress), which a cancel of the
    // read delivers, and both ends are Done, so both drop; a second read traps, and so does a writable end
    // dropped before it wrote. An end whose event is still pending is busy (definitions.py's drop).
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callStreams(R"(
      (call $fpair)
      (i32.store8 (i32.const 16) (i32.const 42))
      (local.set $x (call $fread (global.get $r) (i32.const 32)))
      (local.set $y (call $fwrite (global.get $w) (i32.const 16)))
      (local.set $y (i32.or (local.get $y) (call $fcancel-read (global.get $r))))
      (call $fdrop-writable (global.get $w))
      (call $fdrop-readable (global.get $r))
      (i32.or (i32.eq (local.get $x) (i32.const -1))
        (i32.or (i32.shl (local.get $y) (i32.const 8)) (i32.shl (i32.load8_u (i32.const 32)) (i32.const 16)))))",
                                engine))
          == (1U | (42U << 16U)));
    CHECK(trapCodeOf(callStreams(R"(
      (call $fpair)
      (drop (call $fwrite (global.get $w) (i32.const 16)))
      (drop (call $fread (global.get $r) (i32.const 32)))
      (call $fread (global.get $r) (i32.const 32)))",
                                 engine))
          == TrapCode::ReadFromDoneFuture);
    CHECK(
        trapCodeOf(callStreams("(call $fpair) (call $fdrop-writable (global.get $w)) (i32.const 0)", engine))
        == TrapCode::DropUnwrittenFuture);
    CHECK(trapCodeOf(callStreams(R"(
      (call $fpair)
      (drop (call $fread (global.get $r) (i32.const 32)))
      (call $fdrop-readable (global.get $r))
      (i32.const 0))",
                                 engine))
          == TrapCode::RemoveBusyFuture);
}

TEST_CASE("StreamBuiltins.forwardSplicesPendingCopies")
{
    // End.forward: w1 -> r1 with the writer pending with 3, w2 -> r2 with a reader pending with 8;
    // forward(r1, w2) links w1 to r2, and their copy completes: each is told it made progress 3, which a
    // cancel of each delivers as CANCELLED with 3 (0x32: the pin's stream_event reads the state when the
    // event is taken). Both forwarded handles are gone.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(u32Result(callStreams(R"(
      (call $pair)
      (call $pair)
      (i32.store (i32.const 16) (i32.const 0x030201))
      (drop (call $write (global.get $w2) (i32.const 16) (i32.const 3)))
      (drop (call $read (global.get $r) (i32.const 32) (i32.const 8)))
      (call $forward (global.get $r2) (global.get $w))
      (local.set $x (call $cancel-read (global.get $r)))
      (local.set $y (call $cancel-write (global.get $w2)))
      (i32.or (local.get $x)
        (i32.or (i32.shl (local.get $y) (i32.const 8))
                (i32.shl (i32.eq (i32.load (i32.const 32)) (i32.const 0x030201)) (i32.const 16)))))",
                                engine))
          == (0x32U | (0x32U << 8U) | (1U << 16U)));
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $pair)
      (call $forward (global.get $r2) (global.get $w))
      (call $drop-readable (global.get $r2))
      (i32.const 0))",
                                 engine))
          == TrapCode::UnknownHandle);
}

TEST_CASE("StreamBuiltins.forwardChecksBothEnds")
{
    // forward: per end, its kind and type, then trap_if(state != IDLE) and trap_if(in_waitable_set()), in the
    // suite's words; the writable end's index is looked up after the readable one's handle is gone.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    auto const outcomeOf = [&](std::string_view body) {
        return trapCodeOf(callStreams(
            std::string { "(call $pair) (call $pair) " } + std::string { body } + " (i32.const 0)", engine));
    };
    CHECK(
        outcomeOf(
            "(call $join (global.get $r2) (call $set-new)) (call $forward (global.get $r2) (global.get $w))")
        == TrapCode::ForwardInWaitableSet);
    CHECK(outcomeOf(
              "(call $join (global.get $w) (call $set-new)) (call $forward (global.get $r2) (global.get $w))")
          == TrapCode::ForwardInWaitableSet);
    CHECK(outcomeOf(R"(
      (drop (call $read (global.get $r2) (i32.const 16) (i32.const 4)))
      (call $forward (global.get $r2) (global.get $w)))")
          == TrapCode::ForwardBusy);
    CHECK(outcomeOf(R"(
      (drop (call $write (global.get $w) (i32.const 16) (i32.const 4)))
      (call $forward (global.get $r2) (global.get $w)))")
          == TrapCode::ForwardBusy);
    // Its state before its set: a busy end in a set is busy.
    CHECK(outcomeOf(R"(
      (drop (call $read (global.get $r2) (i32.const 16) (i32.const 4)))
      (call $join (global.get $r2) (call $set-new))
      (call $forward (global.get $r2) (global.get $w)))")
          == TrapCode::ForwardBusy);
    CHECK(outcomeOf("(call $forward (global.get $r2) (global.get $r2))") == TrapCode::UnknownHandle);
    CHECK(outcomeOf("(call $forward (global.get $w) (global.get $r2))") == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $forward (global.get $r2) (global.get $r))") == TrapCode::WrongHandleType);
    CHECK(outcomeOf("(call $fforward (global.get $r2) (global.get $w))") == TrapCode::WrongHandleType);
}

TEST_CASE("StreamBuiltins.forwardAfterThePeerDropped")
{
    // End.forward: an end whose other end dropped, before it was told so, drops with its partner; once it was
    // told (its event taken, so it is Done), the forward traps in the suite's words.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $pair)
      (call $drop-writable (global.get $w2))
      (call $forward (global.get $r2) (global.get $w))
      (drop (call $read (global.get $r) (i32.const 16) (i32.const 4)))
      (call $read (global.get $r) (i32.const 16) (i32.const 4)))",
                                 engine))
          == TrapCode::ReadFromDroppedStream);
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $pair)
      (call $drop-writable (global.get $w2))
      (drop (call $read (global.get $r2) (i32.const 16) (i32.const 4)))
      (call $forward (global.get $r2) (global.get $w))
      (i32.const 0))",
                                 engine))
          == TrapCode::ForwardAfterWritableDropped);
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $pair)
      (call $drop-readable (global.get $r))
      (drop (call $write (global.get $w) (i32.const 16) (i32.const 4)))
      (call $forward (global.get $r2) (global.get $w))
      (i32.const 0))",
                                 engine))
          == TrapCode::ForwardAfterReadableDropped);
    // Forwarding a pair into itself drops both: no handle is left.
    CHECK(trapCodeOf(callStreams(R"(
      (call $pair)
      (call $forward (global.get $r) (global.get $w))
      (call $drop-writable (global.get $w))
      (i32.const 0))",
                                 engine))
          == TrapCode::UnknownHandle);
}

TEST_CASE("StreamBuiltins.storeEndsWithCopiesPendingBothWays")
{
    // A store that locks down at a trap, and one that ends, release the pending copies of both directions
    // with their ends (ComponentStore's releaseRecords()); the sanitizers watch the buffers go.
    isoline::fiber::testing::requireFiberBackends();
    auto const engine = GENERATE(from_range(Engines));
    constexpr auto Pending = std::string_view { R"(
      (call $pair)
      (call $pair)
      (drop (call $read (global.get $r2) (i32.const 16) (i32.const 4)))
      (drop (call $write (global.get $w) (i32.const 32) (i32.const 4)))
      (call $join (global.get $r2) (call $set-new)))" };
    CHECK(trapCodeOf(callStreams(std::string { Pending } + " unreachable", engine)) == TrapCode::Core);
    auto harness = Harness { componentOfText(streamComponent(std::string { Pending } + " (i32.const 7)")),
                             streamOptions(engine) };
    CHECK(u32Result(call(*harness.store, harness.instance(), "f")) == 7);
    CHECK(harness.store->ends().live() == 4);
}
