// SPDX-License-Identifier: Apache-2.0
// The component_async fuzz target (ComponentFuzzTargets.hpp's runAsync()): one guest whose exports run the
// AsyncScenarios, with threads, streams and futures of its own or the host's, in a store whose ticks a seed
// orders (SchedulingOrder::SeededRandom), on every engine the build has. The engines must agree on what each
// returned or trapped with, and each store must give back every live byte it charged when it is dropped.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "ComponentFuzzTargets.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/HostStreams.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Scheduler.hpp>
#include <isoline/component/runtime/testing/Concurrency.hpp>
#include <isoline/component/testing/StagedFeatures.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::fuzz::component
{

namespace
{
    namespace componentApi = ::isoline::component::api;
    using componentApi::ComponentStore;
    using componentApi::Destination;
    using componentApi::Finish;
    using componentApi::HostComponentContext;
    using componentApi::HostStream;
    using componentApi::Progress;
    using componentApi::Waker;
    using isoline::runtime::ExecutionEngine;

    /// The guest: one core module over a memory and a table of thread entries, whose exports run the
    /// scenarios, each u32 (u32, u32, u32) as AsyncScenarios names it. A copy's status is the canonical
    /// ABI's: -1 while it is blocked, else its count above 4 bits of code (0 completed, 1 dropped, 2
    /// cancelled); $await waits for a blocked one. `ping-pong` writes a byte a round to a thread ($pong),
    /// which answers twice it plus one on a second stream; `future-relay` writes its value into the first of
    /// a chain of futures, each hop a thread ($hop) that adds one; `cancel-race` reads what a writer thread
    /// ($writer) writes in chunks, yields, and cancels the read; `forward-chain` forwards a chain of streams
    /// into each other and reads to its end what the writer wrote into the first; `yield` starts threads
    /// ($yielder) that log their index and yield, a round each, and yields until they ended; `host-stream`
    /// reads the host's stream (`get`) to its end. Each returns a digest of what it saw.
    ///
    /// Memory: 0 the read buffer, 64 the waited event, 128 the writer's bytes, 256 the forward chain's ends,
    /// 512 the futures' ends, 600 the relay's values, 700 the hops' values, 1024 the yield log.
    constexpr auto GuestText = std::string_view { R"((component
  (type $s (stream u8))
  (type $f (future u32))
  (import "get" (func $get (result $s)))
  (core module $libc (memory (export "mem") 1) (table (export "t") 4 funcref))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (core type $start (func (param i32)))
  (core func $get (canon lower (func $get)))
  (core func $new (canon stream.new $s))
  (core func $read (canon stream.read $s async (memory $mem)))
  (core func $write (canon stream.write $s async (memory $mem)))
  (core func $cancel-read (canon stream.cancel-read $s))
  (core func $drop-readable (canon stream.drop-readable $s))
  (core func $drop-writable (canon stream.drop-writable $s))
  (core func $forward (canon stream.forward $s))
  (core func $fnew (canon future.new $f))
  (core func $fread (canon future.read $f async (memory $mem)))
  (core func $fwrite (canon future.write $f async (memory $mem)))
  (core func $fdrop-readable (canon future.drop-readable $f))
  (core func $fdrop-writable (canon future.drop-writable $f))
  (core func $set-new (canon waitable-set.new))
  (core func $set-drop (canon waitable-set.drop))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core func $thread-new (canon thread.new-indirect $start (core table $libc "t")))
  (core func $resume-later (canon thread.resume-later))
  (core func $yield (canon thread.yield))
  (core func $return (canon task.return (result u32)))
  (core module $m
    (import "" "mem" (memory 1))
    (import "" "t" (table 4 funcref))
    (import "" "get" (func $get (result i32)))
    (import "" "new" (func $new (result i64)))
    (import "" "read" (func $read (param i32 i32 i32) (result i32)))
    (import "" "write" (func $write (param i32 i32 i32) (result i32)))
    (import "" "cancel-read" (func $cancel-read (param i32) (result i32)))
    (import "" "drop-readable" (func $drop-readable (param i32)))
    (import "" "drop-writable" (func $drop-writable (param i32)))
    (import "" "forward" (func $forward (param i32 i32)))
    (import "" "fnew" (func $fnew (result i64)))
    (import "" "fread" (func $fread (param i32 i32) (result i32)))
    (import "" "fwrite" (func $fwrite (param i32 i32) (result i32)))
    (import "" "fdrop-readable" (func $fdrop-readable (param i32)))
    (import "" "fdrop-writable" (func $fdrop-writable (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "set-drop" (func $set-drop (param i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    (import "" "thread-new" (func $thread-new (param i32 i32) (result i32)))
    (import "" "resume-later" (func $resume-later (param i32)))
    (import "" "yield" (func $yield (result i32)))
    (import "" "return" (func $return (param i32)))
    (global $readable (mut i32) (i32.const 0))
    (global $writable (mut i32) (i32.const 0))
    (global $length (mut i32) (i32.const 0))
    (global $chunk (mut i32) (i32.const 0))
    (global $rounds (mut i32) (i32.const 0))
    (global $live (mut i32) (i32.const 0))
    (global $logged (mut i32) (i32.const 0))
    (elem (i32.const 0) func $pong $hop $writer $yielder)
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 64)))
      (call $join (local.get $end) (i32.const 0))
      (call $set-drop (local.get $set))
      (i32.load (i32.const 68)))
    (func $spawn (param $entry i32) (param $arg i32)
      (call $resume-later (call $thread-new (local.get $entry) (local.get $arg))))
    (func $code (param $status i32) (result i32)
      (i32.and (local.get $status) (i32.const 15)))
    (func $count (param $status i32) (result i32)
      (i32.shr_u (local.get $status) (i32.const 4)))
    (func $sum (param $at i32) (param $count i32) (result i32)
      (local $total i32) (local $i i32)
      (block $done (loop $next
        (br_if $done (i32.ge_u (local.get $i) (local.get $count)))
        (local.set $total
          (i32.add (local.get $total) (i32.load8_u (i32.add (local.get $at) (local.get $i)))))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $next)))
      (local.get $total))
    (func $drain (param $r i32) (result i32)
      (local $status i32) (local $sum i32) (local $total i32) (local $turns i32)
      (block $done (loop $next
        (br_if $done (i32.ge_u (local.get $turns) (i32.const 200)))
        (local.set $status
          (call $await (local.get $r) (call $read (local.get $r) (i32.const 0) (i32.const 32))))
        (local.set $sum (i32.add (local.get $sum) (call $sum (i32.const 0) (call $count (local.get $status)))))
        (local.set $total (i32.add (local.get $total) (call $count (local.get $status))))
        (br_if $done (i32.ne (call $code (local.get $status)) (i32.const 0)))
        (local.set $turns (i32.add (local.get $turns) (i32.const 1)))
        (br $next)))
      (call $drop-readable (local.get $r))
      (i32.add (local.get $sum) (i32.shl (local.get $total) (i32.const 16))))
    (func $pong (param i32)
      (local $status i32)
      (block $done (loop $serve
        (local.set $status (call $await (global.get $readable)
          (call $read (global.get $readable) (i32.const 16) (i32.const 1))))
        (br_if $done (i32.ne (call $code (local.get $status)) (i32.const 0)))
        (br_if $done (i32.eqz (call $count (local.get $status))))
        (i32.store8 (i32.const 24)
          (i32.add (i32.mul (i32.load8_u (i32.const 16)) (i32.const 2)) (i32.const 1)))
        (local.set $status (call $await (global.get $writable)
          (call $write (global.get $writable) (i32.const 24) (i32.const 1))))
        (br_if $done (i32.ne (call $code (local.get $status)) (i32.const 0)))
        (br $serve)))
      (call $drop-readable (global.get $readable))
      (call $drop-writable (global.get $writable)))
    (func $hop (param $k i32)
      (local $at i32) (local $buffer i32)
      (local.set $at (i32.add (i32.const 512) (i32.shl (local.get $k) (i32.const 3))))
      (local.set $buffer (i32.add (i32.const 700) (i32.shl (local.get $k) (i32.const 3))))
      (drop (call $await (i32.load (local.get $at))
        (call $fread (i32.load (local.get $at)) (local.get $buffer))))
      (call $fdrop-readable (i32.load (local.get $at)))
      (i32.store offset=4 (local.get $buffer) (i32.add (i32.load (local.get $buffer)) (i32.const 1)))
      (drop (call $await (i32.load offset=12 (local.get $at))
        (call $fwrite (i32.load offset=12 (local.get $at)) (i32.add (local.get $buffer) (i32.const 4)))))
      (call $fdrop-writable (i32.load offset=12 (local.get $at))))
    (func $writer (param i32)
      (local $at i32) (local $left i32) (local $status i32)
      (block $filled (loop $fill
        (br_if $filled (i32.ge_u (local.get $at) (global.get $length)))
        (i32.store8 (i32.add (i32.const 128) (local.get $at)) (i32.add (local.get $at) (i32.const 1)))
        (local.set $at (i32.add (local.get $at) (i32.const 1)))
        (br $fill)))
      (local.set $at (i32.const 0))
      (block $done (loop $next
        (br_if $done (i32.ge_u (local.get $at) (global.get $length)))
        (local.set $left (i32.sub (global.get $length) (local.get $at)))
        (local.set $status (call $await (global.get $writable)
          (call $write (global.get $writable) (i32.add (i32.const 128) (local.get $at))
            (select (global.get $chunk) (local.get $left)
              (i32.lt_u (global.get $chunk) (local.get $left))))))
        (local.set $at (i32.add (local.get $at) (call $count (local.get $status))))
        (br_if $done (i32.ne (call $code (local.get $status)) (i32.const 0)))
        (br_if $done (i32.eqz (call $count (local.get $status))))
        (br $next)))
      (call $drop-writable (global.get $writable)))
    (func $yielder (param $k i32)
      (local $round i32)
      (block $done (loop $next
        (br_if $done (i32.ge_u (local.get $round) (global.get $rounds)))
        (i32.store8 (i32.add (i32.const 1024) (global.get $logged)) (local.get $k))
        (global.set $logged (i32.add (global.get $logged) (i32.const 1)))
        (drop (call $yield))
        (local.set $round (i32.add (local.get $round) (i32.const 1)))
        (br $next)))
      (global.set $live (i32.sub (global.get $live) (i32.const 1))))
    (func $ping-pong (param $rounds i32) (param i32 i32) (result i32)
      (local $pair i64) (local $w i32) (local $r i32) (local $round i32) (local $digest i32)
      (local.set $pair (call $new))
      (global.set $readable (i32.wrap_i64 (local.get $pair)))
      (local.set $w (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (local.set $pair (call $new))
      (local.set $r (i32.wrap_i64 (local.get $pair)))
      (global.set $writable (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $spawn (i32.const 0) (i32.const 0))
      (block $done (loop $next
        (br_if $done (i32.ge_u (local.get $round) (local.get $rounds)))
        (i32.store8 (i32.const 0) (i32.add (local.get $round) (i32.const 1)))
        (drop (call $await (local.get $w) (call $write (local.get $w) (i32.const 0) (i32.const 1))))
        (drop (call $await (local.get $r) (call $read (local.get $r) (i32.const 8) (i32.const 1))))
        (local.set $digest
          (i32.add (i32.mul (local.get $digest) (i32.const 31)) (i32.load8_u (i32.const 8))))
        (local.set $round (i32.add (local.get $round) (i32.const 1)))
        (br $next)))
      (call $drop-writable (local.get $w))
      (call $drop-readable (local.get $r))
      (local.get $digest))
    (func $future-relay (param $value i32) (param $hops i32) (param i32) (result i32)
      (local $k i32) (local $pair i64) (local $at i32)
      (block $made (loop $make
        (br_if $made (i32.gt_u (local.get $k) (local.get $hops)))
        (local.set $pair (call $fnew))
        (local.set $at (i32.add (i32.const 512) (i32.shl (local.get $k) (i32.const 3))))
        (i32.store (local.get $at) (i32.wrap_i64 (local.get $pair)))
        (i32.store offset=4 (local.get $at) (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
        (local.set $k (i32.add (local.get $k) (i32.const 1)))
        (br $make)))
      (local.set $k (i32.const 0))
      (block $started (loop $start
        (br_if $started (i32.ge_u (local.get $k) (local.get $hops)))
        (call $spawn (i32.const 1) (local.get $k))
        (local.set $k (i32.add (local.get $k) (i32.const 1)))
        (br $start)))
      (i32.store (i32.const 600) (local.get $value))
      (drop (call $await (i32.load (i32.const 516)) (call $fwrite (i32.load (i32.const 516)) (i32.const 600))))
      (call $fdrop-writable (i32.load (i32.const 516)))
      (local.set $at (i32.add (i32.const 512) (i32.shl (local.get $hops) (i32.const 3))))
      (drop (call $await (i32.load (local.get $at)) (call $fread (i32.load (local.get $at)) (i32.const 604))))
      (call $fdrop-readable (i32.load (local.get $at)))
      (i32.load (i32.const 604)))
    (func $cancel-race (param $length i32) (param $yields i32) (param $chunk i32) (result i32)
      (local $pair i64) (local $r i32) (local $status i32) (local $i i32)
      (local.set $pair (call $new))
      (local.set $r (i32.wrap_i64 (local.get $pair)))
      (global.set $writable (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (global.set $length (local.get $length))
      (global.set $chunk (local.get $chunk))
      (call $spawn (i32.const 2) (i32.const 0))
      (local.set $status (call $read (local.get $r) (i32.const 0) (local.get $length)))
      (if (i32.eq (local.get $status) (i32.const -1))
        (then
          (block $yielded (loop $next
            (br_if $yielded (i32.ge_u (local.get $i) (local.get $yields)))
            (drop (call $yield))
            (local.set $i (i32.add (local.get $i) (i32.const 1)))
            (br $next)))
          (local.set $status (call $cancel-read (local.get $r)))))
      (call $drop-readable (local.get $r))
      (i32.add (local.get $status)
        (i32.shl (call $sum (i32.const 0) (call $count (local.get $status))) (i32.const 16))))
    (func $forward-chain (param $length i32) (param $hops i32) (param i32) (result i32)
      (local $k i32) (local $pair i64) (local $at i32)
      (block $made (loop $make
        (br_if $made (i32.gt_u (local.get $k) (local.get $hops)))
        (local.set $pair (call $new))
        (local.set $at (i32.add (i32.const 256) (i32.shl (local.get $k) (i32.const 3))))
        (i32.store (local.get $at) (i32.wrap_i64 (local.get $pair)))
        (i32.store offset=4 (local.get $at) (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
        (local.set $k (i32.add (local.get $k) (i32.const 1)))
        (br $make)))
      (local.set $k (i32.const 0))
      (block $forwarded (loop $next
        (br_if $forwarded (i32.ge_u (local.get $k) (local.get $hops)))
        (local.set $at (i32.add (i32.const 256) (i32.shl (local.get $k) (i32.const 3))))
        (call $forward (i32.load (local.get $at)) (i32.load offset=12 (local.get $at)))
        (local.set $k (i32.add (local.get $k) (i32.const 1)))
        (br $next)))
      (global.set $writable (i32.load (i32.const 260)))
      (global.set $length (local.get $length))
      (global.set $chunk (local.get $length))
      (call $spawn (i32.const 2) (i32.const 0))
      (call $drain (i32.load (i32.add (i32.const 256) (i32.shl (local.get $hops) (i32.const 3))))))
    (func $cooperate (param $threads i32) (param $rounds i32) (param i32) (result i32)
      (local $k i32) (local $turns i32) (local $digest i32)
      (global.set $live (local.get $threads))
      (global.set $rounds (local.get $rounds))
      (block $started (loop $start
        (br_if $started (i32.ge_u (local.get $k) (local.get $threads)))
        (local.set $k (i32.add (local.get $k) (i32.const 1)))
        (call $spawn (i32.const 3) (local.get $k))
        (br $start)))
      (block $ended (loop $next
        (br_if $ended (i32.eqz (global.get $live)))
        (br_if $ended (i32.ge_u (local.get $turns) (i32.const 256)))
        (drop (call $yield))
        (local.set $turns (i32.add (local.get $turns) (i32.const 1)))
        (br $next)))
      (local.set $k (i32.const 0))
      (local.set $digest (global.get $logged))
      (block $hashed (loop $next
        (br_if $hashed (i32.ge_u (local.get $k) (global.get $logged)))
        (local.set $digest (i32.add (i32.mul (local.get $digest) (i32.const 31))
          (i32.load8_u (i32.add (i32.const 1024) (local.get $k)))))
        (local.set $k (i32.add (local.get $k) (i32.const 1)))
        (br $next)))
      (i32.add (local.get $digest) (i32.shl (global.get $live) (i32.const 24))))
    (func $host-stream (param i32 i32 i32) (result i32)
      (call $drain (call $get)))
    (func (export "ping-pong") (param i32 i32 i32)
      (call $return (call $ping-pong (local.get 0) (local.get 1) (local.get 2))))
    (func (export "future-relay") (param i32 i32 i32)
      (call $return (call $future-relay (local.get 0) (local.get 1) (local.get 2))))
    (func (export "cancel-race") (param i32 i32 i32)
      (call $return (call $cancel-race (local.get 0) (local.get 1) (local.get 2))))
    (func (export "forward-chain") (param i32 i32 i32)
      (call $return (call $forward-chain (local.get 0) (local.get 1) (local.get 2))))
    (func (export "yield") (param i32 i32 i32)
      (call $return (call $cooperate (local.get 0) (local.get 1) (local.get 2))))
    (func (export "host-stream") (param i32 i32 i32)
      (call $return (call $host-stream (local.get 0) (local.get 1) (local.get 2)))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "t" (table $libc "t"))
    (export "get" (func $get))
    (export "new" (func $new))
    (export "read" (func $read))
    (export "write" (func $write))
    (export "cancel-read" (func $cancel-read))
    (export "drop-readable" (func $drop-readable))
    (export "drop-writable" (func $drop-writable))
    (export "forward" (func $forward))
    (export "fnew" (func $fnew))
    (export "fread" (func $fread))
    (export "fwrite" (func $fwrite))
    (export "fdrop-readable" (func $fdrop-readable))
    (export "fdrop-writable" (func $fdrop-writable))
    (export "set-new" (func $set-new))
    (export "set-drop" (func $set-drop))
    (export "join" (func $join))
    (export "wait" (func $wait))
    (export "thread-new" (func $thread-new))
    (export "resume-later" (func $resume-later))
    (export "yield" (func $yield))
    (export "return" (func $return))))))
  (func (export "ping-pong") async (param "a" u32) (param "b" u32) (param "c" u32) (result u32)
    (canon lift (core func $i "ping-pong") async))
  (func (export "future-relay") async (param "a" u32) (param "b" u32) (param "c" u32) (result u32)
    (canon lift (core func $i "future-relay") async))
  (func (export "cancel-race") async (param "a" u32) (param "b" u32) (param "c" u32) (result u32)
    (canon lift (core func $i "cancel-race") async))
  (func (export "forward-chain") async (param "a" u32) (param "b" u32) (param "c" u32) (result u32)
    (canon lift (core func $i "forward-chain") async))
  (func (export "yield") async (param "a" u32) (param "b" u32) (param "c" u32) (result u32)
    (canon lift (core func $i "yield") async))
  (func (export "host-stream") async (param "a" u32) (param "b" u32) (param "c" u32) (result u32)
    (canon lift (core func $i "host-stream") async)))
)" };

    /// The most turns of the store's loop a call takes to resolve, and the threads it left to end after it:
    /// a scenario's threads, rounds and copies are capped (AsyncScenarios), so a run that needs more is
    /// stuck.
    constexpr auto MaxCallTurns = 4096;

    /// The features the guest is loaded with: WASI 0.3's, with threads, the stackful form, the more async
    /// built-ins and forward.
    [[nodiscard]] isoline::component::ComponentFeatureSet guestFeatures() noexcept
    {
        using isoline::component::ComponentFeature;
        return isoline::component::testing::admittingStaged(isoline::component::ComponentFeatureSet::wasi03()
                                                                .with(ComponentFeature::StackfulAsync)
                                                                .with(ComponentFeature::Threading)
                                                                .with(ComponentFeature::MoreAsyncBuiltins)
                                                                .with(ComponentFeature::Forward));
    }

    /// The guest's bytes, compiled once.
    /// @return Them; or where the text does not compile.
    [[nodiscard]] std::expected<std::vector<std::byte>, std::string> const& guestBytes()
    {
        static auto const bytes = [] -> std::expected<std::vector<std::byte>, std::string> {
            auto compiled = isoline::text::compileText(
                GuestText, isoline::text::TextLimits {}, isoline::component::text::Forms);
            if (!compiled)
                return std::unexpected { std::format("the guest's text does not compile at {}:{}",
                                                     compiled.error().position.line,
                                                     compiled.error().position.column) };
            return std::move(*compiled);
        }();
        return bytes;
    }

    /// Whether an engine always runs: the interpreters do.
    [[nodiscard]] bool runsEverywhere() noexcept
    {
        return true;
    }

    /// One engine the scenarios run on, and whether this build and host run it.
    struct EngineRow
    {
        ExecutionEngine engine;       ///< The engine.
        std::string_view name;        ///< How a finding names it.
        bool (*available)() noexcept; ///< Whether it runs here.
    };

    /// Every engine a scenario runs on, where it runs: the reference first, which the others must agree with.
    constexpr auto Engines = std::to_array<EngineRow>({
        { .engine = ExecutionEngine::Reference, .name = "reference", .available = &runsEverywhere },
        { .engine = ExecutionEngine::Interpreter, .name = "interpreter", .available = &runsEverywhere },
        { .engine = ExecutionEngine::Compiled,
          .name = "compiled",
          .available = &isoline::execution::hostRunsCompiledCode },
    });

    /// What @p engine is built with: for the compiled engine, this host's CPU features and the proposals its
    /// compiler compiles; the interpreters' defaults otherwise.
    [[nodiscard]] isoline::api::EngineConfig engineConfigOf(ExecutionEngine engine)
    {
        auto config = isoline::api::EngineConfig { .engine = engine };
        if (engine == ExecutionEngine::Compiled)
        {
            config.features = isoline::compiler::compiledFeatures();
            config.cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features();
        }
        return config;
    }

    /// The failure the host reports when it cannot make its stream or defer its wake.
    [[nodiscard]] isoline::api::HostFailure hostFailure() noexcept
    {
        return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                           .code = 1,
                                           .mismatch = std::nullopt };
    }

    /// The host's stream for `host-stream`: `length` bytes ((index * 3) mod 256), at most `chunk` an answer,
    /// each answer that writes after `pendings` Pending ones, whose wake it defers to the store's next turn.
    class DeferredProducer final: public componentApi::IStreamProducer<uint8_t>
    {
      public:
        /// The most bytes an answer writes (AsyncScenarios' `chunk`).
        static constexpr auto MaxChunk = std::size_t { 16 };

        /// @param length The bytes it produces in all.
        /// @param chunk The most bytes an answer writes, at most MaxChunk.
        /// @param pendings The Pending answers before each that writes.
        DeferredProducer(uint32_t length, uint32_t chunk, uint32_t pendings) noexcept:
            _length { length }, _chunk { chunk }, _pendings { pendings }, _pendingsLeft { pendings }
        {
        }

        [[nodiscard]] std::expected<Progress, isoline::api::HostFailure> produce(
            HostComponentContext& context,
            Destination<uint8_t>& destination,
            Finish finish,
            Waker const& waker) noexcept override
        {
            if (finish == Finish::Yes)
                return Progress::Cancelled;
            if (_pendingsLeft > 0)
            {
                --_pendingsLeft;
                return deferWake(context, waker);
            }
            _pendingsLeft = _pendings;
            auto const count = std::min({ _chunk, destination.remaining(), _length - _sent });
            auto bytes = std::array<uint8_t, MaxChunk> {};
            for (auto const at: std::views::iota(uint32_t { 0 }, count))
                bytes.at(at) = static_cast<uint8_t>((_sent + at) * 3);
            auto const written = destination.write(std::span<uint8_t const> { bytes }.first(count));
            if (!written)
                return Progress::Completed;
            _sent += *written;
            return _sent >= _length ? Progress::Dropped : Progress::Completed;
        }

      private:
        /// Answers Pending, @p waker woken in the store's next turn.
        [[nodiscard]] static std::expected<Progress, isoline::api::HostFailure> deferWake(
            HostComponentContext& context, Waker const& waker) noexcept
        {
            try
            {
                auto deferred = context.deferToNextTurn(
                    [waker](
                        HostComponentContext&) noexcept -> std::expected<void, isoline::api::HostFailure> {
                        waker.wake();
                        return {};
                    });
                if (!deferred)
                    return std::unexpected { hostFailure() };
            }
            catch (std::bad_alloc const&)
            {
                return std::unexpected { hostFailure() };
            }
            return Progress::Pending;
        }

        uint32_t _length;
        uint32_t _chunk;
        uint32_t _pendings;
        uint32_t _pendingsLeft;
        uint32_t _sent = 0;
    };

    /// Defines the guest's import `get`, a stream of a DeferredProducer of @p input's parameters (those of
    /// `host-stream`; no other scenario calls it).
    /// @return Nothing; or why the linker refused it.
    [[nodiscard]] std::expected<void, std::string> defineGet(componentApi::Linker& linker,
                                                             AsyncInput const& input)
    {
        auto const type = componentApi::typed::functionType<HostStream<uint8_t>()>(linker);
        if (!type)
            return std::unexpected { std::string { "the host import's type was refused" } };
        auto const parameters = input.parameters;
        auto body = componentApi::typed::makeTypedHostFunction<HostStream<uint8_t>()>(
            [parameters](HostComponentContext& context) noexcept
                -> std::expected<HostStream<uint8_t>, isoline::api::HostFailure> {
                try
                {
                    auto made = HostStream<uint8_t>::create(
                        context.store(),
                        std::make_shared<DeferredProducer>(
                            parameters.at(0), parameters.at(1), parameters.at(2)));
                    if (!made)
                        return std::unexpected { hostFailure() };
                    return std::move(*made);
                }
                catch (std::bad_alloc const&)
                {
                    return std::unexpected { hostFailure() };
                }
            });
        if (auto defined = linker.defineFunction("get", *type, std::move(body)); !defined)
            return std::unexpected { std::string { "the host import was refused" } };
        return {};
    }

    /// Why a load failed, as text.
    [[nodiscard]] std::string loadFailureOf(componentApi::ComponentLoadError const& error)
    {
        if (auto const* invalid = std::get_if<isoline::component::validate::ValidationError>(&error))
            return std::format("the guest did not validate: {}",
                               isoline::component::validate::specMessage(*invalid));
        return std::format("the guest did not load (refusal {})", error.index());
    }

    /// Starts @p input's export in @p store and runs the store's loop until it resolved, then on for the
    /// threads it left, each as far as MaxCallTurns go.
    /// @return What came of it, as text to compare: "value N", "trap MESSAGE", the value and a later trap, or
    ///         "unresolved" when the loop ran out of turns or of ready threads; or the step that failed.
    [[nodiscard]] std::expected<std::string, std::string> callScenario(
        ComponentStore& store,
        componentApi::Component const& component,
        componentApi::Linker const& linker,
        AsyncInput const& input)
    {
        auto const& row = AsyncScenarios.at(static_cast<std::size_t>(input.scenario));
        auto instance = store.instantiate(component, linker);
        if (!instance)
            return std::unexpected { std::string { "the guest did not instantiate" } };
        auto const found = instance->function(row.exportName);
        if (!found || !found->has_value())
            return std::unexpected { std::format("the guest exports no function {}", row.exportName) };
        auto builder = instance->argumentsFor(**found);
        if (!builder)
            return std::unexpected { std::format("no arguments for {}", row.exportName) };
        for (auto const parameter: input.parameters)
            builder->scalar(parameter);
        auto const args = builder->finish();
        if (!args)
            return std::unexpected { std::format("the arguments of {} were refused", row.exportName) };
        auto pending = store.callAsync(**found, *args);
        if (!pending)
            return std::format("trap {}", pending.error().message());
        // The loop's turns, each a thread the seed picked, until the call resolved or nothing is ready.
        for ([[maybe_unused]] auto const _: std::views::iota(0, MaxCallTurns))
        {
            if (pending->state() != componentApi::PendingState::Running)
                break;
            auto const turn = store.tick();
            if (!turn)
                return std::format("trap {}", turn.error().message());
            if (*turn == componentApi::TickResult::Idle)
                break;
        }
        if (pending->state() != componentApi::PendingState::Returned)
            return std::string { "unresolved" };
        auto const results = pending->takeResults();
        if (!results)
            return std::unexpected { std::format("the results were not taken: {}",
                                                 results.error().message()) };
        auto const value = results->root(0).scalar<uint32_t>();
        // The threads the call left behind run on, as far as the turns go.
        for ([[maybe_unused]] auto const _: std::views::iota(0, MaxCallTurns))
        {
            auto const turn = store.tick();
            if (!turn)
                return std::format("value {}, then trap {}", value, turn.error().message());
            if (*turn == componentApi::TickResult::Idle)
                break;
        }
        return std::format("value {}", value);
    }

} // namespace

AsyncInput decodeAsyncInput(std::span<std::byte const> input) noexcept
{
    auto const byteAt = [&](std::size_t at) -> std::optional<uint32_t> {
        if (at >= input.size())
            return std::nullopt;
        return std::to_integer<uint32_t>(input[at]);
    };
    auto decoded = AsyncInput {};
    constexpr auto SeedBytes = sizeof(decoded.seed);
    for (auto const at: std::views::iota(std::size_t { 0 }, SeedBytes))
        decoded.seed |= uint64_t { byteAt(at).value_or(0) } << (8 * at);
    auto const& row = AsyncScenarios.at(byteAt(SeedBytes).value_or(0) % AsyncScenarios.size());
    decoded.scenario = row.scenario;
    for (auto const at: std::views::iota(std::size_t { 0 }, MaxAsyncParameters))
    {
        auto const& parameter = row.parameters.at(at);
        auto const byte = byteAt(SeedBytes + 1 + at);
        auto const range = uint32_t { parameter.most } - parameter.least + 1;
        decoded.parameters.at(at) = byte ? parameter.least + (*byte % range) : parameter.fallback;
    }
    return decoded;
}

std::expected<std::string, std::string> runAsyncOn(AsyncInput const& input, ExecutionEngine engine)
{
    auto const& bytes = guestBytes();
    if (!bytes)
        return std::unexpected { bytes.error() };
    auto const runtimeEngine = isoline::api::Engine { engineConfigOf(engine) };
    auto const config = componentApi::ComponentConfig {
        .features = guestFeatures(),
        .concurrency = isoline::component::runtime::testing::concurrencyOf(
            isoline::component::runtime::SchedulingOrder::SeededRandom, input.seed),
    };
    auto loader = componentApi::EngineCoreModuleLoader { runtimeEngine };
    auto validator = componentApi::EngineCoreModuleValidator { runtimeEngine };
    auto const component = componentApi::Component::load(runtimeEngine, *bytes, config, loader, validator);
    if (!component)
        return std::unexpected { loadFailureOf(component.error()) };
    auto linker = componentApi::Linker { config };
    if (auto defined = defineGet(linker, input); !defined)
        return std::unexpected { defined.error() };
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = std::optional<ComponentStore> { std::in_place, runtimeEngine, allocator, config };
    auto const budget = store->runtime().liveBytes();
    auto const start = budget->live();
    auto outcome = callScenario(*store, *component, linker, input);
    store.reset();
    if (budget->live() != start)
        return std::unexpected { std::format(
            "the store held {} live bytes when it was dropped, {} at its start ({})",
            budget->live(),
            start,
            outcome ? *outcome : outcome.error()) };
    return outcome;
}

std::expected<void, std::string> runAsync(std::span<std::byte const> input)
{
    auto const decoded = decodeAsyncInput(input);
    auto const& row = AsyncScenarios.at(static_cast<std::size_t>(decoded.scenario));
    auto agreed = std::optional<std::string> {};
    for (auto const& engine: Engines)
    {
        if (!engine.available())
            continue;
        auto outcome = runAsyncOn(decoded, engine.engine);
        if (!outcome)
            return std::unexpected { std::format(
                "{} on the {} engine: {}", row.exportName, engine.name, outcome.error()) };
        if (!agreed)
            agreed = std::move(*outcome);
        else if (*outcome != *agreed)
            return std::unexpected { std::format(
                "{} (seed {}, parameters {}): the {} engine gave '{}', the reference '{}'",
                row.exportName,
                decoded.seed,
                decoded.parameters,
                engine.name,
                *outcome,
                *agreed) };
    }
    return {};
}

} // namespace isoline::fuzz::component
